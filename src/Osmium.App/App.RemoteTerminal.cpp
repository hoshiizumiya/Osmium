module;

#include "XamlWorkaround.h"
#include "UI/Xaml/View/Windows/RemoteSessionWindow.xaml.h"
#include "UI/Xaml/View/Windows/ShellAssistanceWindow.xaml.h"

module Osmium.App;

import std;
import winrt_base;
import winrt.Windows.Foundation;
import winrt.Microsoft.UI.Dispatching;
import winrt.Microsoft.UI.Xaml;
import winrt.Microsoft.UI.Xaml.Controls;
import winrt.Osmium.UI.Xaml.View.Windows;
import Osmium.Core.DeviceIdentity;
import Osmium.Core.EmbeddedClientSession;
import Osmium.Core.LocalizationService;
import Osmium.Core.PortMappingBridge;
import Osmium.Core.PortMappingMessages;
import Osmium.Core.PortMappingTypes;
import Osmium.Core.RemoteSessionCoordinator;

namespace winrt::Osmium::implementation
{
    void App::PrepareRemoteSessionWindow(
        winrt::Osmium::UI::Xaml::View::Windows::RemoteSessionWindow const& window)
    {
        if (!window) return;
        ApplyThemeToWindow(window);
        auto impl = winrt::get_self<winrt::Osmium::UI::Xaml::View::Windows::implementation::RemoteSessionWindow>(window);
        impl->SetBossKeyController(m_bossKey.get());
        impl->ConfigureCloseConfirmation([weak = get_weak()]
        {
            const auto app = weak.get();
            return app && app->m_settingsModel.ConfirmRemoteWindowClose;
        }, [weak = get_weak()]
        {
            const auto app = weak.get();
            if (app && app->m_window)
                if (const auto content = app->m_window.Content().try_as<winrt::Microsoft::UI::Xaml::FrameworkElement>())
                    return content.ActualTheme();
            return winrt::Microsoft::UI::Xaml::ElementTheme::Default;
        });
        window.RemoteTerminalRequested([weak = get_weak()](auto const&, auto const& args)
                                       {
                                           if (auto app = weak.get())
                                               app->OpenRemoteTerminal(std::wstring(winrt::unbox_value<winrt::hstring>(args)));
                                       });
    }

    void App::OpenRemoteTerminal(std::wstring sessionId)
    {
        if (m_exiting || sessionId.empty() || !m_remoteSessions) return;
        if (const auto found = m_remoteTerminalWindows.find(sessionId); found != m_remoteTerminalWindows.end())
        {
            found->second.Activate();
            return;
        }

        const auto session = ::Osmium::Core::EmbeddedClientSession::Find(sessionId);
        if (!session || session->StopRequested() || session->IsLan())
        {
            ShowErrorDialog(::Osmium::Core::PortMappingErrorMessage(::Osmium::Core::PortMappingError::SessionEnded));
            return;
        }
        // Validate the session before reading its device ID. The coordinator forbids duplicate
        // client sessions for one normalized device, so this existing target lookup is unambiguous.
        // 先确认会话仍有效，再用稳定的设备身份定位该会话的端口映射桥接。
        const auto bridge = m_remoteSessions->ClientPortMappingBridge(session->DeviceId());
        if (!bridge)
        {
            ShowErrorDialog(::Osmium::Core::PortMappingErrorMessage(::Osmium::Core::PortMappingError::SessionEnded));
            return;
        }

        winrt::Osmium::UI::Xaml::View::Windows::ShellAssistanceWindow window{ nullptr };
        try
        {
            const auto deviceName = ::Osmium::Core::DeviceIdentity::FormatDeviceId(session->DeviceId());
            window = winrt::make<winrt::Osmium::UI::Xaml::View::Windows::implementation::ShellAssistanceWindow>(
                bridge, deviceName);
            window.Closed([weak = get_weak(), sessionId](auto const& sender, auto const&)
                          {
                              if (auto app = weak.get())
                              {
                                  const auto found = app->m_remoteTerminalWindows.find(sessionId);
                                  if (found != app->m_remoteTerminalWindows.end() && found->second == sender)
                                      app->m_remoteTerminalWindows.erase(found);
                              }
                          });
            m_remoteTerminalWindows.emplace(sessionId, window);
            ApplyThemeToWindow(window);
            window.Activate();
        }
        catch (...)
        {
            if (const auto found = m_remoteTerminalWindows.find(sessionId); found != m_remoteTerminalWindows.end())
            {
                auto retained = found->second;
                m_remoteTerminalWindows.erase(found);
                try
                {
                    retained.Close();
                }
                catch (...)
                {
                }
            }
            try
            {
                window.Close();
            }
            catch (...)
            {
            }
            ShowErrorDialog(::Osmium::Core::PortMappingErrorMessage(::Osmium::Core::PortMappingError::ShellUnavailable));
        }
    }

    void App::CloseRemoteTerminal(std::wstring_view sessionId)
    {
        const auto found = m_remoteTerminalWindows.find(sessionId);
        if (found == m_remoteTerminalWindows.end()) return;
        auto window = found->second;
        m_remoteTerminalWindows.erase(found);
        try
        {
            window.Close();
        }
        catch (...)
        {
        }
    }

    winrt::fire_and_forget App::ShowShellApproval(std::wstring peerName, bool direct,
                                                  std::stop_token cancellation,
                                                  std::shared_ptr<std::promise<bool>> result)
    {
        auto self = get_strong();
        bool accepted{};
        try
        {
            if (!cancellation.stop_requested() && !self->m_exiting)
            {
                self->m_window.AppWindow().Show();
                self->m_window.Activate();
                const auto root = self->m_window.XamlRoot();
                if (root)
                {
                    winrt::Microsoft::UI::Xaml::Controls::ContentDialog dialog;
                    dialog.XamlRoot(root);
                    dialog.Title(winrt::box_value(hstring(::Osmium::Core::LocalizationService::GetString(L"Shell_ApprovalTitle"))));
                    const std::array<std::wstring, 1> values{ std::move(peerName) };
                    dialog.Content(winrt::box_value(hstring(::Osmium::Core::LocalizationService::Format(
                        direct ? L"Shell_DirectApprovalMessageFmt" : L"Shell_ApprovalMessageFmt", values))));
                    dialog.ContentTemplate(winrt::Microsoft::UI::Xaml::Application::Current().Resources().Lookup(
                        winrt::box_value(hstring(L"OsmiumDialogMessageTemplate")))
                        .as<winrt::Microsoft::UI::Xaml::DataTemplate>());
                    dialog.PrimaryButtonText(hstring(::Osmium::Core::LocalizationService::GetString(L"Dialog_Allow")));
                    dialog.CloseButtonText(hstring(::Osmium::Core::LocalizationService::GetString(L"Dialog_Cancel")));
                    dialog.DefaultButton(winrt::Microsoft::UI::Xaml::Controls::ContentDialogButton::Close);
                    auto dispatcher = self->m_window.DispatcherQueue();
                    auto timeout = dispatcher.CreateTimer();
                    timeout.Interval(std::chrono::seconds(55));
                    timeout.IsRepeating(false);
                    timeout.Tick([dialog](auto const&, auto const&)
                                 {
                                     try
                                     {
                                         dialog.Hide();
                                     }
                                     catch (...)
                                     {
                                     }
                                 });
                    timeout.Start();
                    std::stop_callback cancel(cancellation, [dispatcher, dialog]
                                              {
                                                  dispatcher.TryEnqueue([dialog]
                                                                        {
                                                                            try
                                                                            {
                                                                                dialog.Hide();
                                                                            }
                                                                            catch (...)
                                                                            {
                                                                            }
                                                                        });
                                              });
                    try
                    {
                        accepted = co_await dialog.ShowAsync() == winrt::Microsoft::UI::Xaml::Controls::ContentDialogResult::Primary && !cancellation.stop_requested();
                    }
                    catch (...)
                    {
                        timeout.Stop();
                        throw;
                    }
                    timeout.Stop();
                }
            }
        }
        catch (...)
        {
        }
        try
        {
            result->set_value(accepted);
        }
        catch (...)
        {
        }
    }
}
