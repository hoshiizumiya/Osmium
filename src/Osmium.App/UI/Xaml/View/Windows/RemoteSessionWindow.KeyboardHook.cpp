#include "XamlWorkaround.h"
#include "UI/Xaml/View/Windows/RemoteSessionWindow.xaml.h"

import std;
import winrt.Microsoft.UI;
import winrt.Microsoft.UI.Dispatching;
import winrt.Microsoft.UI.Xaml;
import winrt.Microsoft.UI.Xaml.Controls;
import winrt.Microsoft.UI.Xaml.Input;
import winrtplus.Microsoft.UI.Interop;
import winrt.Windows.Foundation;
import winrt_base;

namespace winrt::Osmium::UI::Xaml::View::Windows::implementation
{
    namespace Core = ::Osmium::Core;

    struct RemoteSessionWindow::SessionKeyboardHook final
    {
        struct Capture final
        {
            std::uint64_t Activation{}, Identity{};
            bool Forward{};
        };

        static constexpr UINT InstallMessage = WM_APP + 0x351;
        static constexpr UINT ShutdownMessage = WM_APP + 0x352;
        static constexpr std::uint32_t Injected = 0x10;
        static constexpr std::uint32_t Extended = 0x01;
        static constexpr std::uint32_t AltGrSyntheticControl = 0x21D;
        static constexpr std::uint32_t ControlSides = 0x0C;
        static constexpr std::uint16_t PrintScreen = 0x2C;
        static constexpr std::array<std::uint16_t, 8> ModifierKeys{
            0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0x5B, 0x5C
        };

        SessionKeyboardHook(RemoteSessionWindow& owner, HWND window,
                            winrt::Microsoft::UI::Dispatching::DispatcherQueue dispatcher)
            : Owner(owner), Weak(owner.get_weak()), Window(window), Dispatcher(std::move(dispatcher)),
            Worker([this](std::stop_token stop)
                   {
                       RunThread(stop);
                   })
        {
            std::unique_lock lock(ReadyMutex);
            ReadyChanged.wait(lock, [&]
                              {
                                  return ThreadReady;
                              });
            if (!ThreadStarted) throw std::runtime_error("Could not initialize the remote keyboard hook thread apartment");
        }

        SessionKeyboardHook(SessionKeyboardHook const&) = delete;
        SessionKeyboardHook& operator=(SessionKeyboardHook const&) = delete;

        ~SessionKeyboardHook()
        {
            Shutdown();
        }

        void SetCapture(bool acceptShortcuts, bool forward)
        {
            if (Disposed.load(std::memory_order_acquire)) return;
            const auto previous = Snapshot();
            if (!acceptShortcuts)
            {
                std::lock_guard lock(CaptureMutex);
                CurrentCapture.reset();
                return;
            }
            if (previous && previous->Forward == forward) return;

            Capture capture{};
            {
                std::lock_guard lock(CaptureMutex);
                capture.Activation = CurrentCapture ? CurrentCapture->Activation : ++NextActivation;
                capture.Identity = ++NextIdentity;
                capture.Forward = forward;
                CurrentCapture = capture;
            }
            if (!previous || forward)
            {
                NextRecovery = GetTickCount64() + 1000;
                PostInstall();
            }
        }

        void Recover()
        {
            const auto now = GetTickCount64();
            if (Disposed.load(std::memory_order_acquire) || now < NextRecovery) return;
            Capture capture{};
            {
                std::lock_guard lock(CaptureMutex);
                if (!CurrentCapture || !CurrentCapture->Forward) return;
                capture.Activation = ++NextActivation;
                capture.Identity = ++NextIdentity;
                capture.Forward = true;
                CurrentCapture = capture;
            }
            NextRecovery = now + 1000;
            Owner.ReleaseSessionKeyboard();
            PostInstall();
        }

        bool IsControlDown() const noexcept
        {
            const auto capture = Snapshot();
            return capture && ObservedActivation.load(std::memory_order_acquire) == capture->Activation &&
                (ModifierSides.load(std::memory_order_acquire) & ControlSides) != 0;
        }

        bool WasInjected(std::uint16_t vk, bool down, std::uint32_t time) const noexcept
        {
            return InjectedEdges[EdgeIndex(vk, down)].load(std::memory_order_acquire) ==
                static_cast<std::uint64_t>(time) + 1;
        }

        void Shutdown() noexcept
        {
            if (Disposed.exchange(true, std::memory_order_acq_rel)) return;
            {
                std::lock_guard lock(CaptureMutex);
                CurrentCapture.reset();
            }
            Worker.request_stop();
            const auto threadId = HookThreadId.load(std::memory_order_acquire);
            if (threadId) PostThreadMessageW(threadId, ShutdownMessage, 0, 0);
            try
            {
                if (Worker.joinable() && Worker.get_id() != std::this_thread::get_id()) Worker.join();
            }
            catch (...)
            {
            }
        }

    private:
        static thread_local SessionKeyboardHook* CurrentHook;

        std::optional<Capture> Snapshot() const
        {
            std::lock_guard lock(CaptureMutex);
            return CurrentCapture;
        }

        bool IsCurrent(std::uint64_t identity) const
        {
            const auto capture = Snapshot();
            return capture && capture->Identity == identity;
        }

        bool IsActivationCurrent(std::uint64_t activation) const
        {
            const auto capture = Snapshot();
            return capture && capture->Activation == activation;
        }

        bool PostInstall() noexcept
        {
            const auto threadId = HookThreadId.load(std::memory_order_acquire);
            if (threadId && PostThreadMessageW(threadId, InstallMessage, 0, 0)) return true;
            OutputDebugStringW(L"Could not queue the remote keyboard hook install.\r\n");
            return false;
        }

        void RunThread(std::stop_token stop) noexcept
        {
            try
            {
                winrt::init_apartment(winrt::apartment_type::multi_threaded);
            }
            catch (...)
            {
                {
                    std::lock_guard lock(ReadyMutex);
                    ThreadReady = true;
                }
                ReadyChanged.notify_all();
                return;
            }
            CurrentHook = this;
            MSG message{};
            PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
            {
                std::lock_guard lock(ReadyMutex);
                HookThreadId.store(GetCurrentThreadId(), std::memory_order_release);
                ThreadStarted = true;
                ThreadReady = true;
            }
            ReadyChanged.notify_all();

            while (!stop.stop_requested())
            {
                const auto result = GetMessageW(&message, nullptr, 0, 0);
                if (result <= 0) break;
                if (message.message == InstallMessage)
                {
                    Install();
                    continue;
                }
                if (message.message == ShutdownMessage) break;
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            Uninstall();
            HookThreadId.store(0, std::memory_order_release);
            CurrentHook = nullptr;
            winrt::uninit_apartment();
        }

        void Install() noexcept
        {
            if (Disposed.load(std::memory_order_acquire) || !Snapshot()) return;
            const auto capture = Snapshot();
            if (!capture) return;
            PrepareCapture(*capture);
            std::uint32_t sides = ModifierSides.load(std::memory_order_relaxed);
            for (const auto vk : ModifierKeys)
                if (GetAsyncKeyState(vk) < 0) sides |= ModifierSide(vk);
            ModifierSides.store(sides, std::memory_order_release);
            Uninstall();
            SetLastError(ERROR_SUCCESS);
            Hook = SetWindowsHookExW(WH_KEYBOARD_LL, &KeyboardProcedure, GetModuleHandleW(nullptr), 0);
            const auto error = Hook ? 0u : GetLastError();
            if (!Hook && (LastInstallError != error || error == 0))
                OutputDebugStringW(std::format(L"Could not install the remote keyboard hook (Win32 error {}).\r\n", error).c_str());
            LastInstallError = error;
        }

        void Uninstall() noexcept
        {
            if (!Hook) return;
            UnhookWindowsHookEx(Hook);
            Hook = nullptr;
        }

        static LRESULT CALLBACK KeyboardProcedure(int code, WPARAM message, LPARAM data) noexcept
        {
            auto* self = CurrentHook;
            if (self && code == HC_ACTION)
            {
                try
                {
                    if (self->HandleKeyboard(static_cast<std::uint32_t>(message), data)) return 1;
                }
                catch (...)
                {
                }
            }
            return CallNextHookEx(self ? self->Hook : nullptr, code, message, data);
        }

        bool HandleKeyboard(std::uint32_t message, LPARAM data)
        {
            if (data == 0 || !IsWindowForeground()) return false;
            const auto capture = Snapshot();
            if (!capture) return false;
            const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
            if (!down && message != WM_KEYUP && message != WM_SYSKEYUP) return false;

            PrepareCapture(*capture);
            const auto& input = *reinterpret_cast<KBDLLHOOKSTRUCT const*>(data);
            if (input.vkCode == 0 || input.vkCode >= 255) return false;
            if (input.scanCode == AltGrSyntheticControl) return capture->Forward;

            const bool extended = (input.flags & Extended) != 0;
            const auto code = static_cast<std::uint16_t>(input.scanCode & 0xff);
            const auto vk = Core::SessionMouseCapture::ExactVirtualKey(static_cast<std::uint16_t>(input.vkCode),
                                                                       static_cast<std::uint16_t>(code | (extended ? 0xE000 : 0)));
            if ((input.flags & Injected) != 0)
            {
                InjectedEdges[EdgeIndex(vk, down)].store(static_cast<std::uint64_t>(input.time) + 1,
                                                         std::memory_order_release);
                return false;
            }

            const auto scan = RemoteSessionWindow::NormalizeKeyboardScan(vk,
                                                                         static_cast<std::uint16_t>(code | (extended ? 0xE000 : 0)));
            if (scan == 0xE02A || scan == 0xE036) return false;
            const auto keyId = RemoteSessionWindow::KeyboardKeyId(scan, vk);
            const auto modifiers = TrackModifier(vk, down);
            if (down ? ShortcutKeys.contains(keyId) : ShortcutKeys.erase(keyId) != 0) return true;

            if (const auto pressed = RemoteKeys.find(keyId); pressed != RemoteKeys.end())
            {
                const auto identity = pressed->second;
                if (!down) RemoteKeys.erase(pressed);
                if (identity == capture->Identity) QueueKey(*capture, scan, vk, down);
                return true;
            }

            if (down && QueueShortcut(*capture, vk, modifiers))
            {
                ShortcutKeys.insert(keyId);
                return true;
            }
            if (!capture->Forward || (!down && vk != PrintScreen)) return false;
            if (!QueueKey(*capture, scan, vk, down, !down)) return false;
            if (down) RemoteKeys.emplace(keyId, capture->Identity);
            return true;
        }

        bool IsWindowForeground() const noexcept
        {
            if (!Window) return false;
            const auto foreground = GetForegroundWindow();
            return foreground && (foreground == Window || GetAncestor(foreground, GA_ROOT) == Window) &&
                !IsIconic(Window) && IsWindowVisible(Window);
        }

        bool QueueShortcut(Capture const& capture, std::uint16_t vk, std::uint32_t modifiers)
        {
            if (Owner.m_bossKeyController && Owner.m_bossKeyController->Matches(vk, modifiers))
            {
                const auto weak = Weak;
                return Dispatcher.TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::High,
                                             [weak]
                                             {
                                                 if (auto window = weak.get(); window && window->m_bossKeyController)
                                                     window->m_bossKeyController->Trigger();
                                             });
            }
            if (!RemoteSessionWindow::IsLocalSessionShortcut(vk, modifiers)) return false;
            const auto weak = Weak;
            const auto activation = capture.Activation;
            return Dispatcher.TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::High,
                                         [weak, activation, vk]
                                         {
                                             if (auto window = weak.get(); window && window->m_keyboardHook &&
                                                 window->m_keyboardHook->IsActivationCurrent(activation) && window->CanUseLocalKeyboardShortcuts())
                                                 window->RunKeyboardShortcut(vk);
                                         });
        }

        bool QueueKey(Capture const& capture, std::uint16_t scan, std::uint16_t vk, bool down, bool tap = false)
        {
            const auto weak = Weak;
            const auto identity = capture.Identity;
            return Dispatcher.TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::High,
                                         [weak, identity, scan, vk, down, tap]
                                         {
                                             if (auto window = weak.get(); window && window->m_keyboardHook &&
                                                 window->m_keyboardHook->IsCurrent(identity))
                                             {
                                                 if (tap) window->ForwardKeyboardEdge(scan, vk, true);
                                                 window->ForwardKeyboardEdge(scan, vk, down);
                                             }
                                         });
        }

        void PrepareCapture(Capture const& capture)
        {
            if (ObservedActivation.load(std::memory_order_acquire) == capture.Activation) return;
            ModifierSides.store(0, std::memory_order_release);
            RemoteKeys.clear();
            ShortcutKeys.clear();
            ObservedActivation.store(capture.Activation, std::memory_order_release);
        }

        static std::uint32_t ModifierSide(std::uint16_t vk) noexcept
        {
            switch (vk)
            {
                case 0x12: case 0xA4: return 0x01;
                case 0xA5: return 0x02;
                case 0x11: case 0xA2: return 0x04;
                case 0xA3: return 0x08;
                case 0x10: case 0xA0: return 0x10;
                case 0xA1: return 0x20;
                case 0x5B: return 0x40;
                case 0x5C: return 0x80;
                default: return 0;
            }
        }

        std::uint32_t TrackModifier(std::uint16_t vk, bool down) noexcept
        {
            const auto side = ModifierSide(vk);
            const auto previous = ModifierSides.load(std::memory_order_relaxed);
            const auto sides = down ? previous | side : previous & ~side;
            ModifierSides.store(sides, std::memory_order_release);
            return ((sides & 0x03) ? 1u : 0u) | ((sides & ControlSides) ? 2u : 0u) |
                ((sides & 0x30) ? 4u : 0u) | ((sides & 0xC0) ? 8u : 0u);
        }

        static constexpr std::size_t EdgeIndex(std::uint16_t vk, bool down) noexcept
        {
            return (static_cast<std::size_t>(vk) << 1) | (down ? 1u : 0u);
        }

        RemoteSessionWindow& Owner;
        winrt::weak_ref<RemoteSessionWindow> Weak;
        HWND Window{};
        winrt::Microsoft::UI::Dispatching::DispatcherQueue Dispatcher{ nullptr };
        mutable std::mutex CaptureMutex;
        std::optional<Capture> CurrentCapture;
        std::uint64_t NextActivation{}, NextIdentity{}, NextRecovery{};
        std::atomic<std::uint64_t> ObservedActivation{};
        std::atomic<std::uint32_t> ModifierSides{};
        std::array<std::atomic<std::uint64_t>, 512> InjectedEdges{};
        std::unordered_map<std::uint16_t, std::uint64_t> RemoteKeys;
        std::unordered_set<std::uint16_t> ShortcutKeys;
        std::atomic_bool Disposed{};
        HHOOK Hook{};
        std::uint32_t LastInstallError{};
        std::atomic<DWORD> HookThreadId{};
        std::mutex ReadyMutex;
        std::condition_variable ReadyChanged;
        bool ThreadReady{}, ThreadStarted{};
        std::jthread Worker;
    };

    void RemoteSessionWindow::SessionKeyboardHookDeleter::operator()(SessionKeyboardHook* hook) const noexcept
    {
        delete hook;
    }

    thread_local RemoteSessionWindow::SessionKeyboardHook* RemoteSessionWindow::SessionKeyboardHook::CurrentHook{};

    RemoteSessionWindow::~RemoteSessionWindow() noexcept
    {
        StopKeyboardCapture();
    }

    void RemoteSessionWindow::SetBossKeyController(::Osmium::Core::BossKeyController* controller) noexcept
    {
        m_bossKeyController = controller;
    }

    bool RemoteSessionWindow::CanUseLocalKeyboardShortcuts()
    {
        if (!m_started || m_closed || m_closePromptPending || m_bossKeyHidden || !m_focused) return false;
        const auto hwnd = winrt::Microsoft::UI::GetWindowFromWindowId(AppWindow().Id());
        const auto foreground = GetForegroundWindow();
        if (!hwnd || !foreground || (foreground != hwnd && GetAncestor(foreground, GA_ROOT) != hwnd) ||
            IsIconic(hwnd) || !IsWindowVisible(hwnd)) return false;
        const auto root = Root().XamlRoot();
        if (!root) return false;
        const auto focused = winrt::Microsoft::UI::Xaml::Input::FocusManager::GetFocusedElement(root);
        return !focused.try_as<winrt::Microsoft::UI::Xaml::Controls::TextBox>() &&
            !focused.try_as<winrt::Microsoft::UI::Xaml::Controls::PasswordBox>() &&
            !focused.try_as<winrt::Microsoft::UI::Xaml::Controls::RichEditBox>();
    }

    bool RemoteSessionWindow::CanForwardKeyboardInput() const noexcept
    {
        return m_started && m_focused && !m_closed && !m_closePromptPending && !m_menuOpen && !m_virtualDisplayDialogOpen &&
            !m_keyboardTextDialogOpen && !m_linkInterrupted && !m_bossKeyHidden && m_session &&
            !m_session->StopRequested() && !m_session->ViewOnly() && m_hostStatus.InputAllowed;
    }

    void RemoteSessionWindow::SyncKeyboardCapture()
    {
        if (!CanUseLocalKeyboardShortcuts())
        {
            if (m_keyboardHook) m_keyboardHook->SetCapture(false, false);
            m_shortcutKeys.clear();
            ReleaseSessionKeyboard();
            return;
        }

        const bool forward = CanForwardKeyboardInput();
        if (!forward) ReleaseSessionKeyboard();
        if (!m_keyboardHook && GetTickCount64() >= m_nextKeyboardHookAttempt)
        {
            m_nextKeyboardHookAttempt = GetTickCount64() + 5000;
            try
            {
                const auto hwnd = winrt::Microsoft::UI::GetWindowFromWindowId(AppWindow().Id());
                m_keyboardHook.reset(new SessionKeyboardHook(*this, hwnd,
                                                             winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread()));
            }
            catch (...)
            {
                OutputDebugStringW(L"Could not create the remote keyboard hook thread.\r\n");
            }
        }
        if (m_keyboardHook) m_keyboardHook->SetCapture(true, forward);
    }

    void RemoteSessionWindow::StopKeyboardCapture() noexcept
    {
        try
        {
            if (m_keyboardHook)
            {
                m_keyboardHook->SetCapture(false, false);
                m_keyboardHook.reset();
            }
        }
        catch (...)
        {
            m_keyboardHook.reset();
        }
        m_bossKeyController = nullptr;
        m_shortcutKeys.clear();
        try
        {
            ReleaseSessionKeyboard();
        }
        catch (...)
        {
            m_pressedKeys.clear();
            m_keyboardTouched = false;
        }
    }

    void RemoteSessionWindow::RecoverKeyboardCapture()
    {
        if (m_keyboardHook) m_keyboardHook->Recover();
    }

    bool RemoteSessionWindow::WasInjectedKeyboardEdge(std::uint16_t vk, bool down, std::uint32_t time) const noexcept
    {
        return m_keyboardHook && m_keyboardHook->WasInjected(vk, down, time);
    }

    bool RemoteSessionWindow::IsControlDown() const noexcept
    {
        return (m_keyboardHook && m_keyboardHook->IsControlDown()) || GetAsyncKeyState(VK_CONTROL) < 0;
    }

    void RemoteSessionWindow::ReleaseSessionKeyboard()
    {
        m_pressedKeys.clear();
        if (!m_keyboardTouched) return;
        m_keyboardTouched = false;
        if (m_session && m_started && !m_session->StopRequested())
            m_session->Invoke<decltype(&Osmium_ClientResetKeyboard)>("Osmium_ClientResetKeyboard");
    }

    bool RemoteSessionWindow::ForwardKeyboardEdge(std::uint16_t scan, std::uint16_t vk, bool down)
    {
        if (vk == 0 || vk >= 255) return false;
        const auto id = KeyboardKeyId(scan, vk);
        auto found = m_pressedKeys.find(id);
        if (!down)
        {
            if (found == m_pressedKeys.end()) return false;
            scan = found->second.first;
            vk = found->second.second;
            m_pressedKeys.erase(found);
            if (m_session && m_started && !m_closed && !m_session->StopRequested())
            {
                if (m_physicalKeyboard)
                    m_session->Invoke<decltype(&Osmium_ClientSendKeyboardKey)>("Osmium_ClientSendKeyboardKey", scan, vk, 2, m_keyboardMapping);
                else
                    m_session->Invoke<decltype(&Osmium_ClientSendKey)>("Osmium_ClientSendKey", vk,
                                                                       static_cast<std::uint16_t>(scan & 0xff), 0, scan >> 8 == 0xE0 ? 1 : 0);
            }
            return true;
        }

        if (!CanForwardKeyboardInput() || !CanUseLocalKeyboardShortcuts()) return false;
        if (found != m_pressedKeys.end())
        {
            if ((vk >= 0xA0 && vk <= 0xA5) || vk == 0x5B || vk == 0x5C || vk == 0x14 || vk == 0x90 || vk == 0x91)
                return true;
            if (m_physicalKeyboard)
                m_session->Invoke<decltype(&Osmium_ClientSendKeyboardKey)>("Osmium_ClientSendKeyboardKey", found->second.first,
                                                                           found->second.second, 3, m_keyboardMapping);
            else
                m_session->Invoke<decltype(&Osmium_ClientSendKey)>("Osmium_ClientSendKey", found->second.second,
                                                                   static_cast<std::uint16_t>(found->second.first & 0xff), 1,
                                                                   found->second.first >> 8 == 0xE0 ? 1 : 0);
            m_keyboardTouched = true;
            return true;
        }

        m_pressedKeys.emplace(id, std::pair{ scan, vk });
        m_keyboardTouched = true;
        if (m_physicalKeyboard)
            m_session->Invoke<decltype(&Osmium_ClientSendKeyboardKey)>("Osmium_ClientSendKeyboardKey", scan, vk, 1, m_keyboardMapping);
        else
            m_session->Invoke<decltype(&Osmium_ClientSendKey)>("Osmium_ClientSendKey", vk,
                                                               static_cast<std::uint16_t>(scan & 0xff), 1, scan >> 8 == 0xE0 ? 1 : 0);
        if (vk == 0x13)
        {
            if (m_physicalKeyboard)
                m_session->Invoke<decltype(&Osmium_ClientSendKeyboardKey)>("Osmium_ClientSendKeyboardKey", scan, vk, 2, m_keyboardMapping);
            else
                m_session->Invoke<decltype(&Osmium_ClientSendKey)>("Osmium_ClientSendKey", vk,
                                                                   static_cast<std::uint16_t>(scan & 0xff), 0, 1);
            m_pressedKeys.erase(id);
        }
        return true;
    }

    void RemoteSessionWindow::RunKeyboardShortcut(std::uint16_t key)
    {
        if (key != 'M') ReleaseSessionKeyboard();
        switch (key)
        {
            case 'M': ToggleCapture_Click(nullptr, nullptr); break;
            case 'Q': Close(); break;
            case 'F': Fullscreen_Click(nullptr, nullptr); break;
            case 'I': ImmersiveFullscreen_Click(nullptr, nullptr); break;
            case 'O': m_viewModel.ShowStats(!m_viewModel.ShowStats()); SaveProfile(); break;
        }
    }

    std::uint16_t RemoteSessionWindow::NormalizeKeyboardScan(std::uint16_t vk, std::uint16_t scan) noexcept
    {
        if (vk == 0x13) return 0xE145;
        if (vk == 0x2C) return 0xE037;
        if (vk == 0x90) return 0xE045;
        if (vk == 0x5B || vk == 0x5C || (vk >= 0xA0 && vk <= 0xA5))
        {
            const auto mapped = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
            if (mapped) return static_cast<std::uint16_t>(mapped);
        }
        return (scan & 0xff) == 0 ? 0 : scan;
    }

    std::uint16_t RemoteSessionWindow::KeyboardKeyId(std::uint16_t scan, std::uint16_t vk) noexcept
    {
        return scan == 0 ? static_cast<std::uint16_t>(0x300 + vk) : scan;
    }

    std::uint32_t RemoteSessionWindow::ReadWindowShortcutModifiers() noexcept
    {
        return (GetKeyState(VK_MENU) < 0 ? 1u : 0u) | (GetKeyState(VK_CONTROL) < 0 ? 2u : 0u) |
            (GetKeyState(VK_SHIFT) < 0 ? 4u : 0u) |
            (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0 ? 8u : 0u);
    }

    bool RemoteSessionWindow::IsLocalSessionShortcut(std::uint16_t vk, std::uint32_t modifiers) noexcept
    {
        return modifiers == 7 && (vk == 'M' || vk == 'Q' || vk == 'F' || vk == 'O' || vk == 'I');
    }
}
