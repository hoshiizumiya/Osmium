#include "XamlWorkaround.h"
#include "UI/Xaml/View/Windows/RemoteSessionWindow.xaml.h"
#include "Generated Files/UI/Xaml/View/Windows/RemoteSessionWindow.xaml.g.hpp"
#if __has_include("UI/Xaml/View/Windows/RemoteSessionWindow.g.cpp")
#include "UI/Xaml/View/Windows/RemoteSessionWindow.g.cpp"
#endif

import std;
import winrt_base;
import winrt.Microsoft.UI;
import winrt.Microsoft.UI.Input;
import winrt.Microsoft.UI.Windowing;
import winrtplus.Microsoft.UI.Interop;
import winrt.Microsoft.UI.Xaml;
import winrt.Microsoft.UI.Xaml.Automation;
import winrt.Microsoft.UI.Xaml.Controls;
import winrt.Microsoft.UI.Xaml.Controls.Primitives;
import winrt.Microsoft.UI.Xaml.Input;
import winrt.Windows.Foundation;
import winrt.Windows.Graphics;
import winrt.Windows.System;
import winrt.Windows.UI.Core;
import winrt.Windows.Data.Json;
import winrt.Osmium.ViewModels;
import Osmium.Core.NativeEngineApi;
import Osmium.Core.Engine;
import Osmium.Core.OsmiumSettings;
import Osmium.Core.ClipboardService;
import Osmium.Core.SettingsService;
import Osmium.Core.WindowManagerService;
import Osmium.Core.Win32CursorHelper;
import Osmium.Core.LocalizationService;
import Osmium.UI.Shell.PopupCornerHelper;

using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml::Input;
using namespace winrt::Windows::Foundation;

namespace winrt::Osmium::UI::Xaml::View::Windows::implementation
{
    using Microsoft::UI::Input::PointerUpdateKind;
    namespace Core = ::Osmium::Core;

    namespace
    {
        std::pair<int, int> ScaledVideoSize(int width, int height, double scale)
        {
            return { std::max(2, static_cast<int>(std::nearbyint(width * scale)) & ~1),
                std::max(2, static_cast<int>(std::nearbyint(height * scale)) & ~1) };
        }

        std::pair<int, int> FitVideoSize(int nativeWidth, int nativeHeight, int limitWidth, int limitHeight)
        {
            if (limitWidth <= 0 || limitHeight <= 0) return { nativeWidth, nativeHeight };
            if (nativeWidth != nativeHeight && (limitWidth < limitHeight) != (nativeWidth < nativeHeight))
                std::swap(limitWidth, limitHeight);
            return ScaledVideoSize(nativeWidth, nativeHeight, std::min({ 1.0,
                static_cast<double>(limitWidth) / nativeWidth, static_cast<double>(limitHeight) / nativeHeight }));
        }

        int TagValue(IInspectable const& sender)
        {
            return std::stoi(std::wstring(unbox_value<hstring>(sender.as<FrameworkElement>().Tag())));
        }

        std::pair<uint8_t, bool> ButtonEdge(PointerUpdateKind kind) noexcept
        {
            switch (kind)
            {
                case PointerUpdateKind::LeftButtonPressed: return { static_cast<std::uint8_t>(1), true };
                case PointerUpdateKind::MiddleButtonPressed: return { static_cast<std::uint8_t>(2), true };
                case PointerUpdateKind::RightButtonPressed: return { static_cast<std::uint8_t>(3), true };
                case PointerUpdateKind::XButton1Pressed: return { static_cast<std::uint8_t>(4), true };
                case PointerUpdateKind::XButton2Pressed: return { static_cast<std::uint8_t>(5), true };
                case PointerUpdateKind::LeftButtonReleased: return { static_cast<std::uint8_t>(1), false };
                case PointerUpdateKind::MiddleButtonReleased: return { static_cast<std::uint8_t>(2), false };
                case PointerUpdateKind::RightButtonReleased: return { static_cast<std::uint8_t>(3), false };
                case PointerUpdateKind::XButton1Released: return { static_cast<std::uint8_t>(4), false };
                case PointerUpdateKind::XButton2Released: return { static_cast<std::uint8_t>(5), false };
                default: return {};
            }
        }

    }

    RemoteSessionWindow::RemoteSessionWindow()
    {
        InitializeComponent();
        ::Osmium::UI::Shell::AttachMenuFlyoutCornerBehavior(
            SessionMenuButton().Flyout().try_as<::winrt::Microsoft::UI::Xaml::Controls::MenuFlyout>(), SessionMenuButton());
        TitleBarCenter().SizeChanged([weak = get_weak()](auto const&, SizeChangedEventArgs const& args)
                                     {
                                         if (auto self = weak.get()) self->BrowserTabsArea().MaxWidth(args.NewSize().Width * 0.62);
                                     });
        TitleNetworkPanel().SizeChanged([weak = get_weak()](auto const&, SizeChangedEventArgs const& args)
                                        {
                                            if (auto self = weak.get()) self->TitleNetworkClip().Rect(Rect{ 0, 0, args.NewSize().Width, args.NewSize().Height });
                                        });
        Root().ActualThemeChanged([weak = get_weak()](auto const&, auto const&)
                                  {
                                      if (auto self = weak.get()) self->UpdateDisplayTabSelection();
                                  });
        if (Microsoft::UI::Windowing::AppWindowTitleBar::IsCustomizationSupported())
        {
            ExtendsContentIntoTitleBar(true);
            SetTitleBar(SessionToolbar());
        }
        InitializeNetworkOsd();
        RefreshLocalizedLabels();
        AppWindow().Closing({get_weak(), &RemoteSessionWindow::OnWindowClosing});
        Closed([weak = get_weak()](auto const&, auto const&)
               {
                   if (auto self = weak.get()) self->Stop();
               });
        Activated([weak = get_weak()](auto const&, WindowActivatedEventArgs const& args)
                  {
                      if (auto self = weak.get())
                      {
                          self->m_focused = args.WindowActivationState() != WindowActivationState::Deactivated;
                          if (!self->m_focused) self->ReleaseInput();
                          self->SyncKeyboardCapture();
                      }
                  });
        AppWindow().Changed([weak = get_weak()](auto const&, Microsoft::UI::Windowing::AppWindowChangedEventArgs const& args)
                            {
                                if (auto self = weak.get(); self && self->m_trackingWindowPlacement &&
                                    (args.DidSizeChange() || args.DidPresenterChange()))
                                    self->CaptureWindowPlacement();
                            });
        VideoPanel().CompositionScaleChanged([weak = get_weak()](auto const&, auto const&)
                                             {
                                                 if (auto self = weak.get()) self->Resize();
                                             });
        m_timer = DispatcherQueue().CreateTimer();
        m_timer.Interval(std::chrono::milliseconds(100));
        m_timer.Tick([weak = get_weak()](auto const&, auto const&)
                     {
                         if (auto self = weak.get())
                         {
                             try
                             {
                                 self->Tick();
                             }
                             catch (...)
                             {
                                 self->Close();
                             }
                         }
                     });
    }

    void RemoteSessionWindow::BeginConnection(hstring const& targetName)
    {
        if (m_session || m_closed) return;
        m_connectionPending = true;
        m_connectionFailed = false;
        m_viewModel.HostTitle(targetName.empty() ? L"Osmium" : targetName);
        m_viewModel.StatusText(Core::LocalizationService::GetString(L"Assist_Connecting"));
        m_viewModel.Waiting(true);
        ConnectionProgressRing().IsActive(true);
        ConnectionCancelButton().Content(box_value(hstring(Core::LocalizationService::GetString(L"Assist_CancelBtn"))));
        ConnectionCancelButton().Visibility(Visibility::Visible);
        UpdateWindowTitle();
    }

    void RemoteSessionWindow::UpdateWindowTitle()
    {
        const std::array arguments{std::wstring(m_viewModel.HostTitle())};
        Title(hstring{Core::LocalizationService::Format(L"Session_WindowTitleFmt", arguments)});
    }

    void RemoteSessionWindow::RefreshLocalizedLabels()
    {
        if (!m_viewModel.HostTitle().empty()) UpdateWindowTitle();
        RefreshPerformanceHudResources();
        using Core::LocalizationService;
        m_mouseStatusStrings = {hstring{LocalizationService::GetString(L"Session_MouseCaptured")},
            hstring{LocalizationService::GetString(L"Session_MouseCapturePaused")},
            hstring{LocalizationService::GetString(L"Session_MouseController")},
            hstring{LocalizationService::GetString(L"Session_MouseVirtual")},
            hstring{LocalizationService::GetString(L"Session_MouseSmart")}};
        UpdateMouseStatus();
        RefreshNetworkWarningText();
        RefreshSecureDesktopText();
        RefreshHostNotice();
        RefreshTransferProgressText();
        const auto showBar = hstring(LocalizationService::GetString(L"Session_FullscreenBarShow"));
        const auto hideBar = hstring(LocalizationService::GetString(L"Session_FullscreenBarHide"));
        winrt::Microsoft::UI::Xaml::Controls::ToolTipService::SetToolTip(FullscreenRevealButton(), box_value(showBar));
        winrt::Microsoft::UI::Xaml::Controls::ToolTipService::SetToolTip(FullscreenCollapseButton(), box_value(hideBar));
        winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(FullscreenRevealButton(), showBar);
        winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(FullscreenCollapseButton(), hideBar);
        FullscreenCornerMenu().Text(LocalizationService::GetString(L"Session_FullscreenBarCorner"));
        FullscreenLeftItem().Text(LocalizationService::GetString(L"Session_FullscreenBarLeft"));
        FullscreenRightItem().Text(LocalizationService::GetString(L"Session_FullscreenBarRight"));
        FullscreenMenuItem().Text(LocalizationService::GetString(m_fullscreen ? L"Session_FullscreenExit" : L"Session_FullscreenEnter"));
        ImmersiveFullscreenMenuItem().Text(LocalizationService::GetString(L"Session_ImmersiveFullscreen"));
        ConnectionCancelButton().Content(box_value(hstring(LocalizationService::GetString(m_connectionFailed ? L"Dialog_Close" : L"Assist_CancelBtn"))));
    }

    void RemoteSessionWindow::RefreshSecureDesktopText()
    {
        using ::Osmium::Core::LocalizationService;
        m_viewModel.SecureDesktopText(m_hostStatus.ScreenLocked ? hstring{LocalizationService::GetString(L"Session_ScreenLocked")} :
            m_hostStatus.SecureDesktopActive ? hstring{LocalizationService::GetString(L"Session_SecureDesktop")} : hstring{});
    }

    void RemoteSessionWindow::RefreshHostNotice()
    {
        if (m_hostNoticeKey.empty()) return;
        using ::Osmium::Core::LocalizationService;
        if (m_hostNoticeArgumentCount)
            m_viewModel.HostNotice(LocalizationService::Format(m_hostNoticeKey, std::span{m_hostNoticeArguments}.first(m_hostNoticeArgumentCount)));
        else m_viewModel.HostNotice(LocalizationService::GetString(m_hostNoticeKey));
    }

    void RemoteSessionWindow::ShowLocalizedHostNotice(std::wstring_view key, std::span<const std::wstring> arguments)
    {
        if (arguments.size() > m_hostNoticeArguments.size()) return;
        m_hostNoticeKey = key;
        m_hostNoticeArgumentCount = arguments.size();
        std::ranges::copy(arguments, m_hostNoticeArguments.begin());
        RefreshHostNotice();
        m_noticeExpires = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    }

    void RemoteSessionWindow::ReportConnectionStage(hstring const& stage)
    {
        if (!m_connectionPending || m_connectionFailed || m_closed) return;
        m_viewModel.Waiting(true);
        m_viewModel.StatusText(stage);
    }

    void RemoteSessionWindow::ShowConnectionFailure(hstring const& message)
    {
        if (!m_connectionPending || m_closed) return;
        m_connectionFailed = true;
        m_viewModel.Waiting(true);
        m_viewModel.StatusText(message);
        ConnectionProgressRing().IsActive(false);
        ConnectionCancelButton().Content(box_value(hstring(Core::LocalizationService::GetString(L"Dialog_Close"))));
    }

    void RemoteSessionWindow::CancelConnection_Click(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_connectionPending) Close();
    }

    bool RemoteSessionWindow::AttachSession(hstring const& id)
    {
        if (m_session || m_closed) return false;
        m_connectionPending = false;
        m_connectionFailed = false;
        ConnectionCancelButton().Visibility(Visibility::Collapsed);
        SessionToolbar().Visibility(Visibility::Visible);
        m_session = Core::EmbeddedClientSession::Find(id);
        if (!m_session || m_session->StopRequested())
        {
            m_session.reset(); return false;
        }
        const auto initialSnapshot = m_session->ReadSnapshot();
        m_videoParamsUsesRelay = initialSnapshot.stats.transportRoute == 4;
        m_relayBitrateLimitKbps = initialSnapshot.relayBitrateLimitKbps;
        m_isLan = m_session->IsLan();
        m_profile = m_session->Profile();
        InitializeOsdPositions();
        const auto& preferences = m_session->Preferences();
        m_fpsPreference = preferences.Fps;
        m_scalePercent = std::clamp(preferences.ClientScalePercent, 25, 100);
        m_autoAdjustBitrate = preferences.AutoAdjustBitrate;
        m_preferredBitrateKbps = preferences.BitrateKbps;
        m_fullscreenBarOnLeft = preferences.FullscreenBarOnLeft;
        UpdateFullscreenBarCorner();
        m_automaticRelayFallback = preferences.AutomaticRelayFallback;
        m_showNetworkOsd = preferences.ShowNetworkOsd;
        m_networkOsdSize = preferences.NetworkOverlaySize;
        try
        {
            const auto persisted = Core::SettingsService(Core::ExecutableDirectory()).ReadSettings();
            m_showNetworkOsd = persisted.ShowNetworkOsd;
            m_networkOsdSize = persisted.NetworkOverlaySize;
            m_osdDetailLevel = persisted.OsdDetailLevel;
        }
        catch (...)
        {
        }
        UpdateNetworkOsdMenu();
        UpdatePerformanceHudMenu();
        m_viewModel.HostTitle(hstring(m_session->HostName()));
        UpdateWindowTitle();
        m_viewModel.InputEnabled(!m_session->ViewOnly());
        m_viewModel.ShowStats(m_profile.showPerformanceOverlay);
        m_viewModel.SharedClipboard(preferences.EnableSharedClipboard);
        m_viewModel.FileTransfer(preferences.EnableFileTransfer);
        m_viewModel.Volume(preferences.ClientOutputVolume);
        m_viewModel.Muted(m_viewModel.Volume() == 0);
        m_previousVolume = m_viewModel.Volume() > 0 ? static_cast<int>(m_viewModel.Volume()) : 100;
        m_displayMode = static_cast<int>(preferences.DisplayMode);
        if (auto found = preferences.RemoteSessionProfiles.find(m_session->DeviceId()); found != preferences.RemoteSessionProfiles.end())
        {
            m_scalePercent = std::clamp(found->second.ScalePercent, 25, 100);
            m_hasFpsOverride = found->second.Fps != 0;
            if (m_hasFpsOverride) m_fpsPreference = found->second.Fps;
            m_autoAdjustBitrate = found->second.AutoAdjustBitrate;
            if (found->second.BitrateKbps > 0) m_preferredBitrateKbps = found->second.BitrateKbps;
            m_keyboardMapping = static_cast<int>(found->second.KeyboardMapping);
            m_preferVirtualKeyboard = found->second.PreferVirtualKeyboard;
            m_savedDisplayIndex = found->second.DisplayIndex;
            m_viewModel.SharedClipboard(found->second.SharedClipboard);
            m_viewModel.FileTransfer(found->second.FileTransfer);
        }
        if (m_isLan)
        {
            InstallHostDriversItem().Visibility(Visibility::Collapsed);
            UninstallHostDriversItem().Visibility(Visibility::Collapsed);
            AutomaticRelayFallbackItem().Visibility(Visibility::Collapsed);
            m_viewModel.SharedClipboard(false);
            m_viewModel.FileTransfer(false);
        }
        else
        {
            ClipboardStatusSummary().Text(Core::LocalizationService::GetString(L"Session_ClipboardIdle"));
            FileTransferItem().Text(Core::LocalizationService::GetString(L"Session_FileTransferHeader"));
            InstallHostDriversItem().Visibility(Visibility::Visible);
            UninstallHostDriversItem().Visibility(Visibility::Visible);
            AutomaticRelayFallbackItem().Visibility(Visibility::Visible);
        }
        UpdateClipboardVisibility();
        VsyncItem().IsChecked(m_profile.enableVsync);
        HdrItem().IsChecked(m_profile.enableHdr);
        YuvItem().IsChecked(m_profile.enableYuv444);
        VirtualSpeakerItem().IsChecked(m_profile.enableVirtualSpeaker);
        VirtualMicItem().IsChecked(m_profile.enableVirtualMic);
        VirtualKeyboardItem().IsChecked(m_preferVirtualKeyboard);
        const auto remembered = preferences.RemoteSessionWindowSizes.find(m_session->DeviceId());
        if (remembered == preferences.RemoteSessionWindowSizes.end() || !RestoreWindowPlacement(remembered->second, true))
        {
            Core::ResizeWindowWithDpi(AppWindow(), *this, 1280, 800);
            Core::CenterWindowOnScreen(AppWindow(), 1280, 800);
        }
        CaptureWindowPlacement();
        if (m_profile.windowMode == 1 || remembered == preferences.RemoteSessionWindowSizes.end() || remembered->second.IsMaximized)
        {
            if (auto presenter = AppWindow().Presenter().try_as<Microsoft::UI::Windowing::OverlappedPresenter>())
                presenter.Maximize();
            CaptureWindowPlacement();
        }
        m_trackingWindowPlacement = true;
        if (m_loaded) Start();
        return true;
    }

    void RemoteSessionWindow::Root_Loaded(IInspectable const&, RoutedEventArgs const&)
    {
        m_loaded = true;
        Start();
    }

    void RemoteSessionWindow::Start()
    {
        if (!m_session || m_started || m_closed) return;
        const auto scale = std::max(0.1f, VideoPanel().CompositionScaleX());
        const auto width = std::max(64, static_cast<int>(std::ceil(std::max(320.0, VideoPanel().ActualWidth()) * scale)));
        const auto height = std::max(64, static_cast<int>(std::ceil(std::max(200.0, VideoPanel().ActualHeight()) * scale)));
        ConnectionProgressRing().IsActive(true);
        if (!m_session->Start(get_abi(VideoPanel()), width, height, scale))
        {
            m_viewModel.StatusText(::Osmium::Core::LocalizationService::GetString(L"Ui_StateVideoInitFailed"));
            m_viewModel.Waiting(false);
            m_session->Finish();
            Close();
            return;
        }
        m_started = true;
        UpdateEffectiveFps();
        m_startTime = std::chrono::steady_clock::now();
        m_session->Invoke<decltype(&Osmium_ClientSetDisplayMode)>("Osmium_ClientSetDisplayMode", m_displayMode);
        ApplyNativeViewRotation(m_quarterTurns);
        RefreshLocalMicMenu();
        ApplyVirtualAudio();
        ApplyVolume();
        ApplyMouseMode();
        Resize();
        InputSurface().Focus(FocusState::Programmatic);
        SyncKeyboardCapture();
        m_timer.Start();
        if (m_profile.windowMode == 0) Fullscreen_Click(nullptr, nullptr);
    }

    void RemoteSessionWindow::Stop() noexcept
    {
        if (m_closed) return;
        StopDesktopPair(false);
        m_closed = true;
        try { FinishOsdDrag(true); } catch (const winrt::hresult_error& error) { OutputDebugStringW(error.message().c_str()); }
        try
        {
            if (m_timer) m_timer.Stop();
        }
        catch (...)
        {
        }
        try
        {
            ReleaseInput();
        }
        catch (...)
        {
        }
        StopKeyboardCapture();
        m_mouseCapture.Release();
        try
        {
            InputSurface().CustomCursor(nullptr);
        }
        catch (...)
        {
        }
        m_cursorCache.clear();
        m_remoteCursorImage = nullptr;
        Core::DestroyCursorHandle(std::exchange(m_remoteCursorImageHandle, nullptr));
        m_remoteCursorImageShape = -1;
        m_blankCursor = nullptr;
        if (m_started) SaveProfile();
        if (m_session) m_session->Finish();
        m_session.reset();
    }

    bool RemoteSessionWindow::CanInput() const noexcept
    {
        return m_started && m_focused && !m_closed && !m_closeConfirmationOpen && !m_menuOpen && !m_virtualDisplayDialogOpen && !(m_fullscreen && m_pointerInFullscreenBar) && !m_linkInterrupted && !m_bossKeyHidden && m_session && !m_session->StopRequested() && !m_session->ViewOnly() && m_hostStatus.InputAllowed;
    }

    void RemoteSessionWindow::Tick()
    {
        if (!m_session || m_closed) return;
        UpdateOsdInteraction();
        CheckSessionVirtualDisplayRequestTimeout();
        UpdateDesktopPair();
        if (m_fullscreenBarHideAt && std::chrono::steady_clock::now() >= *m_fullscreenBarHideAt)
        {
            m_fullscreenBarHideAt.reset();
            if (m_fullscreen && !m_pointerInFullscreenBar && !m_menuOpen && !m_virtualDisplayDialogOpen) CollapseFullscreenBar();
        }
        auto snapshot = m_session->ReadSnapshot();
        if (m_session->StopRequested())
        {
            m_viewModel.StatusText(snapshot.endReason.empty() ? hstring{Core::LocalizationService::GetString(L"Session_Ended")} : to_hstring(snapshot.endReason));
            Close();
            return;
        }
        const bool usesRelay = snapshot.stats.transportRoute == 4;
        const bool relayRouteChanged = usesRelay != m_videoParamsUsesRelay;
        const bool relayQuotaChanged = snapshot.relayBitrateLimitKbps != m_relayBitrateLimitKbps;
        m_videoParamsUsesRelay = usesRelay;
        m_relayBitrateLimitKbps = snapshot.relayBitrateLimitKbps;
        // Mirror C#'s RelayBitrateChanged and RefreshVideoParamsForRoute notifications using the session snapshot.
        // 使用会话快照检测中继路线/额度变化，并及时更新编码参数。
        if (relayRouteChanged || (usesRelay && relayQuotaChanged)) ApplyVideoOptions();
        UpdateTitleNetworkStats(snapshot.stats, !snapshot.endReason.empty());
        if (m_fpsPreference == Core::OsmiumSettings::LocalDisplayFps && std::chrono::steady_clock::now() >= m_localRefreshUntil)
            UpdateEffectiveFps();
        m_firstFrame = snapshot.firstFrame;
        if (m_hostStatus.NativeWidth <= 0 || m_hostStatus.NativeHeight <= 0)
            UpdateNativeResolution(snapshot.stats.nativeWidth, snapshot.stats.nativeHeight);
        const auto now = std::chrono::steady_clock::now();
        if (now >= m_nextRecoveryPoll)
        {
            const auto presenter = AppWindow().Presenter().try_as<Microsoft::UI::Windowing::OverlappedPresenter>();
            const bool visible = AppWindow().IsVisible() && !m_bossKeyHidden &&
                (!presenter || presenter.State() != Microsoft::UI::Windowing::OverlappedPresenterState::Minimized);
            m_recoveryActions = m_session->PollRecovery(visible);
            m_nextRecoveryPoll = now + std::chrono::milliseconds(500);
        }
        const bool interrupted = snapshot.stats.linkSilentMs > 2500 ||
            (m_recoveryActions & (Core::EmbeddedClientSession::LostReturnPath | Core::EmbeddedClientSession::StalledMedia)) != 0;
        if (m_linkInterrupted != interrupted)
        {
            if (interrupted) ReleaseInput();
            m_linkInterrupted = interrupted;
            SyncKeyboardCapture();
        }
        m_cursorShape = snapshot.cursorShape;
        if (snapshot.cursorImageRevision != m_cursorImageRevision)
        {
            m_cursorImageRevision = snapshot.cursorImageRevision;
            auto previousCursor = std::move(m_remoteCursorImage);
            void* previousHandle = std::exchange(m_remoteCursorImageHandle, nullptr);
            m_remoteCursorImageShape = snapshot.cursorImageShape;
            if (snapshot.cursorImage)
            {
                auto cursor = Core::CreateBitmapCursor(std::span<std::uint8_t const>(*snapshot.cursorImage),
                                                       snapshot.cursorImageWidth, snapshot.cursorImageHeight, snapshot.cursorImageHotX,
                                                       snapshot.cursorImageHotY, snapshot.cursorImageHasColor, &m_remoteCursorImageHandle);
                if (cursor) m_remoteCursorImage = *cursor;
            }
            else m_remoteCursorImage = nullptr;
            ApplyRemoteCursor();
            previousCursor = nullptr;
            Core::DestroyCursorHandle(previousHandle);
        }
        if (snapshot.firstFrame)
        {
            m_viewModel.Waiting(false);
            ConnectionProgressRing().IsActive(false);
            m_viewModel.StatusText(interrupted ? hstring(Core::LocalizationService::GetString(L"Session_LinkInterrupted")) :
                hstring(Core::LocalizationService::GetString(L"Session_Connected")));
        }
        if (snapshot.stats.videoWidth > 0 && snapshot.stats.videoHeight > 0)
        {
            m_videoWidth = snapshot.stats.videoWidth;
            m_videoHeight = snapshot.stats.videoHeight;
        }
        if (snapshot.hostStatus != m_lastHostStatus)
        {
            m_lastHostStatus = snapshot.hostStatus;
            if (auto status = Core::HostStatusJson::Parse(m_lastHostStatus)) ApplyHostStatus(std::move(*status));
        }
        if (snapshot.systemDisplay != m_lastSystemDisplay)
        {
            m_lastSystemDisplay = snapshot.systemDisplay;
            m_systemDisplay = Core::HostStatusJson::ParseSystemDisplay(m_lastSystemDisplay);
            RefreshHostDisplaySettingMenus();
            UpdateHostControlState();
        }
        if (m_pendingDisplayIndex >= 0 && std::chrono::steady_clock::now() - m_displaySwitchStarted > std::chrono::milliseconds(1200))
        {
            m_pendingDisplayIndex = -1;
            UpdateHostControlState();
        }
        if (!m_restoredDisplay && snapshot.firstFrame && m_hostStatusReceived)
        {
            m_restoredDisplay = true;
            const auto& virtualDisplay = m_hostStatus.SessionVirtualDisplay;
            const bool viewingVirtual = virtualDisplay && virtualDisplay->Index >= 0 && virtualDisplay->Index == m_hostStatus.ActiveDisplayIndex;
            const bool savedIsVirtual = virtualDisplay && virtualDisplay->Index == m_savedDisplayIndex;
            if (!viewingVirtual && !savedIsVirtual && m_savedDisplayIndex >= 0 && m_savedDisplayIndex != m_hostStatus.ActiveDisplayIndex &&
                std::ranges::find(m_hostStatus.Displays, m_savedDisplayIndex, &Core::HostDisplayStatus::Index) != m_hostStatus.Displays.end())
                SwitchDisplay(m_savedDisplayIndex);
        }
        if (!m_viewModel.HostNotice().empty() && std::chrono::steady_clock::now() >= m_noticeExpires)
        {
            m_viewModel.HostNotice(L"");
            m_hostNoticeKey.clear();
            m_hostNoticeArgumentCount = 0;
        }
        const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - m_startTime).count();
        const auto& stats = snapshot.stats;
        UpdateNetworkWarning(stats, now);
        UpdatePerformanceHud(stats, seconds);
        UpdateAuxFeatures(snapshot);
        SampleNetworkOsd(stats);
        UpdateMouseCapture();
        ApplyRemoteCursor();
        m_session->Invoke<decltype(&Osmium_ClientPollInput)>("Osmium_ClientPollInput", CanInput() && HasInputFocus() ? 1 : 0);
    }

    void RemoteSessionWindow::Video_SizeChanged(IInspectable const&, SizeChangedEventArgs const&)
    {
        Resize();
    }

    void RemoteSessionWindow::Resize()
    {
        if (!m_started || !m_session || m_closed) return;
        const auto scale = std::max(0.1f, VideoPanel().CompositionScaleX());
        const auto width = std::max(64, static_cast<int>(std::ceil(VideoPanel().ActualWidth() * scale)));
        const auto height = std::max(64, static_cast<int>(std::ceil(VideoPanel().ActualHeight() * scale)));
        if (width == m_lastWidth && height == m_lastHeight && scale == m_lastScale) return;
        m_lastWidth = width; m_lastHeight = height; m_lastScale = scale;
        m_session->Invoke<decltype(&Osmium_ClientResize)>("Osmium_ClientResize", width, height, scale);
    }

    void RemoteSessionWindow::SessionMenu_Opening(IInspectable const&, IInspectable const&)
    {
        OsdPositionLockItem().IsChecked(m_osdPositionLocked);
        OsdPositionResetItem().IsEnabled(!m_osdPositionLocked && (m_osdLayout.Performance || m_osdLayout.Network));
        m_menuOpen = true;
        m_fullscreenBarHideAt.reset();
        ReleaseInput();
        SyncKeyboardCapture();
        RefreshHostMenus();
        AutomaticRelayFallbackItem().Text(Core::LocalizationService::GetString(L"Session_AutomaticRelayFallback"));
        AutomaticRelayFallbackItem().IsChecked(m_automaticRelayFallback);
        RefreshLocalMicMenu();
        RefreshFrameRateMenu();
        RefreshResolutionMenu();
        ControllerMouseItem().IsChecked(m_profile.mouseMode == 0);
        VirtualMouseItem().IsChecked(m_profile.mouseMode == 1);
        SmartMouseItem().IsChecked(m_profile.mouseMode == 2);
        const std::array items{ FitItem(), StretchItem(), OriginalItem(), FillItem(), ExpandItem(), TileItem() };
        for (std::size_t i = 0; i < items.size(); ++i) items[i].IsChecked(m_displayMode == static_cast<int>(i));
        PhysicalItem().IsChecked(m_keyboardMapping == 0);
        LayoutItem().IsChecked(m_keyboardMapping == 1);
        PhysicalItem().IsEnabled(m_physicalKeyboard);
        LayoutItem().IsEnabled(m_physicalKeyboard);
        VirtualKeyboardItem().IsEnabled(m_physicalKeyboard && m_hostStatus.VirtualKeyboardAllowed);
        ShellAssistanceMenuItem().Text(hstring(Core::LocalizationService::GetString(L"Shell_MenuAction")));
        ShellAssistanceMenuItem().IsEnabled(m_session && !m_isLan);
    }

    winrt::event_token RemoteSessionWindow::RemoteTerminalRequested(
        winrt::Windows::Foundation::EventHandler<winrt::Windows::Foundation::IInspectable> const& handler)
    {
        return m_remoteTerminalRequested.add(handler);
    }

    void RemoteSessionWindow::RemoteTerminalRequested(winrt::event_token const& token)
    {
        m_remoteTerminalRequested.remove(token);
    }

    void RemoteSessionWindow::OpenRemoteTerminal_Click(IInspectable const&, RoutedEventArgs const&)
    {
        if (!m_session || m_isLan) return;
        m_remoteTerminalRequested(*this, winrt::box_value(hstring(m_session->Id())));
    }

    void RemoteSessionWindow::DisplayMode_Click(IInspectable const& sender, RoutedEventArgs const&)
    {
        ReleaseMouseCapture();
        const auto mode = std::clamp(TagValue(sender), 0, 5);
        m_displayMode = mode;
        ResetPan();
        if (m_session) m_session->Invoke<decltype(&Osmium_ClientSetDisplayMode)>("Osmium_ClientSetDisplayMode", m_displayMode);
        try
        {
            // Persist immediately because this is also the default applied to subsequent remote sessions.
            // 该选项同时作为后续会话的默认值，沿用旧版在用户选择时立即持久化的行为。
            Core::SettingsService service(Core::ExecutableDirectory());
            auto settings = service.ReadSettings();
            const auto preference = static_cast<Core::RemoteDisplayMode>(mode);
            if (settings.DisplayMode != preference)
            {
                settings.DisplayMode = preference;
                service.SaveSettings(settings);
            }
        }
        catch (std::exception const& error)
        {
            OutputDebugStringA((std::string("Could not save the remote display mode: ") + error.what() + "\r\n").c_str());
        }
        catch (...)
        {
            OutputDebugStringW(L"Could not save the remote display mode.\r\n");
        }
        ShowLocalizedHostNotice(L"Session_AspectChanged");
        m_noticeExpires = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    }

    void RemoteSessionWindow::Rotate_Click(IInspectable const& sender, RoutedEventArgs const&)
    {
        ReleaseMouseCapture();
        const auto delta = TagValue(sender);
        const int quarterTurns = delta == 0 ? 0 : (m_quarterTurns + delta + 4) % 4;
        if (!ApplyNativeViewRotation(quarterTurns)) return;
        ResetPan();
    }

    bool RemoteSessionWindow::ApplyNativeViewRotation(int quarterTurns)
    {
        if (!m_session || m_closed || m_session->StopRequested()) return false;
        try
        {
            m_session->Invoke<decltype(&Osmium_ClientSetViewRotation)>("Osmium_ClientSetViewRotation", quarterTurns);
            m_quarterTurns = quarterTurns;
            ViewRotationMenu().IsEnabled(true);
            return true;
        }
        catch (winrt::hresult_error const& error)
        {
            if (error.code() != HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND)) throw;
            // Older engines may not export rotation; preserve the session and disable only this optional menu.
            // 旧版引擎可能没有旋转导出；只禁用此可选菜单，不中断远程会话。
            m_quarterTurns = 0;
            ViewRotationMenu().IsEnabled(false);
            return false;
        }
    }

    void RemoteSessionWindow::Vsync_Click(IInspectable const&, RoutedEventArgs const&)
    {
        m_profile.enableVsync = VsyncItem().IsChecked();
        if (m_session) m_session->Invoke<decltype(&Osmium_ClientSetVsync)>("Osmium_ClientSetVsync", m_profile.enableVsync ? 1 : 0);
    }

    Core::HostSessionVirtualDisplayStatus const* RemoteSessionWindow::GetViewedSessionVirtualDisplay(
        Core::HostSessionStatus const& status) noexcept
    {
        // The session display can exist without being the current stream source; only its active index sizes this stream.
        // 会话虚拟屏可能已创建但未选中；码率应按当前实际采集的显示器计算。
        const auto& display = status.SessionVirtualDisplay;
        return display && display->Index >= 0 && display->Index == status.ActiveDisplayIndex ? &*display : nullptr;
    }

    void RemoteSessionWindow::ApplyVideoOptions()
    {
        if (!m_session || !m_started || m_closed) return;
        const bool useNative = m_profile.targetWidth <= 0 || m_profile.targetHeight <= 0;
        const auto [effectiveWidth, effectiveHeight] = FitVideoSize(m_nativeWidth, m_nativeHeight, m_profile.targetWidth, m_profile.targetHeight);
        if (m_autoAdjustBitrate)
        {
            const auto* display = GetViewedSessionVirtualDisplay(m_hostStatus);
            const int bitrateWidth = display ? display->Width : effectiveWidth;
            const int bitrateHeight = display ? display->Height : effectiveHeight;
            const int bitrateFps = display ? display->RefreshRate : m_profile.fps;
            m_profile.bitrateKbps = Core::OsmiumSettings::GetDefaultBitrateKbps(
                bitrateWidth, bitrateHeight, bitrateFps, m_profile.enableYuv444);
        }
        else if (m_preferredBitrateKbps > 0)
            m_profile.bitrateKbps = m_preferredBitrateKbps;
        int maxBitrate = m_session->Preferences().UnlockBitrate ? 500000 : 150000;
        if (m_videoParamsUsesRelay)
            // A cloud-relay quota can be lower than the user's local bitrate ceiling.
            // 云中继配额优先于本机解锁的码率上限。
            maxBitrate = std::min(maxBitrate, std::max(500, m_relayBitrateLimitKbps));
        m_profile.bitrateKbps = std::clamp(m_profile.bitrateKbps, 500, maxBitrate);
        m_session->Invoke<decltype(&Osmium_ClientUpdateVideoParams)>("Osmium_ClientUpdateVideoParams",
                                                                     useNative ? 0 : effectiveWidth, useNative ? 0 : effectiveHeight, m_profile.fps, m_profile.bitrateKbps,
                                                                     m_profile.enableHdr ? 1 : 0, m_profile.enableYuv444 ? 1 : 0);
    }

    void RemoteSessionWindow::VideoOptions_Click(IInspectable const&, RoutedEventArgs const&)
    {
        m_profile.enableHdr = HdrItem().IsChecked();
        m_profile.enableYuv444 = YuvItem().IsChecked();
        ApplyVideoOptions();
    }

    void RemoteSessionWindow::UpdateNativeResolution(int width, int height)
    {
        if (width <= 0 || height <= 0) return;
        if (m_nativeResolutionKnown && m_nativeWidth == width && m_nativeHeight == height) return;
        m_nativeWidth = width;
        m_nativeHeight = height;
        m_nativeResolutionKnown = true;
        ApplyVideoOptions();
    }

    void RemoteSessionWindow::RefreshResolutionMenu()
    {
        using Core::LocalizationService;
        struct ScaleOption
        {
            std::wstring label;
            int percent;
            int width;
            int height;
        };

        auto const w = m_nativeWidth;
        auto const h = m_nativeHeight;
        const std::array nativeArgs{ std::to_wstring(w), std::to_wstring(h) };
        NativeResolutionItem().Text(m_nativeResolutionKnown ? LocalizationService::Format(L"Session_NativeResFmt", nativeArgs)
                                    : LocalizationService::GetString(L"Session_NativeResUnknown"));
        std::vector<ScaleOption> choices{ { std::wstring(LocalizationService::Format(L"Session_ScaleNativeFmt", nativeArgs)), 100, w, h } };
        for (int percent : {85, 75, 60, 50, 35})
        {
            auto const [sw, sh] = ScaledVideoSize(w, h, percent / 100.0);
            if (sw >= w || sh >= h) continue;
            const std::array args{ std::to_wstring(percent), std::to_wstring(sw), std::to_wstring(sh) };
            choices.push_back({ std::wstring(LocalizationService::Format(L"Session_ScalePercentFmt", args)), percent, sw, sh });
        }

        auto addBox = [&](int rw, int rh, int fw, int fh)
            {
                const std::array args{ std::to_wstring(rw), std::to_wstring(rh), std::to_wstring(fw), std::to_wstring(fh) };
                choices.push_back({ std::wstring(LocalizationService::Format(L"Session_ScaleBoxFmt", args)), 0, fw, fh });
            };

        constexpr std::array<std::pair<int, int>, 4> presets{ { { 2560, 1440 },{ 1920, 1080 },{ 1600, 900 },{ 1280, 720 } } };
        for (auto [rw, rh] : presets)
        {
            if (w < h) std::swap(rw, rh);
            auto const [fw, fh] = FitVideoSize(w, h, rw, rh);
            if (fw < w && fh < h && !std::ranges::any_of(choices, [&](auto const& option)
                                                         {
                                                             return option.width == fw && option.height == fh;
                                                         }))
                addBox(rw, rh, fw, fh);
        }

        std::size_t selected{};
        if (m_profile.targetWidth > 0 && m_profile.targetHeight > 0)
        {
            auto const [fw, fh] = FitVideoSize(w, h, m_profile.targetWidth, m_profile.targetHeight);
            const auto match = std::ranges::find_if(choices, [&](auto const& option)
                                                    {
                                                        return std::abs(option.width - fw) <= 8 && std::abs(option.height - fh) <= 8;
                                                    });
            if (match != choices.end()) selected = static_cast<std::size_t>(std::distance(choices.begin(), match));
            else if (fw < w || fh < h)
            {
                selected = choices.size();
                addBox(m_profile.targetWidth, m_profile.targetHeight, fw, fh);
            }
        }
        else
        {
            const auto match = std::ranges::find(choices, m_scalePercent, &ScaleOption::percent);
            if (match != choices.end()) selected = static_cast<std::size_t>(std::distance(choices.begin(), match));
        }

        auto menu = ResolutionMenu();
        menu.Items().Clear();
        for (std::size_t index = 0; index < choices.size(); ++index)
        {
            auto const& option = choices[index];
            RadioMenuFlyoutItem item;
            item.GroupName(L"ResolutionScale");
            item.Text(option.label);
            item.IsChecked(index == selected);
            item.Click([weak = get_weak(), percent = option.percent, width = option.width, height = option.height](auto const&, auto const&)
                       {
                           if (auto self = weak.get())
                           {
                               self->m_scalePercent = percent > 0 ? percent : 100;
                               self->m_profile.targetWidth = percent == 100 ? 0 : width;
                               self->m_profile.targetHeight = percent == 100 ? 0 : height;
                               self->SaveProfile(false, true);
                               self->ApplyVideoOptions();
                           }
                       });
            menu.Items().Append(item);
        }
    }

    void RemoteSessionWindow::RefreshFrameRateMenu()
    {
        using Core::OsmiumSettings;
        using Core::LocalizationService;
        auto menu = FrameRateMenu();
        menu.Items().Clear();
        std::vector<int> choices{ OsmiumSettings::FollowHostFps, OsmiumSettings::LocalDisplayFps };
        choices.insert(choices.end(), OsmiumSettings::StreamFpsPresets.begin(), OsmiumSettings::StreamFpsPresets.end());
        if (m_fpsPreference > 0 && std::ranges::find(choices, m_fpsPreference) == choices.end())
            choices.push_back(m_fpsPreference);

        for (const int fps : choices)
        {
            RadioMenuFlyoutItem item;
            item.GroupName(L"FrameRate");
            item.Tag(box_value(to_hstring(fps)));
            item.IsChecked(fps == m_fpsPreference);
            if (fps == OsmiumSettings::FollowHostFps)
                item.Text(LocalizationService::GetString(L"Set_FpsFollowHost"));
            else if (fps == OsmiumSettings::LocalDisplayFps)
                item.Text(LocalizationService::GetString(L"Set_FpsLocalDisplay"));
            else
            {
                const std::array arguments{ std::to_wstring(fps) };
                item.Text(LocalizationService::Format(L"Settings_FrameRateFmt", arguments));
            }
            item.Click([weak = get_weak()](IInspectable const& sender, RoutedEventArgs const& args)
                       {
                           if (auto self = weak.get()) self->Fps_Click(sender, args);
                       });
            menu.Items().Append(item);
        }
    }

    void RemoteSessionWindow::UpdateEffectiveFps()
    {
        using Core::OsmiumSettings;
        if (!m_session || !m_started || m_closed) return;
        int hostHz{};
        if (const auto display = std::ranges::find(m_hostStatus.Displays, m_hostStatus.ActiveDisplayIndex, &Core::HostDisplayStatus::Index);
            display != m_hostStatus.Displays.end())
            hostHz = display->RefreshRate;
        if (m_fpsPreference == OsmiumSettings::LocalDisplayFps && std::chrono::steady_clock::now() >= m_localRefreshUntil)
        {
            m_localRefreshRate = Core::WindowRefreshRate(AppWindow());
            m_localRefreshUntil = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        }
        const int fps = OsmiumSettings::ResolveStreamFps(m_fpsPreference, m_localRefreshRate, hostHz);
        if (m_profile.fps == fps) return;
        m_profile.fps = fps;
        ApplyVideoOptions();
    }

    void RemoteSessionWindow::Fps_Click(IInspectable const& sender, RoutedEventArgs const&)
    {
        m_fpsPreference = TagValue(sender);
        m_hasFpsOverride = true;
        m_localRefreshUntil = {};
        UpdateEffectiveFps();
        SaveProfile();
    }

    void RemoteSessionWindow::KeyboardMapping_Click(IInspectable const& sender, RoutedEventArgs const&)
    {
        ReleaseInput();
        m_keyboardMapping = TagValue(sender);
    }

    void RemoteSessionWindow::VirtualKeyboard_Click(IInspectable const&, RoutedEventArgs const&)
    {
        m_preferVirtualKeyboard = VirtualKeyboardItem().IsChecked();
        if (m_session && m_physicalKeyboard && !m_session->ViewOnly())
            m_session->Invoke<decltype(&Osmium_ClientPreferVirtualKeyboard)>("Osmium_ClientPreferVirtualKeyboard", m_preferVirtualKeyboard ? 1 : 0);
    }

    void RemoteSessionWindow::SystemAction_Click(IInspectable const& sender, RoutedEventArgs const&)
    {
        if (!m_session || m_session->ViewOnly() || !m_hostStatus.InputAllowed) return;
        const auto action = TagValue(sender);
        if ((action == 4 || action == 5) && !m_hostStatus.AllowDriverManagement) return;
        m_session->Invoke<decltype(&Osmium_ClientSendSystemAction)>("Osmium_ClientSendSystemAction", action);
    }

    void RemoteSessionWindow::CopyStats_Click(IInspectable const&, RoutedEventArgs const&)
    {
        Core::ClipboardService::WriteText(m_viewModel.StatsText());
    }

    bool RemoteSessionWindow::RestoreWindowPlacement(Core::RemoteSessionWindowSize const& placement, bool recenter)
    {
        if (placement.Width < 360 || placement.Height < 320) return false;
        const auto window = AppWindow();
        const auto display = winrt::Microsoft::UI::Windowing::DisplayArea::GetFromWindowId(window.Id(),
                                                                                           winrt::Microsoft::UI::Windowing::DisplayAreaFallback::Primary);
        if (!display) return false;
        const auto area = display.WorkArea();
        const auto scale = Core::WindowDpiScale(window);
        const auto width = static_cast<int>(std::min(static_cast<double>(area.Width), std::nearbyint(placement.Width * scale)));
        const auto height = static_cast<int>(std::min(static_cast<double>(area.Height), std::nearbyint(placement.Height * scale)));
        if (width <= 0 || height <= 0) return false;
        window.Resize(winrt::Windows::Graphics::SizeInt32{ width, height });
        if (recenter) Core::CenterWindowOnScreen(window, width, height);
        return true;
    }

    void RemoteSessionWindow::CaptureWindowPlacement()
    {
        using namespace Microsoft::UI::Windowing;
        if (m_fullscreen || m_closed) return;
        const auto window = AppWindow();
        const auto presenter = window.Presenter().try_as<OverlappedPresenter>();
        if (!presenter) return;
        if (presenter.State() == OverlappedPresenterState::Maximized)
        {
            if (m_lastWindowPlacement) m_lastWindowPlacement->IsMaximized = true;
            return;
        }
        if (presenter.State() != OverlappedPresenterState::Restored) return;
        const auto size = window.Size();
        const auto scale = Core::WindowDpiScale(window);
        const auto width = static_cast<int>(std::nearbyint(size.Width / scale));
        const auto height = static_cast<int>(std::nearbyint(size.Height / scale));
        if (width >= 360 && height >= 320)
            m_lastWindowPlacement = Core::RemoteSessionWindowSize{ width, height, false };
    }

    void RemoteSessionWindow::Fullscreen_Click(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_immersiveFullscreen)
        {
            ImmersiveFullscreen_Click(nullptr, nullptr);
            return;
        }
        using namespace Microsoft::UI::Windowing;
        const auto window = AppWindow();
        if (!m_fullscreen)
        {
            CaptureWindowPlacement();
            m_fullscreen = true;
            UpdateDisplayTabSelection();
            window.SetPresenter(AppWindowPresenterKind::FullScreen);
            Grid::SetRow(SessionToolbar(), 1);
            SessionToolbar().VerticalAlignment(VerticalAlignment::Top);
            FullscreenCollapseButton().Visibility(Visibility::Visible);
            FullscreenCornerMenu().Visibility(Visibility::Visible);
            UpdateFullscreenBarCorner();
            CollapseFullscreenBar();
        }
        else
        {
            window.SetPresenter(AppWindowPresenterKind::Overlapped);
            if (m_lastWindowPlacement && !m_lastWindowPlacement->IsMaximized)
                RestoreWindowPlacement(*m_lastWindowPlacement, false);
            else if (auto presenter = window.Presenter().try_as<OverlappedPresenter>())
                presenter.Maximize();
            m_fullscreen = false;
            UpdateDisplayTabSelection();
            m_fullscreenBarHideAt.reset();
            m_pointerInFullscreenBar = false;
            FullscreenRevealButton().Visibility(Visibility::Collapsed);
            FullscreenCollapseButton().Visibility(Visibility::Collapsed);
            FullscreenCornerMenu().Visibility(Visibility::Collapsed);
            Grid::SetRow(SessionToolbar(), 0);
            SessionToolbar().VerticalAlignment(VerticalAlignment::Stretch);
            SessionToolbar().Visibility(Visibility::Visible);
            CaptureWindowPlacement();
        }
        FullscreenMenuItem().Text(Core::LocalizationService::GetString(m_fullscreen ? L"Session_FullscreenExit" : L"Session_FullscreenEnter"));
    }

    void RemoteSessionWindow::CollapseFullscreenBar()
    {
        if (!m_fullscreen || m_closed) return;
        m_fullscreenBarHideAt.reset();
        m_pointerInFullscreenBar = false;
        SessionToolbar().Visibility(Visibility::Collapsed);
        FullscreenRevealButton().Visibility(Visibility::Visible);
        InputSurface().Focus(FocusState::Programmatic);
    }

    void RemoteSessionWindow::UpdateFullscreenBarCorner()
    {
        FullscreenRevealButton().HorizontalAlignment(m_fullscreenBarOnLeft ? HorizontalAlignment::Left : HorizontalAlignment::Right);
        FullscreenLeftItem().IsChecked(m_fullscreenBarOnLeft);
        FullscreenRightItem().IsChecked(!m_fullscreenBarOnLeft);
    }

    void RemoteSessionWindow::ScheduleFullscreenBarHide()
    {
        if (m_fullscreen && !m_pointerInFullscreenBar && !m_menuOpen && !m_virtualDisplayDialogOpen && SessionToolbar().Visibility() == Visibility::Visible)
            m_fullscreenBarHideAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(650);
    }

    void RemoteSessionWindow::FullscreenReveal_Click(IInspectable const&, RoutedEventArgs const&)
    {
        if (!m_fullscreen || m_closed) return;
        m_fullscreenBarHideAt.reset();
        m_pointerInFullscreenBar = true;
        ReleaseInput();
        SessionToolbar().Visibility(Visibility::Visible);
        FullscreenRevealButton().Visibility(Visibility::Collapsed);
        SessionMenuButton().Focus(FocusState::Programmatic);
    }

    void RemoteSessionWindow::FullscreenCollapse_Click(IInspectable const&, RoutedEventArgs const&)
    {
        CollapseFullscreenBar();
    }

    void RemoteSessionWindow::FullscreenCorner_Click(IInspectable const& sender, RoutedEventArgs const&)
    {
        m_fullscreenBarOnLeft = unbox_value<hstring>(sender.as<RadioMenuFlyoutItem>().Tag()) == L"Left";
        try
        {
            Core::SettingsService service(Core::ExecutableDirectory());
            auto settings = service.ReadSettings();
            settings.FullscreenBarOnLeft = m_fullscreenBarOnLeft;
            service.SaveSettings(settings);
        }
        catch (...)
        {
        }
        UpdateFullscreenBarCorner();
        CollapseFullscreenBar();
    }

    void RemoteSessionWindow::FullscreenBar_PointerEntered(IInspectable const&, PointerRoutedEventArgs const&)
    {
        if (!m_fullscreen) return;
        m_pointerInFullscreenBar = true;
        m_fullscreenBarHideAt.reset();
        ReleaseInput();
    }

    void RemoteSessionWindow::FullscreenBar_PointerExited(IInspectable const&, PointerRoutedEventArgs const&)
    {
        if (!m_fullscreen) return;
        m_pointerInFullscreenBar = false;
        ScheduleFullscreenBarHide();
    }

    void RemoteSessionWindow::Disconnect_Click(IInspectable const&, RoutedEventArgs const&)
    {
        Close();
    }

    fire_and_forget RemoteSessionWindow::SendText_Click(IInspectable const&, RoutedEventArgs const&)
    {
        auto strong = get_strong();
        const auto root = Root().XamlRoot();
        if (!m_session || m_session->StopRequested() || m_session->ViewOnly() || m_closed || m_linkInterrupted ||
            !m_hostStatus.InputAllowed || !root || m_keyboardTextDialogOpen) co_return;
        m_keyboardTextDialogOpen = true;
        SyncKeyboardCapture();
        try
        {
            // The XAML template owns the multiline control; the window ViewModel keeps its value alive across ShowAsync.
            // 多行输入控件由 XAML 模板持有；ViewModel 在 ShowAsync 挂起期间保存输入值。
            m_viewModel.KeyboardText(L"");
            auto dialog = Root().Resources().Lookup(box_value(L"KeyboardTextDialog")).as<ContentDialog>();
            dialog.XamlRoot(root);
            dialog.RequestedTheme(Root().ActualTheme());
            dialog.Title(box_value(Core::LocalizationService::GetString(L"Session_KeyboardSendText")));
            dialog.Content(m_viewModel);
            dialog.ContentTemplate(Root().Resources().Lookup(box_value(L"KeyboardTextDialogContentTemplate")).as<DataTemplate>());
            dialog.PrimaryButtonText(Core::LocalizationService::GetString(L"Session_KeyboardSend"));
            dialog.CloseButtonText(Core::LocalizationService::GetString(L"Dialog_Cancel"));
            if (co_await dialog.ShowAsync() == ContentDialogResult::Primary && m_session &&
                !m_session->StopRequested() && !m_session->ViewOnly() && !m_closed && !m_linkInterrupted && m_hostStatus.InputAllowed)
            {
                const auto text = to_string(m_viewModel.KeyboardText());
                if (!text.empty()) m_session->Invoke<decltype(&Osmium_ClientSendUnicodeText)>("Osmium_ClientSendUnicodeText",
                                                                                              reinterpret_cast<uint8_t const*>(text.data()), static_cast<int>(text.size()));
            }
        }
        catch (...)
        {
        }
        m_keyboardTextDialogOpen = false;
        if (!m_closed)
        {
            InputSurface().Focus(FocusState::Programmatic);
            SyncKeyboardCapture();
        }
    }

    void RemoteSessionWindow::ForwardPointer(PointerRoutedEventArgs const& args)
    {
        if (!CanInput() || m_mouseCapture.Active()) return;
        const auto point = args.GetCurrentPoint(InputSurface());
        const auto viewport = VideoViewport();
        const double left = viewport.X, top = viewport.Y, width = viewport.Width, height = viewport.Height;
        float x{}, y{};
        if (m_desktopPairRequested)
        {
            if (!TryMapDesktopPairPoint(point.Position().X, point.Position().Y, x, y))
            {
                auto [button, down] = ButtonEdge(point.Properties().PointerUpdateKind());
                if (button && !down)
                {
                    if (m_profile.swapMouseButtons && (button == 1 || button == 3)) button = button == 1 ? 3 : 1;
                    m_session->Invoke<decltype(&Osmium_ClientSendMouseButton)>("Osmium_ClientSendMouseButton", button, 0);
                }
                args.Handled(true);
                return;
            }
        }
        else
        {
            auto u = (point.Position().X - left) / std::max(1.0, width);
            auto v = (point.Position().Y - top) / std::max(1.0, height);
            x = static_cast<float>(m_displayMode == 5 ? u - std::floor(u) : std::clamp(u, 0.0, 1.0));
            y = static_cast<float>(m_displayMode == 5 ? v - std::floor(v) : std::clamp(v, 0.0, 1.0));
            switch (m_quarterTurns)
            {
                case 1:
                {
                    const auto old = x; x = y; y = 1 - old; break;
                }
                case 2: x = 1 - x; y = 1 - y; break;
                case 3:
                {
                    const auto old = x; x = 1 - y; y = old; break;
                }
            }
        }
        m_session->Invoke<decltype(&Osmium_ClientSendMouseMove)>("Osmium_ClientSendMouseMove", 1, x, y);
        auto [button, down] = ButtonEdge(point.Properties().PointerUpdateKind());
        if (button)
        {
            if (m_profile.swapMouseButtons && (button == 1 || button == 3)) button = button == 1 ? 3 : 1;
            m_session->Invoke<decltype(&Osmium_ClientSendMouseButton)>("Osmium_ClientSendMouseButton", button, down ? 1 : 0);
        }
        args.Handled(true);
    }

    void RemoteSessionWindow::Input_PointerPressed(IInspectable const&, PointerRoutedEventArgs const& args)
    {
        if (!CanInput()) return;
        InputSurface().Focus(FocusState::Programmatic);
        SyncKeyboardCapture();
        if (m_mouseCapture.Active())
        {
            args.Handled(true); return;
        }
        const auto point = args.GetCurrentPoint(InputSurface());
        if (IsControlDown() &&
            point.Properties().IsLeftButtonPressed() && BeginPan(point.Position()))
        {
            InputSurface().CapturePointer(args.Pointer());
            args.Handled(true);
            return;
        }
        InputSurface().CapturePointer(args.Pointer());
        ForwardPointer(args);
    }

    void RemoteSessionWindow::Input_PointerReleased(IInspectable const&, PointerRoutedEventArgs const& args)
    {
        if (m_mouseCapture.Active())
        {
            args.Handled(true); return;
        }
        if (m_panning)
        {
            m_panning = false; args.Handled(true);
        }
        else ForwardPointer(args);
        InputSurface().ReleasePointerCapture(args.Pointer());
    }

    void RemoteSessionWindow::Input_PointerMoved(IInspectable const&, PointerRoutedEventArgs const& args)
    {
        if (m_mouseCapture.Active())
        {
            args.Handled(true); return;
        }
        if (ContinuePan(args.GetCurrentPoint(InputSurface()).Position())) args.Handled(true);
        else ForwardPointer(args);
    }

    void RemoteSessionWindow::Input_PointerWheelChanged(IInspectable const&, PointerRoutedEventArgs const& args)
    {
        if (!CanInput()) return;
        if (m_mouseCapture.Active())
        {
            args.Handled(true); return;
        }
        auto properties = args.GetCurrentPoint(InputSurface()).Properties();
        const auto delta = properties.MouseWheelDelta();
        auto x = properties.IsHorizontalMouseWheel() ? delta : 0;
        auto y = properties.IsHorizontalMouseWheel() ? 0 : delta;
        if (m_profile.reverseScrollDirection) y = -y;
        m_session->Invoke<decltype(&Osmium_ClientSendMouseWheel)>("Osmium_ClientSendMouseWheel",
                                                                  static_cast<int16_t>(std::clamp(x, -32768, 32767)), static_cast<int16_t>(std::clamp(y, -32768, 32767)));
        args.Handled(true);
    }

    void RemoteSessionWindow::Input_PointerCaptureLost(IInspectable const&, PointerRoutedEventArgs const&)
    {
        if (!m_mouseCapture.Active()) ReleaseInput();
    }
    void RemoteSessionWindow::Input_LostFocus(IInspectable const&, RoutedEventArgs const&)
    {
        ReleaseInput();
        SyncKeyboardCapture();
    }

    void RemoteSessionWindow::ForwardKey(KeyRoutedEventArgs const& args, bool down)
    {
        SyncKeyboardCapture();
        auto vk = static_cast<std::uint16_t>(args.Key());
        if (vk == 0 || vk == 0xE5 || vk == 0xE7 || vk >= 255) return;
        const auto status = args.KeyStatus();
        auto scan = static_cast<uint16_t>((status.ScanCode & 0xff) | (status.IsExtendedKey ? 0xE000 : 0));
        vk = Core::SessionMouseCapture::ExactVirtualKey(vk, scan);
        scan = NormalizeKeyboardScan(vk, scan);
        if (scan == 0xE02A || scan == 0xE036) return;
        if (WasInjectedKeyboardEdge(vk, down, static_cast<std::uint32_t>(GetMessageTime()))) return;
        const auto id = KeyboardKeyId(scan, vk);
        if ((!down || !m_pressedKeys.contains(id)) && HandleShortcut(vk, id, down))
        {
            args.Handled(true); return;
        }
        if (!CanUseLocalKeyboardShortcuts() || !CanForwardKeyboardInput()) return;
        if (down) RecoverKeyboardCapture();
        if (!down && vk == 0x2C && !m_pressedKeys.contains(id)) ForwardKeyboardEdge(scan, vk, true);
        ForwardKeyboardEdge(scan, vk, down);
        args.Handled(true);
    }

    void RemoteSessionWindow::Input_KeyDown(IInspectable const&, KeyRoutedEventArgs const& args)
    {
        ForwardKey(args, true);
    }
    void RemoteSessionWindow::Input_KeyUp(IInspectable const&, KeyRoutedEventArgs const& args)
    {
        ForwardKey(args, false);
    }

    void RemoteSessionWindow::ReleaseInput()
    {
        m_panning = false;
        ReleaseMouseCapture();
        if (!m_session || !m_started)
        {
            m_pressedKeys.clear();
            m_keyboardTouched = false;
            return;
        }
        m_session->Invoke<decltype(&Osmium_ClientReleaseHeldInput)>("Osmium_ClientReleaseHeldInput", 1);
        ReleaseSessionKeyboard();
    }

    void RemoteSessionWindow::SaveProfile(bool rememberLocalMic, bool rememberScale) noexcept
    {
        try
        {
            if (!m_session) return;
            Core::SettingsService service(Core::ExecutableDirectory());
            auto settings = service.ReadSettings();
            settings.DisplayMode = static_cast<Core::RemoteDisplayMode>(m_displayMode);
            settings.ClientOutputVolume = static_cast<int>(m_viewModel.Volume());
            auto& saved = settings.RemoteSessionProfiles[m_session->DeviceId()];
            saved.TargetWidth = m_profile.targetWidth;
            saved.TargetHeight = m_profile.targetHeight;
            saved.ScalePercent = m_scalePercent;
            if (rememberScale) settings.ClientScalePercent = m_scalePercent;
            saved.Fps = m_hasFpsOverride ? m_fpsPreference : 0;
            saved.AutoAdjustBitrate = m_autoAdjustBitrate;
            saved.BitrateKbps = m_preferredBitrateKbps;
            saved.EnableHdr = m_profile.enableHdr;
            saved.EnableYuv444 = m_profile.enableYuv444;
            saved.EnableVsync = m_profile.enableVsync;
            saved.KeyboardMapping = static_cast<Core::RemoteKeyboardMapping>(m_keyboardMapping);
            saved.PreferVirtualKeyboard = m_preferVirtualKeyboard;
            saved.VirtualSpeaker = m_profile.enableVirtualSpeaker;
            saved.VirtualMic = m_profile.enableVirtualMic;
            saved.LocalMicDeviceId = to_hstring(m_profile.localMicDeviceId);
            if (rememberLocalMic) settings.PreferredLocalMicDeviceId = saved.LocalMicDeviceId;
            saved.DisplayIndex = m_savedDisplayIndex;
            if (CanUseClipboard())
            {
                saved.SharedClipboard = m_viewModel.SharedClipboard();
                saved.FileTransfer = m_viewModel.FileTransfer();
            }
            saved.MouseMode = static_cast<Core::RemoteMouseMode>(m_profile.mouseMode);
            if (m_lastWindowPlacement) settings.RemoteSessionWindowSizes[m_session->DeviceId()] = *m_lastWindowPlacement;
            settings.PreferredMouseMode = static_cast<Core::RemoteMouseMode>(m_profile.mouseMode);
            service.SaveSettings(settings);
        }
        catch (...)
        {
        }
    }

    void RemoteSessionWindow::ApplyHostStatus(Core::HostSessionStatus status)
    {
        const bool wasAllowed = m_hostStatus.InputAllowed;
        const bool wasSecure = m_hostStatus.RequiresSecureDesktopInput();
        const bool nativeSizeChanged = status.NativeWidth != m_hostStatus.NativeWidth ||
            status.NativeHeight != m_hostStatus.NativeHeight;
        const bool keyboardChanged = !m_hostStatusReceived || status.PhysicalKeyboard != m_physicalKeyboard;
        const bool actionChanged = !status.LastAction.empty() &&
            (status.LastActionSequence != m_hostStatus.LastActionSequence || status.LastAction != m_hostStatus.LastAction);
        if (status.SmartMouse && status.SmartMouse->Sequence != m_smartMouseSequence)
        {
            m_smartMouseSequence = status.SmartMouse->Sequence;
            m_smartMouseReceived = std::chrono::steady_clock::now();
        }
        ObserveSessionVirtualDisplayStatus(status);
        if (m_pendingDisplayIndex >= 0)
        {
            if (status.ActiveDisplayIndex == m_pendingDisplayIndex ||
                std::chrono::steady_clock::now() - m_displaySwitchStarted > std::chrono::milliseconds(1200))
                m_pendingDisplayIndex = -1;
            else
                // Keep the requested display selected until the host acknowledges or the switch timeout expires.
                // 显示切换待确认期间先沿用目标索引，避免旧状态覆盖用户刚选的屏幕。
                status.ActiveDisplayIndex = m_pendingDisplayIndex;
        }
        const auto* previousVirtual = GetViewedSessionVirtualDisplay(m_hostStatus);
        const auto* currentVirtual = GetViewedSessionVirtualDisplay(status);
        const bool virtualModeChanged = (previousVirtual == nullptr) != (currentVirtual == nullptr) ||
            (previousVirtual && currentVirtual &&
                (previousVirtual->Width != currentVirtual->Width || previousVirtual->Height != currentVirtual->Height ||
                 previousVirtual->RefreshRate != currentVirtual->RefreshRate));
        const int previousNativeWidth = m_nativeWidth;
        const int previousNativeHeight = m_nativeHeight;
        const int previousFps = m_profile.fps;
        m_hostStatus = std::move(status);
        m_hostStatusReceived = true;
        UpdateNativeResolution(m_hostStatus.NativeWidth, m_hostStatus.NativeHeight);
        UpdateEffectiveFps();
        // Native-size and FPS changes already call ApplyVideoOptions; a virtual-only mode transition still needs a bitrate refresh.
        // 虚拟显示器切换（virtual-display transition）即使分辨率/FPS没变，也会改变自动码率的目标尺寸。
        const bool videoInputsChanged = previousNativeWidth != m_nativeWidth || previousNativeHeight != m_nativeHeight ||
            previousFps != m_profile.fps;
        if ((nativeSizeChanged || virtualModeChanged) && !videoInputsChanged) ApplyVideoOptions();
        RefreshDisplayTabs();
        if (keyboardChanged)
        {
            ReleaseInput();
            m_physicalKeyboard = m_hostStatus.PhysicalKeyboard;
            if (m_physicalKeyboard && m_hostStatus.VirtualKeyboardAllowed)
                m_session->Invoke<decltype(&Osmium_ClientPreferVirtualKeyboard)>("Osmium_ClientPreferVirtualKeyboard", m_preferVirtualKeyboard ? 1 : 0);
        }
        if ((wasAllowed && !m_hostStatus.InputAllowed) || (!wasSecure && m_hostStatus.RequiresSecureDesktopInput())) ReleaseInput();
        m_viewModel.InputEnabled(m_hostStatus.InputAllowed && !m_session->ViewOnly());
        if (wasAllowed != m_hostStatus.InputAllowed) UpdateClipboardVisibility();
        SyncKeyboardCapture();
        RefreshSecureDesktopText();
        if (actionChanged)
        {
            const auto& action = m_hostStatus.LastAction;
            static constexpr std::pair<std::wstring_view, std::wstring_view> notices[]{
                {L"SAS_SENT", L"Session_NoticeSasSent"},
                {L"SAS_NEEDS_ADMIN", L"Session_NoticeSasNeedsAdmin"},
                {L"TASKMGR_OPENED", L"Session_NoticeTaskMgrOpened"},
                {L"PRIVACY_SCREEN_UNAVAILABLE", L"Session_PrivacyScreenUnavailable"},
                {L"DRIVER_INSTALLED", L"Session_NoticeDriverInstalled"},
                {L"DRIVER_UNINSTALLED", L"Session_NoticeDriverUninstalled"},
                {L"DRIVER_INSTALL_FAILED", L"Session_NoticeDriverInstallFailed"},
                {L"DRIVER_UNINSTALL_FAILED", L"Session_NoticeDriverUninstallFailed"},
                {L"DRIVER_MGMT_DISABLED", L"Session_NoticeDriverMgmtDisabled"},
                {L"DRIVER_MGMT_DENIED", L"Session_NoticeDriverMgmtDenied"},
                {L"DISPLAY_SETTING_UPDATED", L"Session_HostDisplayUpdated"},
                {L"DISPLAY_SETTING_FAILED", L"Session_HostDisplayFailed"},
                {L"AUDIO_DRIVER_UNAVAILABLE", L"Session_NoticeAudioDriverUnavailable"},
                {L"VIRTUAL_AUDIO_ATTACH_FAILED", L"Session_NoticeVirtualAudioAttachFailed"},
                {L"VIRTUAL_SPEAKER_ROUTE_FAILED", L"Session_NoticeVirtualSpeakerFailed"},
                {L"VIDEO_ENCODER_RECOVERED", L"Session_NoticeHostVideoEncoderRecovered"}
            };
            std::wstring_view notice;
            for (const auto& [code, key] : notices)
                if (action == code) { notice = key; break; }
            if (action == L"AUDIO_UPDATED" || action == L"AUDIO_DRIVER_UNAVAILABLE" ||
                action == L"VIRTUAL_AUDIO_ATTACH_FAILED" || action == L"VIRTUAL_SPEAKER_ROUTE_FAILED")
            {
                m_profile.enableVirtualSpeaker = m_hostStatus.VirtualSpeakerActive;
                m_profile.enableVirtualMic = m_hostStatus.VirtualMicActive;
                VirtualSpeakerItem().IsChecked(m_profile.enableVirtualSpeaker);
                VirtualMicItem().IsChecked(m_profile.enableVirtualMic);
            }
            if (!notice.empty()) ShowLocalizedHostNotice(notice);
        }
        UpdateHostControlState();
    }

    bool RemoteSessionWindow::CanUseSessionVirtualDisplay() const noexcept
    {
        return m_session && m_started && !m_closed && !m_session->StopRequested() && !m_session->ViewOnly() &&
            m_hostStatus.InputAllowed && m_hostStatus.SessionVirtualDisplay.has_value() &&
            !m_desktopPairRequested && !m_hostStatus.RequiresSecureDesktopInput() && m_pendingVirtualDisplayRequest == 0;
    }

    void RemoteSessionWindow::SyncSessionVirtualDisplayMenu()
    {
        using Core::LocalizationService;
        const auto& display = m_hostStatus.SessionVirtualDisplay;
        const bool exists = display && display->Width > 0;
        SessionVirtualDisplayMenu().Visibility(display ? Visibility::Visible : Visibility::Collapsed);
        SessionVirtualDisplayMenu().Text(LocalizationService::GetString(L"Session_VirtualDisplay"));
        SessionVirtualDisplayMenu().IsEnabled(CanUseSessionVirtualDisplay() && !m_virtualDisplayDialogOpen);
        ConfigureVirtualDisplayItem().Text(LocalizationService::GetString(exists ? L"Session_ConfigureVirtualDisplay" : L"Session_CreateVirtualDisplay"));
        RemoveVirtualDisplayItem().Text(LocalizationService::GetString(L"Session_RemoveVirtualDisplay"));
        RemoveVirtualDisplayItem().Visibility(exists ? Visibility::Visible : Visibility::Collapsed);
    }

    void RemoteSessionWindow::SessionVirtualDisplayDialog_PrimaryButtonClick(
        ContentDialog const& dialog, ContentDialogButtonClickEventArgs const& args)
    {
        // The XAML-bound ViewModel owns validation state; this adapter only cancels the dialog's close on invalid input.
        // 校验错误状态由 ViewModel 管理；事件适配器只负责在输入无效时阻止对话框关闭。
        const auto viewModel = dialog.Content().try_as<winrt::Osmium::ViewModels::SessionVirtualDisplayDialogViewModel>();
        const bool valid = viewModel && viewModel.IsValid();
        if (viewModel) viewModel.ShowValidationError(!valid);
        args.Cancel(!valid);
    }

    winrt::fire_and_forget RemoteSessionWindow::ConfigureVirtualDisplay_Click(IInspectable const&, RoutedEventArgs const&)
    {
        auto lifetime = get_strong();
        using Core::LocalizationService;
        if (!CanUseSessionVirtualDisplay() || m_virtualDisplayDialogOpen) co_return;
        const auto root = Root().XamlRoot();
        if (!root) co_return;
        const auto display = *m_hostStatus.SessionVirtualDisplay;
        if (!display.Ready)
        {
            ShowLocalizedHostNotice(L"Session_VirtualDisplayDriverRequired");
            co_return;
        }
        m_virtualDisplayDialogOpen = true;
        SyncKeyboardCapture();
        try
        {
            m_fullscreenBarHideAt.reset();
            ReleaseInput();
            SyncSessionVirtualDisplayMenu();
            const bool exists = display.Width > 0;
            winrt::Osmium::ViewModels::SessionVirtualDisplayDialogViewModel viewModel(
                exists ? display.Width : 1920, exists ? display.Height : 1080, exists ? display.RefreshRate : 60, exists);
            auto dialog = Root().Resources().Lookup(box_value(L"SessionVirtualDisplayDialog")).as<ContentDialog>();
            dialog.XamlRoot(root);
            dialog.RequestedTheme(Root().ActualTheme());
            dialog.Title(box_value(ConfigureVirtualDisplayItem().Text()));
            dialog.Content(viewModel);
            dialog.ContentTemplate(Root().Resources().Lookup(box_value(L"SessionVirtualDisplayDialogContentTemplate")).as<DataTemplate>());
            if (co_await dialog.ShowAsync() == ContentDialogResult::Primary && CanUseSessionVirtualDisplay())
                SendSessionVirtualDisplayRequest(static_cast<int>(viewModel.Width()),
                                                 static_cast<int>(viewModel.Height()),
                                                 static_cast<int>(viewModel.RefreshRate()));
        }
        catch (...)
        {
            if (!m_closed) ShowLocalizedHostNotice(L"Session_VirtualDisplayFailed");
        }
        m_virtualDisplayDialogOpen = false;
        if (!m_closed)
        {
            SyncSessionVirtualDisplayMenu();
            if (!m_menuOpen) InputSurface().Focus(FocusState::Programmatic);
            SyncKeyboardCapture();
            ScheduleFullscreenBarHide();
        }
    }

    void RemoteSessionWindow::RemoveVirtualDisplay_Click(IInspectable const&, RoutedEventArgs const&)
    {
        if (CanUseSessionVirtualDisplay() && !m_virtualDisplayDialogOpen && m_hostStatus.SessionVirtualDisplay->Width > 0)
            SendSessionVirtualDisplayRequest(0, 0, 0);
    }

    void RemoteSessionWindow::SendSessionVirtualDisplayRequest(int width, int height, int refresh)
    {
        using Core::LocalizationService;
        if (!CanUseSessionVirtualDisplay()) return;
        if (width > 0 && !m_hostStatus.SessionVirtualDisplay->Ready)
        {
            ShowLocalizedHostNotice(L"Session_VirtualDisplayDriverRequired");
            return;
        }
        if (++m_nextVirtualDisplayRequest == 0) ++m_nextVirtualDisplayRequest;
        try
        {
            m_session->Invoke<decltype(&Osmium_ClientSetSessionVirtualDisplay)>("Osmium_ClientSetSessionVirtualDisplay",
                                                                                m_nextVirtualDisplayRequest, width, height, refresh);
        }
        catch (...)
        {
            ShowLocalizedHostNotice(L"Session_VirtualDisplayFailed");
            return;
        }
        m_pendingVirtualDisplayRequest = m_nextVirtualDisplayRequest;
        m_virtualDisplayRequestAt = std::chrono::steady_clock::now();
        SyncSessionVirtualDisplayMenu();
        ShowLocalizedHostNotice(width == 0 ? L"Session_VirtualDisplayRemoving" : L"Session_VirtualDisplayApplying");
    }

    void RemoteSessionWindow::ObserveSessionVirtualDisplayStatus(Core::HostSessionStatus& status)
    {
        using Core::LocalizationService;
        using Result = Core::SessionVirtualDisplayResult;
        const auto& display = status.SessionVirtualDisplay;
        if (display && display->Index >= 0 && display->Width > 0)
        {
            auto entry = std::ranges::find(status.Displays, display->Index, &Core::HostDisplayStatus::Index);
            if (entry == status.Displays.end())
            {
                Core::HostDisplayStatus item;
                item.Index = display->Index;
                item.Width = display->Width;
                item.Height = display->Height;
                item.RefreshRate = display->RefreshRate;
                status.Displays.push_back(std::move(item));
                entry = std::prev(status.Displays.end());
            }
            entry->DeviceName = LocalizationService::GetString(L"Session_VirtualDisplay");
        }
        const bool streamFailed = display && display->StreamFailed &&
            (!m_hostStatus.SessionVirtualDisplay || !m_hostStatus.SessionVirtualDisplay->StreamFailed);
        if (streamFailed)
        {
            m_pendingDisplayIndex = -1;
            ShowLocalizedHostNotice(L"Session_VirtualDisplayStreamFailed");
        }
        if (m_pendingVirtualDisplayRequest == 0) return;
        if (!display)
        {
            m_pendingVirtualDisplayRequest = 0;
            ShowLocalizedHostNotice(L"Session_VirtualDisplayRestricted");
            return;
        }
        if (display->RequestId != m_pendingVirtualDisplayRequest) return;
        m_pendingVirtualDisplayRequest = 0;
        if (display->Result == Result::Created || display->Result == Result::Removed) m_pendingDisplayIndex = -1;
        switch (display->Result)
        {
            case Result::Created:
                if (!display->StreamFailed)
                {
                    const std::array arguments{ std::to_wstring(display->Width), std::to_wstring(display->Height), std::to_wstring(display->RefreshRate) };
                    ShowLocalizedHostNotice(L"Session_VirtualDisplayReadyFmt", arguments);
                }
                break;
            case Result::Removed: ShowLocalizedHostNotice(L"Session_VirtualDisplayRemoved"); break;
            case Result::InvalidMode: ShowLocalizedHostNotice(L"Session_VirtualDisplayInvalidMode"); break;
            case Result::DriverUnavailable: ShowLocalizedHostNotice(L"Session_VirtualDisplayDriverRequired"); break;
            case Result::Restricted: ShowLocalizedHostNotice(L"Session_VirtualDisplayRestricted"); break;
            default: ShowLocalizedHostNotice(L"Session_VirtualDisplayFailed"); break;
        }
    }

    void RemoteSessionWindow::CheckSessionVirtualDisplayRequestTimeout()
    {
        if (!m_pendingVirtualDisplayRequest || std::chrono::steady_clock::now() - m_virtualDisplayRequestAt < std::chrono::seconds(20)) return;
        m_pendingVirtualDisplayRequest = 0;
        SyncSessionVirtualDisplayMenu();
        ShowLocalizedHostNotice(L"Session_VirtualDisplayTimedOut");
    }

    void RemoteSessionWindow::UpdateHostControlState()
    {
        m_viewModel.HostDisplayControlsEnabled(CanChangeHostDisplay());
        m_viewModel.DisplaySwitchEnabled(!m_hostStatus.Displays.empty() && !m_hostStatus.ExtendedDisplay &&
                                         !m_desktopPairRequested && m_pendingDisplayIndex < 0);
        UpdateDisplayTabSelection();
        m_viewModel.DriverManagementAllowed(m_hostStatus.AllowDriverManagement && m_hostStatus.InputAllowed);
        m_viewModel.HostPrivacyAllowed(m_hostStatus.AllowPrivacyScreen &&
                                       (!m_hostStatus.RequiresSecureDesktopInput() || m_hostStatus.PrivacyScreenActive));
        m_viewModel.HostPrivacyActive(m_hostStatus.PrivacyScreenActive);
        SyncHostDisplaySettingsMenu();
        SyncSessionVirtualDisplayMenu();
        UpdateDesktopPair(true);
    }

    void RemoteSessionWindow::SwitchDisplay(int index)
    {
        if (!m_session || m_closed || m_hostStatus.ExtendedDisplay ||
            std::ranges::find(m_hostStatus.Displays, index, &Core::HostDisplayStatus::Index) == m_hostStatus.Displays.end()) return;
        const bool wasViewingVirtual = GetViewedSessionVirtualDisplay(m_hostStatus) != nullptr;
        ReleaseInput();
        ResetPan();
        m_pendingDisplayIndex = index;
        m_displaySwitchStarted = std::chrono::steady_clock::now();
        // A virtual display index is valid only for the current session.
        const bool rememberDisplay = (!m_hostStatus.SessionVirtualDisplay || m_hostStatus.SessionVirtualDisplay->Index != index) &&
            m_savedDisplayIndex != index;
        if (rememberDisplay)
        {
            // Persist the selected physical monitor immediately, but do not replace it with a temporary session display.
            // 立即保存被控端物理显示器选择；会话虚拟屏是临时目标，不覆盖用户的物理屏偏好。
            m_savedDisplayIndex = index;
        }
        UpdateHostControlState();
        m_session->Invoke<decltype(&Osmium_ClientSwitchDisplay)>("Osmium_ClientSwitchDisplay", index);
        m_hostStatus.ActiveDisplayIndex = index;
        if (wasViewingVirtual != (GetViewedSessionVirtualDisplay(m_hostStatus) != nullptr) && m_autoAdjustBitrate)
            ApplyVideoOptions();
        if (rememberDisplay) SaveProfile();
        ShowLocalizedHostNotice(L"Session_SwitchingDisplayFmt", std::array{std::to_wstring(index + 1)});
        m_noticeExpires = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    }

    void RemoteSessionWindow::RefreshHostMenus()
    {
        SyncSessionVirtualDisplayMenu();
        auto displayItems = DisplaySelectionMenu().Items();
        displayItems.Clear();
        for (auto const& display : m_hostStatus.Displays)
        {
            RadioMenuFlyoutItem item;
            auto name = display.DeviceName.empty() ? display.Name : display.DeviceName;
            item.Text(std::format(L"{}. {}  {} × {}  {} Hz", display.Index + 1, name, display.Width, display.Height, display.RefreshRate));
            item.GroupName(L"HostDisplay");
            item.Tag(box_value(display.Index));
            item.IsChecked(display.Index == (m_pendingDisplayIndex >= 0 ? m_pendingDisplayIndex : m_hostStatus.ActiveDisplayIndex));
            item.Click([weak = get_weak(), index = display.Index](auto const&, auto const&)
                       {
                           if (auto self = weak.get()) self->SwitchDisplay(index);
                       });
            displayItems.Append(item);
        }
        if (m_hostStatus.Displays.empty())
        {
            MenuFlyoutItem empty;
            empty.Text(Core::LocalizationService::GetString(L"Session_NoDisplays"));
            empty.IsEnabled(false);
            displayItems.Append(empty);
        }
        RefreshHostDisplaySettingMenus();
        UpdateDisplayTabSelection();
    }

    void RemoteSessionWindow::PrivacyScreen_Click(IInspectable const& sender, RoutedEventArgs const&)
    {
        sender.as<ToggleMenuFlyoutItem>().IsChecked(m_hostStatus.PrivacyScreenActive);
        if (!m_session || m_session->ViewOnly() || !m_hostStatus.InputAllowed || !m_viewModel.HostPrivacyAllowed()) return;
        m_session->Invoke<decltype(&Osmium_ClientSendSystemAction)>("Osmium_ClientSendSystemAction", m_hostStatus.PrivacyScreenActive ? 7 : 6);
    }

    void RemoteSessionWindow::SessionMenu_Closed(IInspectable const&, IInspectable const&)
    {
        m_menuOpen = false;
        if (!m_closed && !m_virtualDisplayDialogOpen)
        {
            if (!m_fullscreen || !m_pointerInFullscreenBar) InputSurface().Focus(FocusState::Programmatic);
            ScheduleFullscreenBarHide();
        }
        SyncKeyboardCapture();
    }

    Rect RemoteSessionWindow::VideoViewport()
    {
        const double sw = std::max(1.0, InputSurface().ActualWidth()), sh = std::max(1.0, InputSurface().ActualHeight());
        const auto srcW = m_videoWidth > 0 ? m_videoWidth : m_hostStatus.StreamWidth;
        const auto srcH = m_videoHeight > 0 ? m_videoHeight : m_hostStatus.StreamHeight;
        if (srcW <= 0 || srcH <= 0 || m_displayMode == 1) return { 0, 0, static_cast<float>(sw), static_cast<float>(sh) };
        const double scale = std::max(0.1f, VideoPanel().CompositionScaleX());
        const double vw = (m_quarterTurns % 2 ? srcH : srcW) / scale, vh = (m_quarterTurns % 2 ? srcW : srcH) / scale;
        if (m_displayMode == 5) return { 0, 0, static_cast<float>(vw), static_cast<float>(vh) };
        const auto fit = std::min(sw / vw, sh / vh);
        const auto zoom = m_displayMode == 2 ? 1.0 : m_displayMode == 3 ? std::max(sw / vw, sh / vh) :
            m_displayMode == 4 ? std::max(1.0, fit) : fit;
        const auto w = vw * zoom, h = vh * zoom;
        return { static_cast<float>((sw - w - m_panX * std::max(0.0, w - sw)) * 0.5),
            static_cast<float>((sh - h - m_panY * std::max(0.0, h - sh)) * 0.5),
            static_cast<float>(w), static_cast<float>(h) };
    }

    bool RemoteSessionWindow::BeginPan(Point point)
    {
        if (m_displayMode != 2 && m_displayMode != 3 && m_displayMode != 4) return false;
        const auto viewport = VideoViewport();
        if (viewport.Width <= InputSurface().ActualWidth() + 0.5 && viewport.Height <= InputSurface().ActualHeight() + 0.5) return false;
        ReleaseInput();
        m_panLast = point;
        m_panning = true;
        return true;
    }

    bool RemoteSessionWindow::ContinuePan(Point point)
    {
        if (!m_panning || !m_session) return false;
        const auto viewport = VideoViewport();
        const auto overflowX = std::max(0.0, viewport.Width - InputSurface().ActualWidth());
        const auto overflowY = std::max(0.0, viewport.Height - InputSurface().ActualHeight());
        m_panX = overflowX > 0.5 ? static_cast<float>(std::clamp(m_panX - 2.0 * (point.X - m_panLast.X) / overflowX, -1.0, 1.0)) : 0;
        m_panY = overflowY > 0.5 ? static_cast<float>(std::clamp(m_panY - 2.0 * (point.Y - m_panLast.Y) / overflowY, -1.0, 1.0)) : 0;
        m_panLast = point;
        m_session->Invoke<decltype(&Osmium_ClientSetViewPan)>("Osmium_ClientSetViewPan", m_panX, m_panY);
        return true;
    }

    void RemoteSessionWindow::ResetPan()
    {
        m_panX = m_panY = 0;
        m_panning = false;
        if (m_session) m_session->Invoke<decltype(&Osmium_ClientSetViewPan)>("Osmium_ClientSetViewPan", 0.0f, 0.0f);
    }


    bool RemoteSessionWindow::CanUseClipboard() const noexcept
    {
        return m_session && !m_isLan && !m_session->ViewOnly() && m_hostStatus.InputAllowed;
    }

    void RemoteSessionWindow::UpdateClipboardVisibility()
    {
        const bool allowed = CanUseClipboard();
        ClipboardFilesMenu().Visibility(allowed ? Visibility::Visible : Visibility::Collapsed);
        ClipboardStatusButton().Visibility(allowed && ShowClipboardStatusItem().IsChecked() ?
            Visibility::Visible : Visibility::Collapsed);
    }

    void RemoteSessionWindow::ClipboardStatusVisibility_Click(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_closed || !CanUseClipboard()) return;
        UpdateClipboardVisibility();
    }

    void RemoteSessionWindow::AuxFeatures_Click(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_closed || !CanUseClipboard()) return;
        const auto clipboard = SharedClipboardItem().IsChecked();
        const auto files = FileTransferItem().IsChecked();
        m_session->SetAuxFeatures(clipboard, files);
        m_viewModel.SharedClipboard(clipboard);
        m_viewModel.FileTransfer(files);
        if (!files)
        {
            m_lastTransferProgress.reset();
            m_viewModel.TransferStatus(L"");
        }
        SaveProfile();
        ShowLocalizedHostNotice(clipboard || files ? L"Session_TransferOptionsUpdated" : L"Session_TransferOptionsDisabled");
        m_noticeExpires = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    }

    void RemoteSessionWindow::UpdateClipboardStatus(Core::EmbeddedClientSession::Snapshot const& snapshot)
    {
        const bool enabled = m_viewModel.SharedClipboard();
        if (m_clipboardStatusShown && m_clipboardStatusRevision == snapshot.clipboardRevision &&
            enabled == m_clipboardStatusEnabled) return;
        m_clipboardStatusShown = true;
        m_clipboardStatusRevision = snapshot.clipboardRevision;
        m_clipboardStatusEnabled = enabled;
        using Core::LocalizationService;
        ClipboardStatusSummary().Text(LocalizationService::GetString(enabled ? L"Session_ClipboardIdle" : L"Session_ClipboardDisabled"));
        ClipboardStatusSummary().Visibility(!enabled || (!snapshot.clipboardOutgoing && !snapshot.clipboardIncoming) ?
            Visibility::Visible : Visibility::Collapsed);
        const auto update = [enabled](TextBlock const& row, std::optional<Core::AuxTransferProgress> const& progress)
        {
            row.Visibility(enabled && progress ? Visibility::Visible : Visibility::Collapsed);
            if (!enabled || !progress) return;
            using State = Core::AuxTransferState;
            const bool files = progress->TransferType == Core::AuxTransferType::FileClipboard;
            auto key = L"Session_ClipboardSyncing";
            switch (progress->State)
            {
            case State::Started:
                if (files) key = progress->IsOutgoing ? L"Session_ClipboardFileAwaitingPaste" : L"Session_ClipboardFileReady";
                break;
            case State::Progress: if (files) key = L"Session_ClipboardFileSyncing"; break;
            case State::Completed: key = files ? L"Session_ClipboardFileTransferred" : L"Session_ClipboardDone"; break;
            case State::Cancelled: key = L"Session_ClipboardCancelled"; break;
            case State::Failed:
            case State::Rejected:
                key = progress->RejectReason == Core::AuxTransferRejectReason::TooLarge ? L"Session_ClipboardTooLarge" :
                    files ? L"Session_ClipboardFileSyncFailed" : L"Session_ClipboardSyncFailed";
                break;
            }
            std::wstring status = LocalizationService::GetString(key);
            if (progress->State == State::Progress && progress->TotalBytes > 0)
                status += std::format(L" · {:.0f}%", std::clamp(100.0 * progress->TransferredBytes / progress->TotalBytes, 0.0, 100.0));
            const std::array args{
                LocalizationService::GetString(progress->IsOutgoing ? L"Session_ClipboardToHost" : L"Session_ClipboardFromHost"),
                std::move(status)};
            row.Text(LocalizationService::Format(L"Session_ClipboardStatusFmt", args));
        };
        update(ClipboardOutgoingStatus(), snapshot.clipboardOutgoing);
        update(ClipboardIncomingStatus(), snapshot.clipboardIncoming);
    }

    void RemoteSessionWindow::UpdateAuxFeatures(Core::EmbeddedClientSession::Snapshot const& snapshot)
    {
        const auto features = m_session->ReadAuxFeatures();
        if (!features) return;
        m_viewModel.SharedClipboard(features->Local.SharedClipboardEnabled);
        m_viewModel.FileTransfer(features->Local.FileTransferEnabled);
        UpdateClipboardStatus(snapshot);
        if (snapshot.transferRevision != m_transferRevision)
        {
            m_transferRevision = snapshot.transferRevision;
            if (snapshot.transferProgress)
            {
                const auto& progress = *snapshot.transferProgress;
                if (progress.TransferType == Core::AuxTransferType::FileBatch || progress.TransferType == Core::AuxTransferType::FileWorkspaceData)
                {
                    using State = Core::AuxTransferState;
                    const double percent = progress.State == State::Completed ? 100.0 : progress.TotalBytes > 0 ?
                        std::clamp(100.0 * progress.TransferredBytes / progress.TotalBytes, 0.0, 100.0) : 0.0;
                    m_lastTransferProgress = TransferPresentation{progress.SummaryName, progress.State, percent, progress.IsOutgoing};
                    RefreshTransferProgressText();
                    m_transferExpires = std::chrono::steady_clock::now() +
                        ((progress.State == State::Started || progress.State == State::Progress) ? std::chrono::seconds(30) : std::chrono::seconds(5));
                }
                else if (progress.State == Core::AuxTransferState::Rejected)
                {
                    ShowLocalizedHostNotice(L"Ui_StateClipboardRejected");
                    m_noticeExpires = std::chrono::steady_clock::now() + std::chrono::seconds(4);
                }
            }
        }
        if (features->Local.FileTransferEnabled && features->ConfigAcknowledged && !features->HostAllowsFileTransfer)
        {
            m_lastTransferProgress.reset();
            m_viewModel.TransferStatus(::Osmium::Core::LocalizationService::GetString(L"Ui_StateFileTransferDisabled"));
            m_transferExpires = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        }
        else if (!m_viewModel.TransferStatus().empty() && std::chrono::steady_clock::now() >= m_transferExpires)
        {
            m_lastTransferProgress.reset();
            m_viewModel.TransferStatus(L"");
        }
    }

    void RemoteSessionWindow::RefreshTransferProgressText()
    {
        if (!m_lastTransferProgress) return;
        using ::Osmium::Core::LocalizationService;
        using State = ::Osmium::Core::AuxTransferState;
        const TransferPresentation& progress = *m_lastTransferProgress;
        const std::wstring_view stateKey = progress.State == State::Completed ? L"Session_TransferCompleted" :
            progress.State == State::Failed ? L"Ui_Transfer_failed" :
            progress.State == State::Rejected ? L"Session_TransferRejected" :
            progress.State == State::Cancelled ? L"FileTransfer_Cancelled" : L"FileTransfer_Transferring";
        const std::array arguments{progress.Name, LocalizationService::GetString(stateKey), std::format(L"{:.0f}", progress.Percent)};
        m_viewModel.TransferStatus(LocalizationService::Format(progress.Outgoing ?
            L"Session_TransferStatusSendingFmt" : L"Session_TransferStatusReceivingFmt", arguments));
    }

    bool RemoteSessionWindow::HasInputFocus()
    {
        auto root = Root().XamlRoot();
        if (!root) return false;
        auto focused = FocusManager::GetFocusedElement(root);
        return focused == InputSurface();
    }

    bool RemoteSessionWindow::HandleShortcut(std::uint16_t key, std::uint16_t keyId, bool down)
    {
        if (!down) return m_shortcutKeys.erase(keyId) != 0;
        if (m_shortcutKeys.contains(keyId)) return true;
        if (m_pressedKeys.contains(keyId)) return false;
        if (!CanUseLocalKeyboardShortcuts() || !IsLocalSessionShortcut(key, ReadWindowShortcutModifiers())) return false;
        m_shortcutKeys.insert(keyId);
        RunKeyboardShortcut(key);
        return true;
    }

    void RemoteSessionWindow::ApplyMouseMode()
    {
        if (!m_session || !m_started) return;
        m_session->Invoke<decltype(&Osmium_ClientSetMouseMode)>("Osmium_ClientSetMouseMode", m_profile.mouseMode, m_profile.mouseMode != 1 ? 1 : 0);
        m_appliedCursorShape = -2;
        ApplyRemoteCursor();
    }

    void RemoteSessionWindow::MouseMode_Click(IInspectable const& sender, RoutedEventArgs const&)
    {
        ReleaseMouseCapture();
        m_profile.mouseMode = std::clamp(TagValue(sender), 0, 2);
        m_capturePaused = false;
        m_smartMouseReceived = {};
        ApplyMouseMode();
    }

    void RemoteSessionWindow::ToggleCapture_Click(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_profile.mouseMode == 0) return;
        if (m_mouseCapture.Active() || !m_capturePaused) ReleaseMouseCapture(true);
        else
        {
            m_capturePaused = false; UpdateMouseCapture();
        }
    }

    void RemoteSessionWindow::Input_PointerEntered(IInspectable const&, PointerRoutedEventArgs const& args)
    {
        ForwardPointer(args);
        UpdateMouseCapture();
        SyncKeyboardCapture();
    }

    void RemoteSessionWindow::UpdateMouseCapture()
    {
        const bool smartFresh = m_hostStatus.SmartMouse && m_hostStatus.MouseMode == 2 &&
            m_hostStatus.SmartMouse->DisplayIndex == m_hostStatus.ActiveDisplayIndex &&
            std::chrono::steady_clock::now() - m_smartMouseReceived <= std::chrono::milliseconds(3500);
        const bool wantsRelative = m_profile.mouseMode == 1 || (m_profile.mouseMode == 2 && smartFresh && m_hostStatus.SmartMouse->Mode == 2);
        const auto hwnd = winrt::Microsoft::UI::GetWindowFromWindowId(AppWindow().Id());
        if (!CanInput() || !m_firstFrame || !HasInputFocus() || m_pendingDisplayIndex >= 0 ||
            m_hostStatus.RequiresSecureDesktopInput() || m_capturePaused || m_panning || m_desktopPairRequested || m_osdHovered || m_osdDrag ||
            !Core::SessionMouseCapture::IsForeground(hwnd) || !wantsRelative)
        {
            const bool restore = m_mouseCapture.Active() && m_profile.mouseMode == 2 && smartFresh && !wantsRelative;
            ReleaseMouseCapture();
            if (restore) RestoreSmartCursor();
            return;
        }
        if (m_mouseCapture.Active()) return;
        if (Core::SessionMouseCapture::AnyButtonDown()) return;
        auto root = InputSurface().XamlRoot();
        if (!root) return;
        const auto scale = root.RasterizationScale();
        if (scale <= 0 || InputSurface().ActualWidth() < 16 || InputSurface().ActualHeight() < 16) return;
        const auto topLeft = InputSurface().TransformToVisual(nullptr).TransformPoint({ 0, 0 });
        const auto point = Core::SessionMouseCapture::CursorInClient(hwnd);
        if (!point) return;
        const double x = point->first / scale - topLeft.X, y = point->second / scale - topLeft.Y;
        const auto viewport = VideoViewport();
        if (x < 0 || y < 0 || x >= InputSurface().ActualWidth() || y >= InputSurface().ActualHeight() ||
            x < viewport.X || y < viewport.Y || x >= viewport.X + viewport.Width || y >= viewport.Y + viewport.Height) return;
        const auto centerX = static_cast<int>(std::lround((topLeft.X + InputSurface().ActualWidth() * 0.5) * scale));
        const auto centerY = static_cast<int>(std::lround((topLeft.Y + InputSurface().ActualHeight() * 0.5) * scale));
        if (m_mouseCapture.Capture(hwnd, centerX, centerY, m_session, m_quarterTurns, m_profile.swapMouseButtons, m_profile.reverseScrollDirection))
        {
            m_captureVisualActive = true;
            m_appliedCursorShape = -2;
            ApplyRemoteCursor();
        }
    }

    void RemoteSessionWindow::ReleaseMouseCapture(bool pause)
    {
        if (pause) m_capturePaused = true;
        m_mouseCapture.Release();
        if (m_captureVisualActive)
        {
            m_captureVisualActive = false;
            m_appliedCursorShape = -2;
        }
        ApplyRemoteCursor();
    }

    void RemoteSessionWindow::RestoreSmartCursor()
    {
        if (!m_hostStatus.SmartMouse || !m_hostStatus.SmartMouse->X || !m_hostStatus.SmartMouse->Y) return;
        auto root = InputSurface().XamlRoot();
        if (!root) return;
        auto x = *m_hostStatus.SmartMouse->X, y = *m_hostStatus.SmartMouse->Y;
        switch (m_quarterTurns)
        {
            case 1:
            {
                auto old = x; x = 1 - y; y = old; break;
            }
            case 2: x = 1 - x; y = 1 - y; break;
            case 3:
            {
                auto old = x; x = y; y = 1 - old; break;
            }
        }
        const auto viewport = VideoViewport();
        const double localX = viewport.X + x * viewport.Width, localY = viewport.Y + y * viewport.Height;
        if (localX < 0 || localY < 0 || localX >= InputSurface().ActualWidth() || localY >= InputSurface().ActualHeight()) return;
        const auto origin = InputSurface().TransformToVisual(nullptr).TransformPoint({ 0, 0 });
        const auto scale = root.RasterizationScale();
        Core::SessionMouseCapture::MoveCursorInClient(winrt::Microsoft::UI::GetWindowFromWindowId(AppWindow().Id()),
                                                      static_cast<int>(std::lround((origin.X + localX) * scale)), static_cast<int>(std::lround((origin.Y + localY) * scale)));
    }

    void RemoteSessionWindow::UpdateMouseStatus()
    {
        const std::size_t index = m_mouseCapture.Active() ? 0 : m_capturePaused ? 1 :
            m_profile.mouseMode == 0 ? 2 : m_profile.mouseMode == 1 ? 3 : 4;
        m_viewModel.MouseStatus(m_mouseStatusStrings[index]);
    }

    void RemoteSessionWindow::ApplyRemoteCursor()
    {
        if (m_closed) return;
        using namespace Microsoft::UI::Input;
        const bool captured = m_mouseCapture.Active();
        const bool hide = captured || (!m_capturePaused && m_focused && !m_menuOpen && m_firstFrame && !m_linkInterrupted && m_profile.mouseMode == 2 && m_hostStatus.SmartMouse &&
                                       m_hostStatus.SmartMouse->DisplayIndex == m_hostStatus.ActiveDisplayIndex &&
                                       m_hostStatus.SmartMouse->Visibility == 2 && std::chrono::steady_clock::now() - m_smartMouseReceived < std::chrono::milliseconds(3500));
        const int shape = hide ? -3 : m_cursorShape;
        UpdateMouseStatus();
        if (m_appliedCursorShape == shape) return;
        m_appliedCursorShape = shape;
        try
        {
            if (hide)
            {
                if (!m_blankCursor) m_blankCursor = InputDesktopResourceCursor::CreateFromModule(L"OsmiumEngine.dll", 101);
                InputSurface().CustomCursor(m_blankCursor);
                return;
            }
            if (m_profile.mouseMode == 0 && m_remoteCursorImageHandle &&
                shape == m_remoteCursorImageShape && m_remoteCursorImage)
            {
                InputSurface().CustomCursor(m_remoteCursorImage);
                return;
            }
            if (shape <= 0 || shape == 32512)
            {
                InputSurface().CustomCursor(nullptr);
                return;
            }
            auto it = m_cursorCache.find(shape);
            if (it == m_cursorCache.end())
            {
                auto systemShape = InputSystemCursorShape::Arrow;
                switch (shape)
                {
                    case 32513: systemShape = InputSystemCursorShape::IBeam; break;
                    case 32514: systemShape = InputSystemCursorShape::Wait; break;
                    case 32515: systemShape = InputSystemCursorShape::Cross; break;
                    case 32516: systemShape = InputSystemCursorShape::UpArrow; break;
                    case 32642: systemShape = InputSystemCursorShape::SizeNorthwestSoutheast; break;
                    case 32643: systemShape = InputSystemCursorShape::SizeNortheastSouthwest; break;
                    case 32644: systemShape = InputSystemCursorShape::SizeWestEast; break;
                    case 32645: systemShape = InputSystemCursorShape::SizeNorthSouth; break;
                    case 32646: systemShape = InputSystemCursorShape::SizeAll; break;
                    case 32648: systemShape = InputSystemCursorShape::UniversalNo; break;
                    case 32649: systemShape = InputSystemCursorShape::Hand; break;
                    case 32650: systemShape = InputSystemCursorShape::AppStarting; break;
                    case 32651: systemShape = InputSystemCursorShape::Help; break;
                }
                it = m_cursorCache.emplace(shape, InputSystemCursor::Create(systemShape)).first;
            }
            InputSurface().CustomCursor(it->second);
        }
        catch (...)
        {
            InputSurface().CustomCursor(nullptr);
        }
    }

}
