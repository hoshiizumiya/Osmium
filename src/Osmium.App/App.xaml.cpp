module;

#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>

#include "XamlWorkaround.h"
#include "UI/Xaml/View/Windows/MainWindow.xaml.h"
#include "UI/Shell/NotifyIconXamlHostWindow.xaml.h"

module Osmium.App;

import std;
import winrtplus.Microsoft.UI.Interop;
import winrt.Windows.Data.Json;
import winrt.Microsoft.Windows.AppLifecycle;
import winrt.Microsoft.Windows.Storage.Pickers;
import winrt.WinUI3Package;
import winrt.Microsoft.UI.Xaml;
import winrt.Microsoft.UI.Xaml.Controls;
import winrt.Osmium.ViewModels;
import Osmium.Core.Engine;
import Osmium.Core.AppVersionInfo;
import Osmium.Core.AccountService;
import Osmium.Core.AccountModels;
import Osmium.UI.Xaml.View.Windows.AccountChallengePresenter;
import Osmium.Core.SettingsService;
import Osmium.Core.SignalingClient;
import Osmium.Core.RemoteSessionCoordinator;
import Osmium.Core.LanRemoteService;
import Osmium.Core.EmbeddedClientSession;
import Osmium.Core.DeviceIdentity;
import Osmium.Core.QuickLaunchLocalCatalog;
import Osmium.Core.QuickLaunchHostService;
import Osmium.Core.ClipboardService;
import Osmium.Core.PortMappingMessages;
import Osmium.Core.PortMappingTypes;
import Osmium.Core.PortMappingProtocol;
import Osmium.Core.AuxTransferDelivery;
import Osmium.Core.FileWorkspaceStorage;
import Osmium.Core.FileWorkspaceQueue;
import Osmium.Core.FileWorkspacePaths;
import Osmium.Core.DeviceWallpaperStore;
import Osmium.Core.LoggingService;
import Osmium.Core.ServiceAutoStart;
import Osmium.Core.ShellCredentialStore;
import Osmium.Core.WakeOnLan;
import Osmium.Core.OsmiumSettings;
import Osmium.Core.ServerAnnouncement;
import Osmium.Core.WindowsCompatibility;
import Osmium.Core.DpapiStorage;
import Osmium.Core.WindowsWallpaper;
import Osmium.Core.RelaySendWindow;
import Osmium.Core.LocalProxyPolicy;
import Osmium.Core.RemotePowerService;
import Osmium.Core.StartupService;
import Osmium.Core.ServiceBootHostSupervisor;
import Osmium.Core.ServiceHostRuntime;
import Osmium.Core.SystemServiceControl;
import Osmium.Core.TaskbarFlashController;
import Osmium.Core.WindowsPowerManagement;
import Osmium.Core.LocalizationService;
import Osmium.Helpers.ThemeHelper;
import Osmium.Helpers.WindowHelper;
import Osmium.UI.Xaml.Services.WindowThemeService;
import Osmium.Core.WindowManagerService;
import Osmium.Core.QrCodeBitmap;
import Osmium.Update.UpdateDownloadClient;
import Osmium.Update.ReleaseIndex;
import Osmium.Update.Models;
import winrt.Osmium.UI.Shell;
import Osmium.AppRuntime;

namespace winrt::Osmium::implementation
{
    struct WorkerApartment final
    {
        WorkerApartment()
        {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
        }
        ~WorkerApartment()
        {
            winrt::uninit_apartment();
        }
        WorkerApartment(WorkerApartment const&) = delete;
        WorkerApartment& operator=(WorkerApartment const&) = delete;
    };

    App::App(bool launchAtStartup) : m_launchAtStartup(launchAtStartup)
    {
    }

    App::~App()
    {
        auto remoteTerminalWindows = std::move(m_remoteTerminalWindows);
        m_remoteTerminalWindows.clear();
        for (auto& entry : remoteTerminalWindows)
        {
            try
            {
                entry.second.Close();
            }
            catch (...)
            {
            }
        }
        if (m_lanRemote) m_lanRemote->Shutdown();
        CloseAnnouncementWindow();
        RemoveTrayIcon();
        if (m_quickLaunchHost) m_quickLaunchHost->Stop(); CloseRemoteSessionWindow();
        m_bossKey.reset();
    }

    void App::LogNative(char const* message)
    {
        if (m_active && m_active->m_logging) m_active->m_logging->RawNative(message ? message : "");
    }

    void App::BindViewModels()
    {
        BindHostSessionUi();


        m_overviewViewModel = m_window.OverviewViewModel();
        m_overviewViewModel.ActionRequested([weak = get_weak()](auto const&, auto const& args)
                                            {
                                                if (auto self = weak.get())
                                                {
                                                    const auto action = winrt::unbox_value<winrt::hstring>(args);
                                                    if (action == L"Save") self->SaveDeviceName();
                                                    else if (action == L"CopyId") self->CopyDeviceId();
                                                    else if (action == L"Refresh") self->Refresh();
                                                    else self->HandleLocalDeviceAction(action);
                                                }
                                            });
        m_accountViewModel = m_window.AccountViewModel();
        m_accountViewModel.ActionRequested([weak = get_weak()](auto const&, auto const& args)
                                           {
                                               if (auto self = weak.get()) self->HandleAccountAction(winrt::unbox_value<winrt::hstring>(args));
                                           });
        m_accountViewModel.ManagedDevicePageRequested([weak = get_weak()](auto const&, std::int32_t offset)
                                                       {
                                                           if (auto self = weak.get()) self->RefreshManagedDevicePage(offset);
                                                       });
        m_accountViewModel.ManagedDeviceActionRequested([weak = get_weak()](auto const& device, winrt::hstring const& action)
                                                         {
                                                             if (auto self = weak.get()) self->HandleManagedDeviceAction(device, action);
                                                         });
        m_settingsViewModel = m_window.SettingsViewModel();
        m_settingsViewModel.ActionRequested([weak = get_weak()](auto const&, auto const& args)
                                            {
                                                if (auto self = weak.get()) self->HandleSettingsAction(winrt::unbox_value<winrt::hstring>(args));
                                            });
        m_settingsViewModel.PropertyChanged([weak = get_weak()](auto const&, winrt::Microsoft::UI::Xaml::Data::PropertyChangedEventArgs const& args)
                                            {
                                                const auto name = args.PropertyName();
                                                if (name == L"ShowSameAccountDevicesInSidebar" || name == L"ShowLocalDeviceInSidebar")
                                                {
                                                    if (auto self = weak.get()) self->SaveSidebarPreference(name);
                                                }
                                                else if (name == L"HostDisplayBehaviorIndex")
                                                {
                                                    if (auto self = weak.get()) self->SaveHostDisplayBehavior();
                                                }
                                                else if (name == L"LanguageIndex")
                                                {
                                                    if (auto self = weak.get()) self->SaveLanguagePreference();
                                                }
                                                else if (name == L"ThemeIndex")
                                                {
                                                    if (auto self = weak.get()) self->SaveThemePreference();
                                                }
                                                else if (name == L"AdvancedSettingsUnlocked")
                                                {
                                                    if (auto self = weak.get()) self->HandleAdvancedSettingsUnlockedChanged();
                                                }
                                                else if (std::wstring_view(name).starts_with(L"Adv") &&
                                                         !std::wstring_view(name).starts_with(L"Advanced"))
                                                {
                                                    if (auto self = weak.get()) self->SaveAdvancedSettings();
                                                }
                                            });
        m_fileTransferViewModel = m_window.FileTransferViewModel();
        m_fileTransferViewModel.ActionRequested([weak = get_weak()](auto const&, auto const& args)
                                                {
                                                    if (auto self = weak.get()) self->HandleFileTransferAction(winrt::unbox_value<winrt::hstring>(args));
                                                });
        m_fileTransferViewModel.PropertyChanged([weak = get_weak()](auto const&, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs const& args)
                                                {
                                                    if (args.PropertyName() == L"ParallelismIndex")
                                                        if (auto self = weak.get()) self->SaveFileTransferParallelism();
                                                });
        m_touchLayoutsViewModel = m_window.TouchLayoutsViewModel();
        m_touchLayoutsViewModel.PropertyChanged([weak = get_weak()](auto const&, winrt::Microsoft::UI::Xaml::Data::PropertyChangedEventArgs const& args)
                                                {
                                                    if (args.PropertyName() == L"TouchLayoutModeIndex")
                                                        if (auto self = weak.get()) self->LoadTouchLayouts(true);
                                                });
        m_touchLayoutsViewModel.ActionRequested([weak = get_weak()](auto const&, auto const& args)
                                                {
                                                    if (auto self = weak.get()) self->HandleTouchLayoutsAction(winrt::unbox_value<winrt::hstring>(args));
                                                });
        m_portMappingViewModel = m_window.PortMappingViewModel();
        m_remoteConnectViewModel = m_window.RemoteConnectViewModel();
        m_remoteConnectViewModel.LocalDevice(m_overviewViewModel);
        m_window.PeerDeviceSelected([weak = get_weak()](auto const&, auto const&)
                                    {
                                        if (auto self = weak.get()) self->RefreshPeerDetails();
                                    });
        m_window.PeerDetails().ActionRequested([weak = get_weak()](auto const&, auto const& args)
                                               {
                                                   if (auto self = weak.get()) self->HandlePeerAction(winrt::unbox_value<hstring>(args));
                                               });
        m_quickLaunchViewModel = m_window.QuickLaunchViewModel();
        m_quickLaunchViewModel.PropertyChanged([weak = get_weak()](auto const&, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs const& args)
                                               {
                                                   if (args.PropertyName() == L"AllowLocalQuickLaunch")
                                                       if (auto self = weak.get()) self->SaveQuickLaunchHostPolicy();
                                               });
        m_quickLaunchViewModel.ActionRequested([weak = get_weak()](auto const&, auto const& args)
                                               {
                                                   if (auto self = weak.get()) self->HandleQuickLaunchAction(winrt::unbox_value<winrt::hstring>(args));
                                               });


    }

    void App::OnLaunched(winrt::Microsoft::UI::Xaml::LaunchActivatedEventArgs const&)
    {
        ::Osmium::Core::SyncExecutablePathIfEnabled();
        m_active = this;
        m_settingsModel = ::Osmium::Core::SettingsService(::Osmium::Core::ExecutableDirectory()).ReadSettings();
        m_languagePreferenceAtStartup = m_settingsModel.Language;
        ::Osmium::Helpers::ThemeHelper::Initialize(
            ::Osmium::UI::Xaml::Services::WindowThemeService::ResolveTheme(m_settingsModel.UiTheme));
        m_window = winrt::Osmium::UI::Xaml::View::Windows::MainWindow{};
        ::Osmium::Helpers::WinUIWindowHelper::WindowHelper::SetMainWindow(
            m_window.as<winrt::WinUI3Package::WindowEx>());
        m_window.ApplyTheme(::Osmium::UI::Xaml::Services::WindowThemeService::ResolveTheme(m_settingsModel.UiTheme));
        try
        {
            const auto dispatcher = m_window.DispatcherQueue();
            m_activationRevoker = winrt::Microsoft::Windows::AppLifecycle::AppInstance::GetCurrent().Activated(
                winrt::auto_revoke, [weak = get_weak(), dispatcher](auto const&, auto const&)
                {
                    dispatcher.TryEnqueue([weak]
                                          {
                                              if (auto app = weak.get()) app->ShowMainWindow();
                                          });
                });
        }
        catch (winrt::hresult_error const&)
        {
            OutputDebugStringW(L"Osmium could not subscribe to redirected activation.\r\n");
        }
        m_window.Title(std::wstring(::Osmium::AppRuntime::ProductName) + L" · v" + ::Osmium::Core::AppVersionInfo::Current());
        BindViewModels();
        m_window.SettingsOpened([weak = get_weak()](auto const&, auto const&)
                                {
                                    if (auto self = weak.get()) self->OnSettingsOpened();
                                });
        m_window.GamepadSettingsChanged([weak = get_weak()](auto const&, auto const&)
                                        {
                                            if (auto self = weak.get())
                                            {
                                                const auto settings = ::Osmium::Core::SettingsService(::Osmium::Core::ExecutableDirectory()).ReadSettings();
                                                self->m_settingsModel.MultiController = settings.MultiController;
                                                self->m_settingsModel.SwapFaceButtons = settings.SwapFaceButtons;
                                                self->m_settingsModel.GamepadMouse = settings.GamepadMouse;
                                                self->m_settingsModel.BackgroundGamepad = settings.BackgroundGamepad;
                                                if (self->m_remoteSessions) self->m_remoteSessions->UpdateSettings(self->m_settingsModel);
                                            }
                                        });
        m_captchaPresenter = std::make_unique<::Osmium::UI::Xaml::View::Windows::AccountChallengePresenter>(
            m_window.as<winrt::WinUI3Package::WindowEx>());
        m_lastClipboardSequence = ::Osmium::Core::ClipboardService::SequenceNumber();
        m_clipboardSyncTimer = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread().CreateTimer();
        m_clipboardSyncTimer.Interval(std::chrono::milliseconds(500));
        m_clipboardSyncTimer.IsRepeating(true);
        m_clipboardSyncTimer.Tick([weak = get_weak()](auto&&, auto&&)
                                  {
                                      if (auto self = weak.get()) self->SynchronizeClipboard();
                                  });
        m_clipboardSyncTimer.Start();
        m_uiStateTimer = m_window.DispatcherQueue().CreateTimer();
        m_uiStateTimer.Interval(std::chrono::milliseconds(500));
        m_uiStateTimer.IsRepeating(true);
        m_uiStateTimer.Tick([weak = get_weak()](auto const&, auto const&)
                            {
                                if (auto self = weak.get())
                                {
                                    self->RefreshConnectCooldown();
                                    self->RefreshFileWorkspaceQueue();
                                    self->RefreshPortMappings();
                                    const bool hostStreaming = (self->m_remoteSessions && self->m_remoteSessions->IsHostStreaming()) ||
                                        ::Osmium::Core::IsServiceHostStreaming();
                                    self->m_overviewViewModel.UpdateHostState(self->m_signaling && self->m_signaling->IsConnected(),
                                                                              hostStreaming);
                                    self->m_settingsViewModel.HostDisplayBehaviorEnabled(
                                        ::Osmium::Core::SupportsVirtualDisplay() && !hostStreaming);
                                    self->RefreshHomeActions();
                                    self->RefreshHomeHostPresentation();
                                    self->RefreshExtendedDisplays();
                                    self->RefreshQuickLaunchPageState();
                                    self->RefreshPeerActions();
                                    self->PollLanPairingPrompt();
                                    self->ShowNextAnnouncement();
                                    if (self->m_pendingQuickLaunch && std::chrono::steady_clock::now() >= self->m_pendingQuickLaunch->Deadline)
                                        self->CancelQuickLaunch(L"Quick-launch request timed out.");
                                }
                            });
        m_uiStateTimer.Start();
        m_portMappingViewModel.ActionRequested([weak = get_weak()](auto const&, hstring const& action)
                                               {
                                                   if (auto self = weak.get()) self->HandlePortMappingAction(action);
                                               });
        m_portMappingViewModel.PropertyChanged([weak = get_weak()](auto const&, auto const& args)
                                               {
                                                   if (args.PropertyName() != L"TargetDeviceId") return;
                                                   if (auto self = weak.get(); self && !self->m_portMappingRefreshing)
                                                   {
                                                       self->m_portMappingViewModel.Status(L"");
                                                       self->RefreshPortMappings();
                                                   }
                                               });

        m_remoteConnectViewModel.PropertyChanged([weak = get_weak()](auto const&, winrt::Microsoft::UI::Xaml::Data::PropertyChangedEventArgs const& args)
                                                 {
                                                     if (args.PropertyName() != L"SelectedDeviceId") return;
                                                     if (auto self = weak.get())
                                                     {
                                                         self->m_selectedAccountDevice = self->m_remoteConnectViewModel.SelectedDeviceId();
                                                     }
                                                 });
        m_remoteConnectViewModel.ActionRequested([weak = get_weak()](auto const&, auto const& argument)
                                                 {
                                                     auto self = weak.get();
                                                     if (!self) return;
                                                     const auto action = winrt::unbox_value<winrt::hstring>(argument);
                                                     if (action == L"Connect")
                                                     {
                                                         const auto selected = self->m_remoteConnectViewModel.SelectedAccountDevice();
                                                         // Keep the connection mode tied to the selected account-device entry, as the C# caller did.
                                                         // 登录状态只说明本机有账户，不代表手动输入的目标也应走同账户认证。
                                                         const bool sameAccountConnect = selected &&
                                                             self->m_remoteConnectViewModel.AccessCode().empty() &&
                                                             ::Osmium::Core::DeviceIdentity::NormalizeDeviceId(selected.DeviceId()) ==
                                                             ::Osmium::Core::DeviceIdentity::NormalizeDeviceId(self->m_remoteConnectViewModel.TargetDeviceId());
                                                         self->ConnectSelectedDevice(sameAccountConnect);
                                                     }
                                                     else if (action == L"SignIn") self->m_window.NavigateTo(L"Account");
                                                     else if (action == L"Cancel") self->CancelClientConnect();
                                                     else if (action == L"Refresh") self->RefreshAccountDevices();
                                                     else if (action == L"DeviceDetails")
                                                     {
                                                         if (const auto selected = self->m_remoteConnectViewModel.SelectedAccountDevice())
                                                         {
                                                             const auto id = selected.DeviceId();
                                                             if (id == self->m_deviceId) self->m_window.NavigateTo(L"Overview");
                                                             else if (!id.empty()) self->m_window.NavigateTo(hstring(L"PeerDevice:") + id);
                                                         }
                                                     }
                                                     else if (action == L"Shell") self->OpenShellAssistance();
                                                     else if (action == L"Rename") self->RenameAccountDevice();
                                                     else if (action == L"Remove") self->RemoveAccountDevice();
                                                     else if (action == L"Wake") self->SendRemotePower(L"wake");
                                                     else if (action == L"Shutdown") self->SendRemotePower(L"shutdown");
                                                     else if (action == L"Restart") self->SendRemotePower(L"restart");
                                                     else if (action == L"RenameRecent" || action == L"ClearRecent") self->ModifyRecentSessions(action);
                                                 });
        m_remoteConnectViewModel.RecentRemovalRequested([weak = get_weak()](auto const&, hstring const& deviceId)
                                                        {
                                                            if (auto self = weak.get()) self->ModifyRecentSessions(L"RemoveRecent", deviceId);
                                                        });
        m_window.AppWindow().Closing([weak = get_weak()](auto&&,
                                                         winrt::Microsoft::UI::Windowing::AppWindowClosingEventArgs const& args)
                                     {
                                         if (auto app = weak.get())
                                         {
                                             if (app->m_exiting) return;
                                             if (app->m_settingsModel.CloseToTray && app->m_trayIcon)
                                             {
                                                 args.Cancel(true);
                                                 app->m_window.AppWindow().Hide();
                                                 return;
                                             }
                                             args.Cancel(true);
                                             app->RequestExit();
                                         }
                                     });
        m_window.AppWindow().Changed([weak = get_weak()](auto const& sender, auto const&)
                                     {
                                         if (auto app = weak.get(); app && app->m_settingsModel.HideToTrayOnMinimize && app->m_trayIcon)
                                         {
                                             if (sender.IsVisible())
                                             {
                                                 if (auto presenter = sender.Presenter().template try_as<winrt::Microsoft::UI::Windowing::OverlappedPresenter>();
                                                     presenter && presenter.State() == winrt::Microsoft::UI::Windowing::OverlappedPresenterState::Minimized)
                                                     sender.Hide();
                                             }
                                         }
                                     });
        using winrt::Osmium::UI::Shell::NotifyIconXamlHostWindow;
        using TrayHost = winrt::Osmium::UI::Shell::implementation::NotifyIconXamlHostWindow;
        winrt::Osmium::UI::Shell::implementation::TrayActions trayActions;
        trayActions.OpenWindow = [weak = get_weak()]
            {
                if (auto app = weak.get()) app->ShowMainWindow();
            };
        trayActions.SetAutoStart = [weak = get_weak()](bool enabled)
            {
                if (auto app = weak.get())
                {
                    if (::Osmium::Core::SetAutoStartEnabled(enabled))
                        app->m_settingsViewModel.AutoStart(enabled);
                }
            };
        trayActions.GetAutoStart = []
            {
                return ::Osmium::Core::IsAutoStartEnabled();
            };
        trayActions.Disconnect = [weak = get_weak()]
            {
                if (auto app = weak.get())
                {
                    if (app->m_remoteSessions) app->m_remoteSessions->StopHostSessions();
                    if (app->m_remoteSessions) app->m_remoteSessions->StopClientSessions();
                }
            };
        trayActions.Exit = [weak = get_weak()]
            {
                if (auto app = weak.get())
                {
                    const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
                    if (dispatcher) dispatcher.TryEnqueue([weak]
                                                          {
                                                              if (auto target = weak.get()) target->RequestExit();
                                                          });
                }
            };
        try
        {
            m_trayIcon = NotifyIconXamlHostWindow{};
            const auto iconPath = ::Osmium::Core::ExecutableDirectory() / L"osmium.ico";
            winrt::get_self<TrayHost>(m_trayIcon)->Configure(winrt::hstring(iconPath.native()), std::move(trayActions));
            m_trayIcon.Show();
        }
        catch (winrt::hresult_error const& error)
        {
            RemoveTrayIcon();
            const auto message = L"Osmium could not show the tray icon: " + std::wstring(error.message()) + L"\r\n";
            OutputDebugStringW(message.c_str());
        }
        Refresh();
        InitializeBossKey();
        const bool showMainWindow = !m_launchAtStartup || !m_trayIcon ||
            (!m_settingsModel.CloseToTray && !m_settingsModel.HideToTrayOnMinimize);
        if (showMainWindow)
        {
            if (m_settingsModel.ShowLaunchAnimation && (!m_account || !m_account->IsLoggedIn()))
                m_window.StartLaunchAnimation();
            ShowMainWindow();
        }
        // TODO: https://github.com/hoshiizumiya/OpenNet/blob/master/OpenNet/MainWindow.xaml.cpp#L51
        // ::Osmium::Core::ResizeWindowWithDpi(m_window.AppWindow(), m_window, 1360, 900);
        // ::Osmium::Core::CenterWindowOnScreen(m_window.AppWindow(), 1360, 900);
        const auto windowHandle = winrt::Microsoft::UI::GetWindowFromWindowId(m_window.AppWindow().Id());
        m_window.InitializeChrome();
        m_taskbarFlash = std::make_unique<::Osmium::Core::TaskbarFlashController>(reinterpret_cast<std::uintptr_t>(windowHandle));
        m_window.Activated([weak = get_weak(), windowHandle](auto const&, winrt::Microsoft::UI::Xaml::WindowActivatedEventArgs const& args)
                           {
                               if (auto app = weak.get(); app && app->m_taskbarFlash)
                                   app->m_taskbarFlash->NotifyWindowActivated(reinterpret_cast<std::uintptr_t>(windowHandle),
                                                                              args.WindowActivationState() == winrt::Microsoft::UI::Xaml::WindowActivationState::PointerActivated);
                           });
        m_window.UserInteraction([weak = get_weak(), windowHandle](auto&&, auto&&)
                                 {
                                     if (auto app = weak.get(); app && app->m_taskbarFlash)
                                         app->m_taskbarFlash->Clear(reinterpret_cast<std::uintptr_t>(windowHandle));
                                 });
    }

    ::Osmium::Core::AccountApiResult App::ResolveCaptcha(::Osmium::Core::AccountApiResult result, bool applyLoginSession)
    {
        if (!result.RequiresCaptcha()) return result;
        if (m_captchaPresenter && m_account) return m_captchaPresenter->Resolve(*m_account, std::move(result), applyLoginSession);
        result.ok = false;
        result.code = ::Osmium::Core::OsmiumErrorCode::ClientCancelled;
        return result;
    }

    std::wstring App::AccountError(int code, std::wstring_view prefix)
    {
        if (code == ::Osmium::Core::OsmiumErrorCode::ClientCancelled)
            return ::Osmium::Core::LocalizationService::GetString(L"Conn_CaptchaCancelled");
        return std::wstring(prefix) + std::to_wstring(code);
    }

    void App::InitializeAccount()
    {
        if (m_account) return;
        const ::Osmium::Core::SettingsService settings(::Osmium::Core::ExecutableDirectory());
        m_account = std::make_unique<::Osmium::Core::AccountService>(settings);
    }

    void App::SynchronizeClipboard()
    {
        if (m_remoteSessions) m_remoteSessions->PublishFileClipboardOffers();
        if (!m_remoteSessions || m_activeClipboardSessionId.empty())
        {
            m_clipboardSyncSessionId.clear();
            m_lastClipboardSequence = 0;
            m_lastClipboardConfigSequence = 0;
            return;
        }
        if (m_clipboardSyncSessionId != m_activeClipboardSessionId)
        {
            m_clipboardSyncSessionId = m_activeClipboardSessionId;
            m_lastClipboardSequence = 0;
            m_lastClipboardConfigSequence = 0;
        }
        const auto sessionId = m_activeClipboardSessionId;
        const auto features = m_remoteSessions->ReadAuxFeatures(sessionId);
        if (!features)
        {
            m_lastClipboardSequence = 0;
            m_lastClipboardConfigSequence = 0;
            return;
        }
        if (m_lastClipboardConfigSequence != features->Sequence)
        {
            m_lastClipboardConfigSequence = features->Sequence;
            m_lastClipboardSequence = 0;
        }
        if (!features->CanSendClipboard() && !features->CanSendFiles()) return;
        const auto sequence = ::Osmium::Core::ClipboardService::SequenceNumber();
        if (!sequence || sequence == m_lastClipboardSequence ||
            sequence == m_remoteSessions->LastRemoteClipboardSequence(sessionId)) return;
        if (::Osmium::Core::ClipboardService::HasDropFiles())
        {
            // File batches are advertised first and staged only after the receiving user pastes the offer.
            // 文件先发布 Offer；接收端按下 Ctrl+V 后才启动批次传输。
            m_lastClipboardSequence = sequence;
            return;
        }
        bool sent{};
        if (features->CanSendClipboard())
        {
            if (auto text = ::Osmium::Core::ClipboardService::ReadText())
                sent = m_remoteSessions->SendClipboardText(sessionId, *text);
            else if (m_settingsModel.SharedClipboardSyncImages && ::Osmium::Core::ClipboardService::HasDibImage())
            {
                if (auto dib = ::Osmium::Core::ClipboardService::ReadDib(64 * 1024 * 1024))
                    sent = m_remoteSessions->SendClipboardImage(sessionId, *dib);
            }
        }
        if (sent) m_lastClipboardSequence = sequence;
    }

    void App::RefreshPortMappings()
    {
        if (!m_portMappingViewModel || m_portMappingRefreshing || m_exiting) return;
        m_portMappingRefreshing = true;
        struct ResetFlag
        {
            bool& Flag; ~ResetFlag()
            {
                Flag = false;
            }
        } reset{ m_portMappingRefreshing };
        using ::Osmium::Core::DeviceIdentity;
        using ::Osmium::Core::LocalizationService;
        using winrt::Osmium::ViewModels::RemoteDeviceEntry;
        using winrt::Osmium::ViewModels::PortMappingEntry;
        auto vm = m_portMappingViewModel;
        std::wstring connected;
        if (m_remoteSessions && !m_activeClipboardSessionId.empty())
            if (const auto session = ::Osmium::Core::EmbeddedClientSession::Find(m_activeClipboardSessionId))
                connected = m_remoteSessions->PortMappingDeviceId(session->DeviceId());
        std::map<std::wstring, std::wstring> names;
        if (!connected.empty()) names.emplace(connected, DeviceIdentity::FormatDeviceId(connected));
        if (m_remoteSessions)
            for (auto const& entry : m_clientSessionWindows)
                if (const auto session = ::Osmium::Core::EmbeddedClientSession::Find(entry.first);
                    session && !session->IsLan())
        {
            const auto deviceId = DeviceIdentity::NormalizeDeviceId(session->DeviceId());
            if (!deviceId.empty()) names.try_emplace(deviceId, DeviceIdentity::FormatDeviceId(deviceId));
        }
        for (auto const& rule : m_settingsModel.PortMappingRules)
        {
            const auto id = DeviceIdentity::NormalizeDeviceId(rule.DeviceId);
            if (!id.empty()) names.try_emplace(id, DeviceIdentity::FormatDeviceId(id));
        }
        for (auto const& device : m_remoteConnectViewModel.AccountDevices())
            if (auto it = names.find(DeviceIdentity::NormalizeDeviceId(device.DeviceId())); it != names.end() && !device.Name().empty())
                it->second = device.Name();
        for (auto const& device : m_remoteConnectViewModel.RecentSessions())
            if (auto it = names.find(DeviceIdentity::NormalizeDeviceId(device.DeviceId())); it != names.end() && !device.Name().empty())
                it->second = device.Name();
        auto devices = vm.Devices();
        std::vector<RemoteDeviceEntry> nextDevices;
        for (auto const& [id, name] : names)
            nextDevices.emplace_back(hstring(id), hstring(name), hstring(name), m_remoteSessions && static_cast<bool>(m_remoteSessions->ClientPortMappingBridge(id)));
        std::ranges::sort(nextDevices, [](auto const& left, auto const& right)
                          {
                              return left.Name() < right.Name();
                          });
        const auto previousDevice = vm.TargetDeviceId();
        bool deviceChanged = devices.Size() != nextDevices.size();
        for (uint32_t i = 0; !deviceChanged && i < devices.Size(); ++i)
        {
            const auto old = devices.GetAt(i);
            const auto& next = nextDevices[i];
            deviceChanged = old.DeviceId() != next.DeviceId() || old.Name() != next.Name() || old.Online() != next.Online();
        }
        const auto previousRule = vm.SelectedMapping();
        if (deviceChanged)
        {
            devices.ReplaceAll(nextDevices);
            const auto desired = previousDevice.empty() ? hstring(connected) : previousDevice;
            const auto found = std::ranges::find_if(nextDevices, [&](auto const& device)
                                                    {
                                                        return device.DeviceId() == desired;
                                                    });
            vm.SelectedDevice(found != nextDevices.end() ? *found : nextDevices.empty() ? RemoteDeviceEntry{ nullptr } : nextDevices.front());
        }
        const auto target = std::wstring(vm.TargetDeviceId());
        const bool ready = !target.empty() && m_remoteSessions &&
            static_cast<bool>(m_remoteSessions->ClientPortMappingBridge(target));
        const auto route = ready ? m_remoteSessions->PortMappingRoute(target) : 0;
        vm.UpdateConnection(ready, LocalizationService::GetString(!ready ? L"PortMapping_ConnectFirst" :
                                                                  route == 4 ? L"PortMapping_ConnectedRelay" : route >= 1 && route <= 3 ? L"PortMapping_ConnectedDirect" : L"PortMapping_ConnectFirst"));
        std::vector<PortMappingEntry> nextRules;
        for (auto const& rule : m_settingsModel.PortMappingRules)
        {
            if (target.empty() || DeviceIdentity::NormalizeDeviceId(rule.DeviceId) != target) continue;
            const bool pending = std::ranges::any_of(m_pendingPortMappings, [&](auto const& job)
                                                     {
                                                         return job.first == rule.Id;
                                                     }) ||
                (ready && m_remoteSessions->IsPortMappingPending(rule));
                                                     const bool active = ready && m_remoteSessions->IsPortMappingActive(rule);
                                                     const auto address = rule.TargetAddress.find(L':') != std::wstring::npos ? L"[" + rule.TargetAddress + L"]" : rule.TargetAddress;
                                                     auto display = rule.Name + L"  127.0.0.1:" + std::to_wstring(rule.LocalPort) + L" → " + address + L":" + std::to_wstring(rule.TargetPort);
                                                     auto status = LocalizationService::GetString(pending ? L"PortMapping_AwaitingApproval" : active ? L"PortMapping_Active" : L"PortMapping_Off");
                                                     nextRules.emplace_back(rule.Id, hstring(display), hstring(status), active, pending);
        }
        auto rules = vm.Mappings();
        bool changed = rules.Size() != nextRules.size();
        for (uint32_t i = 0; !changed && i < rules.Size(); ++i)
        {
            const auto old = rules.GetAt(i);
            const auto& next = nextRules[i];
            changed = old.Id() != next.Id() || old.DisplayText() != next.DisplayText() || old.Status() != next.Status() ||
                old.Active() != next.Active() || old.Pending() != next.Pending();
        }
        if (changed)
        {
            rules.ReplaceAll(nextRules);
            const auto found = std::ranges::find_if(nextRules, [&](auto const& entry)
                                                    {
                                                        return previousRule && entry.Id() == previousRule.Id();
                                                    });
            vm.SelectedMapping(found != nextRules.end() ? *found : PortMappingEntry{ nullptr });
        }
    }

    bool App::SavePortMappingRules(std::vector<::Osmium::Core::PortMappingRule> rules)
    {
        auto previous = std::move(m_settingsModel.PortMappingRules);
        m_settingsModel.PortMappingRules = std::move(rules);
        try
        {
            const ::Osmium::Core::SettingsService settings(::Osmium::Core::ExecutableDirectory());
            settings.SaveSettings(m_settingsModel);
            return true;
        }
        catch (...)
        {
            m_settingsModel.PortMappingRules = std::move(previous);
            m_portMappingViewModel.Status(::Osmium::Core::LocalizationService::GetString(L"PortMapping_ErrorSave"));
            return false;
        }
    }

    void App::HandlePortMappingAction(std::wstring_view action)
    {
        if (m_exiting || m_portMappingEditing) return;
        if (action == L"Connect")
        {
            m_remoteConnectViewModel.TargetDeviceId(m_portMappingViewModel.TargetDeviceId());
            m_window.NavigateTo(L"RemoteConnect");
            return;
        }
        if (action == L"Shell")
        {
            const auto target = m_portMappingViewModel.TargetDeviceId();
            if (!target.empty()) OpenShellAssistance(std::wstring(target));
            return;
        }
        if (action == L"Add" || action == L"Edit")
        {
            EditPortMapping(action == L"Edit");
            return;
        }
        const auto selected = m_portMappingViewModel.SelectedMapping();
        if (!selected) return;
        const auto id = selected.Id();
        auto& rules = m_settingsModel.PortMappingRules;
        const auto found = std::ranges::find_if(rules, [&](auto const& rule)
                                                {
                                                    return rule.Id == id;
                                                });
        if (found == rules.end()) return;
        if (action == L"Enable") StartSavedPortMapping(*found);
        else if (action == L"Disable")
        {
            if (auto job = std::ranges::find_if(m_pendingPortMappings, [&](auto const& entry)
                                                {
                                                    return entry.first == id;
                                                }); job != m_pendingPortMappings.end())
                job->second.request_stop();
            else if (m_remoteSessions) m_remoteSessions->StopPortMapping(id, found->DeviceId);
            m_portMappingViewModel.Status(L"");
        }
        else if (action == L"Delete" && !selected.Pending())
        {
            const auto deviceId = found->DeviceId;
            auto next = rules;
            std::erase_if(next, [&](auto const& rule)
                          {
                              return rule.Id == id;
                          });
            if (SavePortMappingRules(std::move(next)) && m_remoteSessions) m_remoteSessions->StopPortMapping(id, deviceId);
        }
        RefreshPortMappings();
    }

    winrt::fire_and_forget App::EditPortMapping(bool edit)
    {
        auto lifetime = get_strong();
        using namespace Microsoft::UI::Xaml;
        using namespace Microsoft::UI::Xaml::Controls;
        using ::Osmium::Core::LocalizationService;
        using ::Osmium::Core::PortMappingRule;
        const auto target = std::wstring(m_portMappingViewModel.TargetDeviceId());
        if (target.empty() || m_portMappingEditing) co_return;
        const auto selected = m_portMappingViewModel.SelectedMapping();
        PortMappingRule rule;
        rule.DeviceId = target;
        rule.TargetAddress = L"127.0.0.1";
        if (edit)
        {
            if (!selected || selected.Pending()) co_return;
            const auto found = std::ranges::find_if(m_settingsModel.PortMappingRules, [&](auto const& item)
                                                    {
                                                        return item.Id == selected.Id();
                                                    });
            if (found == m_settingsModel.PortMappingRules.end()) co_return;
            rule = *found;
        }
        else
        {
            GUID id{};
            if (FAILED(CoCreateGuid(&id))) co_return;
            rule.Id = id;
        }
        m_portMappingEditing = true;
        struct ResetFlag
        {
            bool& Flag; ~ResetFlag()
            {
                Flag = false;
            }
        } reset{ m_portMappingEditing };
        try
        {
            const auto root = m_window.Content().as<FrameworkElement>().XamlRoot();
            if (!root) co_return;
            winrt::Osmium::ViewModels::PortMappingRuleDialogViewModel viewModel(
                hstring(rule.Name), edit ? hstring(std::to_wstring(rule.LocalPort)) : hstring{},
                hstring(rule.TargetAddress), edit ? hstring(std::to_wstring(rule.TargetPort)) : hstring{});
            ContentDialog dialog;
            dialog.XamlRoot(root);
            dialog.RequestedTheme(m_window.Content().as<FrameworkElement>().ActualTheme());
            dialog.Title(box_value(hstring(LocalizationService::GetString(edit ? L"PortMapping_EditMapping" : L"PortMapping_AddMapping"))));
            dialog.Content(viewModel);
            dialog.ContentTemplate(Application::Current().Resources().Lookup(
                box_value(L"PortMappingRuleDialogContentTemplate")).as<DataTemplate>());
            dialog.PrimaryButtonText(LocalizationService::GetString(L"PortMapping_Save"));
            dialog.CloseButtonText(LocalizationService::GetString(L"Dialog_Cancel"));
            dialog.DefaultButton(ContentDialogButton::Primary);
            auto saved = std::make_shared<std::optional<PortMappingRule>>();
            dialog.PrimaryButtonClick([rule, viewModel, saved](ContentDialog const&, ContentDialogButtonClickEventArgs const& args)
                                      {
                                          const auto trim = [](std::wstring_view value)
                                              {
                                                  const auto first = value.find_first_not_of(L" \t\r\n");
                                                  return first == std::wstring_view::npos ? std::wstring{} : std::wstring(value.substr(first, value.find_last_not_of(L" \t\r\n") - first + 1));
                                              };
                                          const auto parsePort = [&](std::wstring_view value) -> int
                                              {
                                                  int result{};
                                                  for (const auto ch : trim(value))
                                                  {
                                                      if (ch < L'0' || ch > L'9') return 0;
                                                      const int digit = ch - L'0';
                                                      // Check before multiplying so very long input cannot overflow the port accumulator.
                                                      if (result > (65535 - digit) / 10) return 0;
                                                      result = result * 10 + digit;
                                                  }
                                                  return result;
                                              };
                                          auto candidate = rule;
                                          candidate.Name = trim(viewModel.Name());
                                          candidate.LocalPort = parsePort(viewModel.LocalPort());
                                          candidate.TargetAddress = trim(viewModel.TargetAddress());
                                          candidate.TargetPort = parsePort(viewModel.TargetPort());
                                          if (candidate.Name.empty() || !candidate.LocalPort || !candidate.TargetPort || !::Osmium::Core::IsValidPortMappingAddress(candidate.TargetAddress))
                                          {
                                              args.Cancel(true);
                                              viewModel.ErrorText(hstring(LocalizationService::GetString(L"PortMapping_InvalidRule")));
                                              return;
                                          }
                                          *saved = std::move(candidate);
                                      });
            if (co_await dialog.ShowAsync() != ContentDialogResult::Primary || !*saved || m_exiting) co_return;
            auto next = m_settingsModel.PortMappingRules;
            if (edit)
            {
                const auto found = std::ranges::find_if(next, [&](auto const& item)
                                                        {
                                                            return item.Id == rule.Id;
                                                        });
                if (found == next.end()) co_return;
                *found = **saved;
            }
            else next.push_back(**saved);
            if (!SavePortMappingRules(std::move(next))) co_return;
            if (edit && m_remoteSessions) m_remoteSessions->StopPortMapping(rule.Id, rule.DeviceId);
            if (!edit && m_remoteSessions && m_remoteSessions->ClientPortMappingBridge(target)) StartSavedPortMapping(**saved);
            RefreshPortMappings();
        }
        catch (winrt::hresult_error const& error)
        {
            if (!m_exiting) m_portMappingViewModel.Status(error.message());
        }
        catch (std::exception const& error)
        {
            if (!m_exiting) m_portMappingViewModel.Status(winrt::to_hstring(error.what()));
        }
    }

    void App::StartSavedPortMapping(::Osmium::Core::PortMappingRule rule)
    {
        using ::Osmium::Core::PortMappingError;
        if (!m_remoteSessions || !m_remoteSessions->ClientPortMappingBridge(rule.DeviceId))
        {
            m_portMappingViewModel.Status(::Osmium::Core::LocalizationService::GetString(L"PortMapping_ConnectFirst"));
            return;
        }
        if (m_remoteSessions->IsPortMappingActive(rule) || std::ranges::any_of(m_pendingPortMappings, [&](auto const& job)
                                                                               {
                                                                                   return job.first == rule.Id;
                                                                               })) return;
        std::stop_source cancellation;
        m_pendingPortMappings.emplace_back(rule.Id, cancellation);
        m_portMappingViewModel.Status(L"");
        const auto dispatcher = m_window.DispatcherQueue();
        auto* coordinator = m_remoteSessions.get();
        m_portMappingWorkers.emplace_back([weak = get_weak(), dispatcher, coordinator, rule = std::move(rule), cancellation](std::stop_token stop) mutable
                                          {
                                              std::stop_callback onStop(stop, [&]
                                                                        {
                                                                            cancellation.request_stop();
                                                                        });
                                              auto error = PortMappingError::MappingClosed;
                                              try
                                              {
                                                  if (!cancellation.stop_requested()) error = coordinator->StartPortMapping(rule, nullptr, cancellation.get_token());
                                                  if (cancellation.stop_requested() && error == PortMappingError::None)
                                                  {
                                                      coordinator->StopPortMapping(rule.Id, rule.DeviceId);
                                                      error = PortMappingError::MappingClosed;
                                                  }
                                              }
                                              catch (...)
                                              {
                                                  error = PortMappingError::MappingUnavailable;
                                              }
                                              dispatcher.TryEnqueue([weak, id = rule.Id, deviceId = rule.DeviceId, error, cancellation]
                                                                    {
                                                                        if (auto self = weak.get(); self && !self->m_exiting)
                                                                        {
                                                                            std::erase_if(self->m_pendingPortMappings, [&](auto const& job)
                                                                                          {
                                                                                              return job.first == id;
                                                                                          });
                                                                            if (!cancellation.stop_requested() && ::Osmium::Core::DeviceIdentity::NormalizeDeviceId(deviceId) == self->m_portMappingViewModel.TargetDeviceId())
                                                                                self->m_portMappingViewModel.Status(::Osmium::Core::PortMappingErrorMessage(error));
                                                                            self->RefreshPortMappings();
                                                                        }
                                                                    });
                                          });
        RefreshPortMappings();
    }

    void App::OpenShellAssistance(std::wstring target)
    {
        if (target.empty()) target = m_selectedAccountDevice;
        if (!m_remoteSessions || target.empty())
        {
            m_portMappingViewModel.Status(L"Sign in and select an online device first.");
            return;
        }
        GUID ruleId{};
        if (FAILED(CoCreateGuid(&ruleId)))
        {
            m_portMappingViewModel.Status(L"Could not create an SSH tunnel identifier."); return;
        }
        ::Osmium::Core::PortMappingRule rule;
        rule.Id = ruleId;
        rule.DeviceId = std::move(target);
        rule.Name = L"SSH assistance";
        rule.LocalPort = 0;
        rule.TargetAddress = L"127.0.0.1";
        rule.TargetPort = 22;
        m_portMappingViewModel.Status(L"Requesting an SSH tunnel…");
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_portMappingWorkers.emplace_back([weak = get_weak(), dispatcher, rule](std::stop_token stop)
                                          {
                                              auto strong = weak.get();
                                              if (!strong || !strong->m_remoteSessions) return;
                                              auto* app = strong.get();
                                              strong = nullptr;
                                              std::uint16_t localPort{};
                                              const auto error = app->m_remoteSessions->StartPortMapping(rule, &localPort, stop);
                                              if (!dispatcher) return;
                                              dispatcher.TryEnqueue([weak, ruleId = rule.Id, deviceId = rule.DeviceId, localPort, error]
                                                                    {
                                                                        auto self = weak.get();
                                                                        if (!self) return;
                                                                        if (error != ::Osmium::Core::PortMappingError::None)
                                                                        {
                                                                            self->m_portMappingViewModel.Status(::Osmium::Core::PortMappingErrorMessage(error));
                                                                            return;
                                                                        }
                                                                        winrt::Osmium::UI::Xaml::View::Windows::ShellAssistanceWindow window;
                                                                        window.SetTunnel(localPort, winrt::hstring(deviceId));
                                                                        window.Closed([weak, ruleId, deviceId](auto&&, auto&&)
                                                                                      {
                                                                                          if (auto app = weak.get())
                                                                                          {
                                                                                              if (app->m_remoteSessions) app->m_remoteSessions->StopPortMapping(ruleId, deviceId);
                                                                                              std::erase_if(app->m_shellWindows, [ruleId](auto const& entry)
                                                                                                            {
                                                                                                                return entry.first == ruleId;
                                                                                                            });
                                                                                          }
                                                                                      });
                                                                        self->m_shellWindows.emplace_back(ruleId, window);
                                                                        self->ApplyThemeToWindow(window);
                                                                        window.Activate();
                                                                    });
                                          });
    }

    std::wstring App::QuickLaunchTarget() const
    {
        auto id = ::Osmium::Core::DeviceIdentity::NormalizeDeviceId(m_quickLaunchViewModel.TargetDeviceId());
        if (m_quickLaunchViewModel.TargetDeviceId().empty()) return std::wstring(m_deviceId);
        return id;
    }

    bool App::IsLocalQuickLaunchTarget(std::wstring_view target) const
    {
        return !target.empty() && target == std::wstring_view(m_deviceId);
    }

    bool App::BeginQuickLaunch(QuickLaunchOperation operation, std::wstring const& target)
    {
        if (m_pendingQuickLaunch || !m_signaling || !m_signaling->IsConnected() || target.empty())
        {
            m_quickLaunchViewModel.Status(L"Sign in and choose a reachable device.");
            return false;
        }
        GUID guid{};
        if (FAILED(CoCreateGuid(&guid))) return false;
        wchar_t buffer[40]{};
        if (!StringFromGUID2(guid, buffer, static_cast<int>(std::size(buffer)))) return false;
        m_pendingQuickLaunch = PendingQuickLaunch{ operation, std::wstring(buffer + 1, 36), target,
            std::chrono::steady_clock::now() + (operation == QuickLaunchOperation::Launch ? std::chrono::seconds(90) : std::chrono::seconds(30)) };
        m_quickLaunchViewModel.IsBusy(true);
        return true;
    }

    void App::CompleteQuickLaunch(winrt::hstring const& status)
    {
        m_pendingQuickLaunch.reset();
        m_quickLaunchViewModel.IsBusy(false);
        m_quickLaunchViewModel.Status(status);
    }

    void App::CancelQuickLaunch(winrt::hstring const& status)
    {
        if (!m_pendingQuickLaunch) return;
        auto pending = std::move(*m_pendingQuickLaunch);
        CompleteQuickLaunch(status);
        if (pending.Operation == QuickLaunchOperation::Launch && m_signaling && m_signaling->IsConnected())
        {
            try
            {
                m_signaling->SendQuickLaunchCancel(pending.Id, pending.Target);
            }
            catch (...)
            {
            }
        }
    }

    bool App::MatchesQuickLaunch(QuickLaunchOperation operation, winrt::Windows::Data::Json::JsonObject const& message) const
    {
        if (!m_pendingQuickLaunch || m_pendingQuickLaunch->Operation != operation ||
            message.GetNamedString(L"requestId", L"") != m_pendingQuickLaunch->Id) return false;
        const auto host = message.GetNamedString(L"hostDeviceId", L"");
        return host.empty() || host == m_pendingQuickLaunch->Target;
    }

    void App::ShowQuickLaunchEntries(std::wstring const& target, std::vector<::Osmium::Core::QuickLaunchBrowseEntry> const& directories,
                                     std::vector<::Osmium::Core::QuickLaunchBrowseEntry> const& executables)
    {
        m_quickLaunchViewModel.SelectedEntry(nullptr);
        auto entries = m_quickLaunchViewModel.BrowserEntries();
        entries.Clear();
        for (auto const& entry : directories)
            entries.Append(winrt::Osmium::ViewModels::QuickLaunchEntry(L"", target, entry.Name, entry.Path, entry.Name, true));
        for (auto const& entry : executables)
            entries.Append(winrt::Osmium::ViewModels::QuickLaunchEntry(L"", target, entry.Name, entry.Path, entry.Name, false));
    }

    void App::BrowseQuickLaunchDirectory()
    {
        auto target = QuickLaunchTarget();
        auto path = std::wstring(m_quickLaunchViewModel.Path());
        if (IsLocalQuickLaunchTarget(target))
        {
            const auto result = ::Osmium::Core::BrowseLocalDirectory(path.empty() ? std::nullopt : std::optional<std::wstring_view>(path));
            if (!result.Ok)
            {
                m_quickLaunchViewModel.Status(result.Reason); return;
            }
            ShowQuickLaunchEntries(target, result.Directories, result.Executables);
            m_quickLaunchViewModel.Path(result.CurrentPath);
            m_quickLaunchViewModel.ParentPath(result.ParentPath);
            m_quickLaunchViewModel.Status(L"Directory loaded.");
            return;
        }
        if (!BeginQuickLaunch(QuickLaunchOperation::Browse, target)) return;
        try
        {
            m_signaling->SendQuickLaunchBrowseRequest(m_pendingQuickLaunch->Id, target, path);
            m_quickLaunchViewModel.Status(L"Browsing remote device...");
        }
        catch (...)
        {
            CompleteQuickLaunch(L"Could not send browse request.");
        }
    }

    void App::AcceptQuickLaunchValidation(std::wstring const& target, std::wstring const& path, std::wstring const& name, std::wstring const& icon)
    {
        m_validatedQuickLaunchTarget = target;
        m_validatedQuickLaunchPath = path;
        m_validatedQuickLaunchIcon = icon;
        m_quickLaunchViewModel.ValidatedIconData(winrt::hstring(icon));
        m_quickLaunchViewModel.Path(path);
        m_quickLaunchViewModel.AppName(name);
        // Only a successful local or remote validation advances to review; unvalidated paths never reach Save.
        m_quickLaunchViewModel.WizardStep(2);
        m_quickLaunchViewModel.Status(L"Executable validated.");
    }

    void App::ValidateQuickLaunchPath()
    {
        auto target = QuickLaunchTarget();
        auto path = std::wstring(m_quickLaunchViewModel.Path());
        m_validatedQuickLaunchPath.clear();
        if (IsLocalQuickLaunchTarget(target))
        {
            const auto result = ::Osmium::Core::ValidateLocalExecutablePath(path);
            if (!result.Ok)
            {
                m_quickLaunchViewModel.Status(result.Reason); return;
            }
            if (result.NeedsExeSelection)
            {
                ShowQuickLaunchEntries(target, {}, result.Candidates);
                m_quickLaunchViewModel.Status(L"Choose an executable and validate it.");
            }
            else AcceptQuickLaunchValidation(target, result.ResolvedExePath, result.SuggestedName, result.IconData.value_or(L""));
            return;
        }
        if (!BeginQuickLaunch(QuickLaunchOperation::Validate, target)) return;
        try
        {
            m_signaling->SendQuickLaunchValidateRequest(m_pendingQuickLaunch->Id, target, path);
            m_quickLaunchViewModel.Status(L"Validating remote executable...");
        }
        catch (...)
        {
            CompleteQuickLaunch(L"Could not send validation request.");
        }
    }

    std::vector<::Osmium::Core::QuickLaunchBrowseEntry> App::ReadQuickLaunchEntries(winrt::Windows::Data::Json::JsonObject const& message, winrt::hstring const& key)
    {
        std::vector<::Osmium::Core::QuickLaunchBrowseEntry> entries;
        if (message.HasKey(key))
            for (auto const& value : message.GetNamedArray(key))
            {
                auto entry = value.GetObject();
                entries.push_back({ std::wstring(entry.GetNamedString(L"name", L"")), std::wstring(entry.GetNamedString(L"path", L"")) });
            }
        return entries;
    }

    void App::HandleQuickLaunchBrowseResponse(winrt::Windows::Data::Json::JsonObject const& message)
    {
        if (!MatchesQuickLaunch(QuickLaunchOperation::Browse, message)) return;
        const auto target = m_pendingQuickLaunch->Target;
        try
        {
            if (!message.GetNamedBoolean(L"ok", false))
            {
                CompleteQuickLaunch(message.GetNamedString(L"reason", L"Browse failed.")); return;
            }
            ShowQuickLaunchEntries(target, ReadQuickLaunchEntries(message, L"directories"), ReadQuickLaunchEntries(message, L"executables"));
            m_quickLaunchViewModel.Path(message.GetNamedString(L"currentPath", L""));
            m_quickLaunchViewModel.ParentPath(message.GetNamedString(L"parentPath", L""));
            CompleteQuickLaunch(L"Remote directory loaded.");
        }
        catch (...)
        {
            CompleteQuickLaunch(L"Invalid directory response.");
        }
    }

    void App::HandleQuickLaunchValidateResponse(winrt::Windows::Data::Json::JsonObject const& message)
    {
        if (!MatchesQuickLaunch(QuickLaunchOperation::Validate, message)) return;
        const auto target = m_pendingQuickLaunch->Target;
        try
        {
            if (!message.GetNamedBoolean(L"ok", false))
            {
                CompleteQuickLaunch(message.GetNamedString(L"reason", L"Validation failed.")); return;
            }
            if (message.GetNamedBoolean(L"needsExeSelection", false))
            {
                ShowQuickLaunchEntries(target, {}, ReadQuickLaunchEntries(message, L"candidates"));
                CompleteQuickLaunch(L"Choose an executable and validate it.");
                return;
            }
            auto icon = message.HasKey(L"iconData") && message.GetNamedValue(L"iconData").ValueType() == winrt::Windows::Data::Json::JsonValueType::String
                ? std::wstring(message.GetNamedString(L"iconData")) : std::wstring{};
            AcceptQuickLaunchValidation(target, std::wstring(message.GetNamedString(L"resolvedExePath", L"")),
                                        std::wstring(message.GetNamedString(L"suggestedName", L"")), icon);
            CompleteQuickLaunch(L"Executable validated.");
        }
        catch (...)
        {
            CompleteQuickLaunch(L"Invalid validation response.");
        }
    }

    winrt::fire_and_forget App::StartQuickLaunch(std::wstring target, std::wstring appId, std::wstring path, std::wstring name)
    {
        using ::Osmium::Core::LocalizationService;
        const auto weak = get_weak();
        if (!appId.empty() && (!m_account || !m_account->IsLoggedIn() || m_account->IsLocked() || m_quickLaunchSigningOut)) co_return;
        if (path.empty() || target.empty())
        {
            m_quickLaunchViewModel.Status(L"Choose an executable and device.");
            co_return;
        }
        if (IsLocalQuickLaunchTarget(target))
        {
            if (!appId.empty())
            {
                if (!m_window) co_return;
                bool accepted{};
                try
                {
                    accepted = co_await winrt::get_self<winrt::Osmium::UI::Xaml::View::Windows::implementation::MainWindow>(m_window)
                        ->ConfirmLocalQuickLaunchAsync(
                            winrt::hstring(name), winrt::hstring(::Osmium::Core::LocalizationService::GetString(L"QL_SelfDevicePrompt")));
                }
                catch (winrt::hresult_error const& error)
                {
                    if (auto app = weak.get(); app && !app->m_exiting) app->ShowErrorDialog(error.message());
                    co_return;
                }
                if (!accepted) co_return;
                const auto app = weak.get();
                if (!app || app->m_exiting) co_return;
                std::wstring error;
                if (::Osmium::Core::LaunchLocalExecutable(path, nullptr, nullptr, &error))
                    app->m_quickLaunchViewModel.Status(L"Application launched.");
                else
                    app->ShowErrorDialog(error);
                co_return;
            }
            std::wstring error;
            if (::Osmium::Core::LaunchLocalExecutable(path, nullptr, nullptr, &error))
                m_quickLaunchViewModel.Status(L"Application launched.");
            else
                ShowErrorDialog(error);
            co_return;
        }
        if (!m_account || !m_account->IsLoggedIn() || m_account->IsLocked() || m_quickLaunchSigningOut)
        {
            m_quickLaunchViewModel.Status(LocalizationService::GetString(L"Acc_ErrAuthRequired"));
            co_return;
        }
        if (!m_remoteSessions)
        {
            m_quickLaunchViewModel.Status(L"The remote session service is not ready.");
            co_return;
        }
        if (m_remoteSessions->IsControlledByDevice(target))
        {
            ShowErrorDialog(LocalizationService::GetString(L"Conn_ReverseSession"));
            co_return;
        }
        if (m_remoteSessions->IsControllingDevice(target))
        {
            ShowErrorDialog(LocalizationService::GetString(L"Conn_AlreadyControlling"));
            co_return;
        }
        if (const auto remaining = m_remoteSessions->RemainingConnectCooldownMs(); remaining > 0)
        {
            const std::array arguments{ std::to_wstring((static_cast<std::int64_t>(remaining) + 999) / 1000) };
            ShowErrorDialog(LocalizationService::Format(L"Assist_ConnectCooldownFmt", arguments));
            co_return;
        }
        const auto devices = m_account->Devices();
        const auto peer = std::ranges::find_if(devices, [&](auto const& device)
                                               {
                                                   return ::Osmium::Core::DeviceIdentity::NormalizeDeviceId(device.deviceId) == target;
                                               });
        if (peer == devices.end())
        {
            ShowErrorDialog(LocalizationService::GetString(L"QL_ErrNotOwnDevice"));
            co_return;
        }
        if (!peer->online)
        {
            ShowErrorDialog(LocalizationService::GetString(L"QL_ErrDeviceOffline"));
            co_return;
        }
        if (!peer->allowQuickLaunch)
        {
            ShowErrorDialog(LocalizationService::GetString(L"QL_ErrDisabled"));
            co_return;
        }
        if (!peer->allowRemote)
        {
            ShowErrorDialog(LocalizationService::GetString(L"QL_ErrRemoteDisabled"));
            co_return;
        }
        if (peer->isBeingControlled)
        {
            ShowErrorDialog(LocalizationService::GetString(L"QL_ErrHostBusy"));
            co_return;
        }
        if (m_remoteConnectViewModel.IsConnecting())
        {
            m_quickLaunchViewModel.Status(L"Another connection is in progress.");
            co_return;
        }
        if (!BeginQuickLaunch(QuickLaunchOperation::Launch, target)) co_return;
        try
        {
            m_signaling->SendQuickLaunchStartRequest(m_pendingQuickLaunch->Id, target, appId, path, name);
            m_quickLaunchViewModel.Status(L"Waiting for remote application...");
        }
        catch (...)
        {
            CompleteQuickLaunch(L"Could not send launch request.");
        }
    }

    void App::HandleQuickLaunchStartResponse(winrt::Windows::Data::Json::JsonObject const& message)
    {
        if (!MatchesQuickLaunch(QuickLaunchOperation::Launch, message)) return;
        if (!message.GetNamedBoolean(L"ok", false))
        {
            CompleteQuickLaunch(message.GetNamedString(L"reason", L"Launch failed.")); return;
        }
        const auto status = message.GetNamedString(L"status", L"");
        if (status == L"launching")
        {
            m_quickLaunchViewModel.Status(L"Waiting for application readiness..."); return;
        }
        if (status != L"ready") return;
        const auto target = m_pendingQuickLaunch->Target;
        if (!m_remoteSessions || m_remoteConnectViewModel.IsConnecting() ||
            m_remoteSessions->IsControlledByDevice(target) || m_remoteSessions->IsControllingDevice(target))
        {
            CancelQuickLaunch(L"A remote session is already active for this device.");
            return;
        }
        CompleteQuickLaunch(L"Application ready. Connecting...");
        m_remoteConnectViewModel.TargetDeviceId(target);
        m_remoteConnectViewModel.AccessCode(L"");
        m_remoteConnectViewModel.ViewOnly(false);
        m_remoteConnectViewModel.RelayOnly(false);
        m_window.NavigateTo(L"RemoteConnect");
        ConnectSelectedDevice(true);
    }

    void App::HandleAccountAction(winrt::hstring const& action)
    {
        if (action == L"SignIn") SignIn();
        else if (action == L"SendRegistrationCode") SendRegistrationCode();
        else if (action == L"CompleteRegistration") CompleteRegistration();
        else if (action == L"SignInWithKey") SignInWithKey();
        else if (action == L"VerifyTwoFa") VerifyTwoFa();
        else if (action == L"StartTwoFaSetup") StartTwoFaSetup();
        else if (action == L"ConfirmTwoFaSetup") ConfirmTwoFaSetup();
        else if (action == L"RemoveTwoFa") RemoveTwoFa();
        else if (action == L"SendLoginKeyCreationCode") SendLoginKeyCreationCode();
        else if (action == L"CreateLoginKey") CreateLoginKey();
        else if (action == L"DeleteLoginKey") DeleteLoginKey();
        else if (action == L"StartQrLogin") StartQrLogin();
        else if (action == L"CancelQrLogin") CancelQrLogin();
        else if (action == L"LookupRecovery") LookupRecovery();
        else if (action == L"SendPasswordResetCode") SendPasswordResetCode();
        else if (action == L"SendRecoveryLoginCode") SendRecoveryLoginCode();
        else if (action == L"ConfirmPasswordReset") ConfirmPasswordReset();
        else if (action == L"ConfirmRecoveryLogin") ConfirmRecoveryLogin();
        else if (action == L"SignOut") SignOut();
        else if (action == L"UpdateAccountProfile") UpdateAccountProfile();
        else if (action == L"RefreshBlacklist") RefreshBlacklist();
        else if (action == L"RemoveBlacklistUser") RemoveBlacklistUser();
        else if (action == L"RefreshAccountHistory") RefreshAccountHistory();
        else if (action == L"RefreshNativeAccountStatus") RefreshNativeAccountStatus();
        else if (action == L"SendEmailChangeCode") SendEmailChangeCode();
        else if (action == L"ConfirmEmailChange") ConfirmEmailChange();
        else if (action == L"SendPasswordSetupCode") SendPasswordSetupCode();
        else if (action == L"ConfirmPasswordSetup") ConfirmPasswordSetup();
        else if (action == L"SendRecoveryEmailCode") SendRecoveryEmailCode();
        else if (action == L"ConfirmRecoveryEmail") ConfirmRecoveryEmail();
        else if (action == L"RemoveRecoveryEmail") RemoveRecoveryEmail();
        else if (action == L"SendAccountLockCode") SendAccountLockCode();
        else if (action == L"LockAccount") LockAccount();
        else if (action == L"UnlockAccount") UnlockAccount();
        else if (action == L"BindOAuthProvider") BindOAuthProvider();
        else if (action == L"UnbindOAuthProvider") UnbindOAuthProvider();
        else if (action == L"NavigateSettings") m_window.NavigateTo(L"Settings");
        else if (action == L"OAuth:google") SignInWithOAuth(L"google");
        else if (action == L"OAuth:qq") SignInWithOAuth(L"qq");
        else if (action == L"OAuth:wechat") SignInWithOAuth(L"wechat");
    }

    void App::HandleSettingsAction(winrt::hstring const& action)
    {
        if (action == L"CheckForUpdates") CheckForUpdates();
        else if (action == L"RegenerateAccessCode") RegenerateAccessCode();
        else if (action == L"InstallService") RunServiceInstaller(true);
        else if (action == L"UninstallService") RunServiceInstaller(false);
        else if (action == L"ChoosePrivacyWallpaper") ChoosePrivacyWallpaper();
        else if (action == L"ResetPrivacyWallpaper") ResetPrivacyWallpaper();
        else if (action == L"SavePreferences") SavePreferences();
        else if (action == L"SaveLanguagePreference") SaveLanguagePreference();
        else if (action == L"SaveThemePreference") SaveThemePreference();
        else if (action == L"RestartForLanguage") RestartForLanguage();
        else if (action == L"ResetAdvancedDefaults") ResetAdvancedSettings();
        else if (action == L"ShowCachedWallpaper") ShowCachedWallpaper();
        else if (action == L"DeleteCachedWallpaper") DeleteCachedWallpaper();
        else if (action == L"SaveShellCredential") SaveShellCredential();
        else if (action == L"LoadShellCredential") LoadShellCredential();
        else if (action == L"ClearLogs") ClearLogs();
        else if (action == L"WakeDevice") WakeDevice();
        else if (action == L"ConfigureBossKey") ConfigureBossKey();
    }

    void App::HandleTouchLayoutsAction(winrt::hstring const& action)
    {
        if (action == L"RefreshTouchLayouts") LoadTouchLayouts(true);
        else if (action == L"PreviousTouchLayouts") LoadTouchLayouts(false, false);
        else if (action == L"NextTouchLayouts") LoadTouchLayouts(false, true);
        else if (action == L"ImportSelectedTouchLayout") ImportSelectedTouchLayout();
        else if (action == L"RenameSelectedTouchLayout") ChangeSelectedTouchLayout(false);
        else if (action == L"DeleteSelectedTouchLayout") ChangeSelectedTouchLayout(true);
    }

    void App::HandleQuickLaunchAction(winrt::hstring const& action)
    {
        if (action == L"SignIn")
        {
            m_window.NavigateTo(L"Account"); return;
        }
        if (action == L"Cancel")
        {
            CancelQuickLaunch(L"Request canceled.");
            m_quickLaunchViewModel.IsAddWizardOpen(false);
            return;
        }
        if (action == L"CloseWizard")
        {
            if (m_pendingQuickLaunch) CancelQuickLaunch(L"");
            m_quickLaunchViewModel.WizardStep(0);
            // Do not carry a validated target/path into the next add flow after the wizard closes.
            // 关闭时清除请求级状态，避免下一次添加误用旧目标或旧校验结果。
            m_quickLaunchViewModel.TargetDeviceId(L"");
            m_quickLaunchViewModel.AppName(L"");
            m_quickLaunchViewModel.BrowserEntries().Clear();
            m_quickLaunchViewModel.SelectedEntry(nullptr);
            m_validatedQuickLaunchTarget.clear();
            m_validatedQuickLaunchPath.clear();
            m_validatedQuickLaunchIcon.clear();
            m_quickLaunchViewModel.ValidatedIconData(L"");
            return;
        }
        if (action == L"BackStep")
        {
            m_quickLaunchViewModel.WizardStep(m_quickLaunchViewModel.WizardStep() - 1);
            return;
        }
        if (m_pendingQuickLaunch) return;
        if (action == L"Selected")
        {
            const auto host = m_quickLaunchViewModel.SelectedEligibleHost();
            const std::wstring target = host ? std::wstring(host.Id()) : std::wstring{};
            if (target.empty())
            {
                m_quickLaunchViewModel.Status(::Osmium::Core::LocalizationService::GetString(L"QL_NoEligibleHostDesc"));
                return;
            }
            m_quickLaunchViewModel.SelectedEntry(nullptr);
            m_quickLaunchViewModel.BrowserEntries().Clear();
            m_quickLaunchViewModel.TargetDeviceId(winrt::hstring(target));
            m_quickLaunchViewModel.Path(L"");
            m_quickLaunchViewModel.ParentPath(L"");
            m_quickLaunchViewModel.IsAddWizardOpen(true);
            // Selecting an eligible host starts the browse step with fresh path state.
            m_quickLaunchViewModel.WizardStep(1);
            BrowseQuickLaunchDirectory();
        }
        else if (action == L"Browse") BrowseQuickLaunchDirectory();
        else if (action == L"Up")
        {
            m_quickLaunchViewModel.Path(m_quickLaunchViewModel.ParentPath());
            BrowseQuickLaunchDirectory();
        }
        else if (action == L"Drives")
        {
            m_quickLaunchViewModel.Path(L""); BrowseQuickLaunchDirectory();
        }
        else if (action == L"Open")
        {
            auto entry = m_quickLaunchViewModel.SelectedEntry();
            if (!entry || entry.DeviceId() != QuickLaunchTarget()) return;
            m_quickLaunchViewModel.Path(entry.Path());
            if (entry.IsDirectory()) BrowseQuickLaunchDirectory(); else ValidateQuickLaunchPath();
        }
        else if (action == L"Validate") ValidateQuickLaunchPath();
        else if (action == L"Launch") StartQuickLaunch(QuickLaunchTarget(), L"", std::wstring(m_quickLaunchViewModel.Path()), std::wstring(m_quickLaunchViewModel.AppName()));
        else if (action == L"LaunchSaved")
        {
            if (auto entry = m_quickLaunchViewModel.SelectedApp())
                StartQuickLaunch(std::wstring(entry.DeviceId()), std::wstring(entry.Id()), std::wstring(entry.Path()), std::wstring(entry.Name()));
        }
        else if (action == L"Save") AddQuickLaunchApp();
        else if (action == L"Refresh") RefreshQuickLaunchApps();
        else if (action == L"Delete") DeleteQuickLaunchApp();
    }

    void App::CheckForUpdates()
    {
        if (m_checkingForUpdates) return;
        m_checkingForUpdates = true;
        m_settingsViewModel.UpdateStatus(L"Checking for updates…");
        m_settingsViewModel.UpdateInstallerLinkVisibility(winrt::Microsoft::UI::Xaml::Visibility::Collapsed);
        m_settingsViewModel.UpdatePortableLinkVisibility(winrt::Microsoft::UI::Xaml::Visibility::Collapsed);

        auto endpoint = m_settingsModel.SignalingServerUrl();
        if (endpoint.starts_with(L"wss://")) endpoint.replace(0, 6, L"https://");
        else if (endpoint.starts_with(L"ws://")) endpoint.replace(0, 5, L"http://");
        while (!endpoint.empty() && endpoint.back() == L'/') endpoint.pop_back();
#if defined(_M_ARM64)
        constexpr std::wstring_view architecture = L"arm64";
#else
        constexpr std::wstring_view architecture = L"x64";
#endif
        const auto version = ::Osmium::Core::AppVersionInfo::Current();
        const std::wstring architectureValue(architecture);
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        std::thread([weak = get_weak(), dispatcher, endpoint = std::move(endpoint), version, architectureValue]
                    {
                        std::optional<::Osmium::Update::WindowsRelease> release;
                        std::wstring failure;
                        try
                        {
                            const auto envelope = ::Osmium::Update::CheckForWindowsUpdate(endpoint, architectureValue, version);
                            if (envelope)
                            {
                                release = ::Osmium::Update::VerifyEnvelope(*envelope, architectureValue);
                                const auto installedVersion = ::Osmium::Core::AppVersionInfo::ParseFourPart(version);
                                const auto availableVersion = ::Osmium::Core::AppVersionInfo::ParseFourPart(release->Version);
                                if (!installedVersion || !availableVersion || *availableVersion <= *installedVersion) release.reset();
                            }
                        }
                        catch (std::exception const& error)
                        {
                            failure = winrt::to_hstring(error.what()).c_str();
                        }
                        catch (...)
                        {
                            failure = L"The update check failed.";
                        }

                        if (!dispatcher) return;
                        dispatcher.TryEnqueue([weak, release = std::move(release), failure = std::move(failure)]() mutable
                                              {
                                                  if (auto self = weak.get())
                                                  {
                                                      self->m_checkingForUpdates = false;
                                                      if (!failure.empty())
                                                      {
                                                          self->m_settingsViewModel.UpdateStatus(failure);
                                                          return;
                                                      }
                                                      if (!release)
                                                      {
                                                          self->m_settingsViewModel.UpdateStatus(L"Osmium is up to date.");
                                                          return;
                                                      }

                                                      std::wstring status = L"Version " + release->Version + L" is available.";
                                                      if (!release->Build.empty()) status += L"\n" + release->Build;
                                                      self->m_settingsViewModel.UpdateStatus(status);
                                                      if (!release->Archive.Urls.empty())
                                                      {
                                                          self->m_settingsViewModel.UpdatePortableLinkUri(winrt::Windows::Foundation::Uri(release->Archive.Urls.front()));
                                                          self->m_settingsViewModel.UpdatePortableLinkVisibility(winrt::Microsoft::UI::Xaml::Visibility::Visible);
                                                      }
                                                  }
                                              });
                    }).detach();
    }

    void App::RefreshConnectCooldown(bool refreshLabel)
    {
        if (!m_remoteConnectViewModel) return;
        const bool canInitiate = m_account && !m_account->IsLocked() && !m_quickLaunchSigningOut &&
            (m_account->IsLoggedIn() || (m_signaling && m_signaling->GuestControllerEnabled()));
        m_remoteConnectViewModel.CanInitiateRemote(canInitiate);
        if (m_remoteSessions)
            m_remoteSessions->UpdateSessionVirtualDisplayAccount(m_account && m_account->IsLoggedIn() &&
                                                                 !m_account->IsLocked() && !m_quickLaunchSigningOut ? m_account->UserId() : std::wstring{});
        const auto remainingMs = canInitiate && m_remoteSessions ? m_remoteSessions->RemainingConnectCooldownMs() : 0;
        const auto seconds = static_cast<int32_t>((static_cast<std::int64_t>(remainingMs) + 999) / 1000);
        if (!refreshLabel && m_remoteConnectViewModel.ConnectCooldownSeconds() == seconds) return;
        m_remoteConnectViewModel.ConnectCooldownSeconds(seconds);
        using ::Osmium::Core::LocalizationService;
        if (seconds > 0)
        {
            const std::array arguments{ std::to_wstring(seconds) };
            const auto label = LocalizationService::Format(L"Assist_ConnectCooldownFmt", arguments);
            m_remoteConnectViewModel.ConnectButtonText(label == L"Assist_ConnectCooldownFmt" ? L"Wait " + arguments[0] + L"s" : label);
        }
        else
        {
            const auto label = LocalizationService::GetString(L"Assist_ConnectBtn");
            m_remoteConnectViewModel.ConnectButtonText(label == L"Assist_ConnectBtn" ? L"Connect" : label);
        }
    }

    void App::ConnectSelectedDevice(bool sameAccountConnect)
    {
        RefreshConnectCooldown();
        if (!m_remoteConnectViewModel.CanConnect()) return;
        if (!m_remoteSessions)
        {
            m_remoteConnectViewModel.Status(L"The signaling service is not ready.");
            return;
        }
        const auto target = ::Osmium::Core::DeviceIdentity::NormalizeDeviceId(m_remoteConnectViewModel.TargetDeviceId());
        if (target.empty())
        {
            m_remoteConnectViewModel.Status(L"Enter a valid device ID.");
            return;
        }
        if (m_pendingRemoteConnectionWindow && !m_remoteConnectionWindowPending)
        {
            const auto staleWindow = std::exchange(m_pendingRemoteConnectionWindow, nullptr);
            try
            {
                staleWindow.Close();
            }
            catch (...)
            {
            }
        }
        const std::wstring targetName(::Osmium::Core::DeviceIdentity::FormatDeviceId(target));
        const std::wstring code(m_remoteConnectViewModel.AccessCode());
        const bool viewOnly = m_remoteConnectViewModel.ViewOnly(), relayOnly = m_remoteConnectViewModel.RelayOnly();
        m_remoteConnectViewModel.IsConnecting(true);
        m_remoteConnectViewModel.Status(L"Preparing remote connection...");
        m_connectCancelRequested = false;
        m_remoteConnectionWindowPending = true;
        m_activeConnectSessionId.clear();
        const auto dispatcher = m_window.DispatcherQueue();
        winrt::Osmium::UI::Xaml::View::Windows::RemoteSessionWindow connectionWindow;
        connectionWindow.BeginConnection(hstring(targetName));
        PrepareRemoteSessionWindow(connectionWindow);
        m_pendingRemoteConnectionWindow = connectionWindow;
        connectionWindow.Closed([weak = get_weak()](auto const& sender, auto const&)
                                {
                                    if (auto app = weak.get(); app && app->m_pendingRemoteConnectionWindow == sender)
                                    {
                                        app->m_pendingRemoteConnectionWindow = nullptr;
                                        if (app->m_remoteConnectionWindowPending) app->CancelClientConnect();
                                    }
                                });
        if (m_bossKeyHidden)
        {
            connectionWindow.SetBossKeyHidden(true);
            connectionWindow.AppWindow().Hide();
            m_bossKeyWindows.push_back(
                winrt::Microsoft::UI::GetWindowFromWindowId(connectionWindow.AppWindow().Id()));
        }
        else connectionWindow.Activate();
        if (m_connectWorker.joinable()) m_connectWorker.join();
        m_connectWorker = std::jthread([weak = get_weak(), dispatcher, target, code, viewOnly, relayOnly, sameAccountConnect](std::stop_token stop)
                                       {
                                           ::Osmium::Core::RemoteConnectResult result;
                                           try
                                           {
                                               winrt::init_apartment(winrt::apartment_type::multi_threaded);
                                               if (auto app = weak.get(); app && !stop.stop_requested())
                                               {
                                                   result = app->m_remoteSessions->Connect(target, code, viewOnly, relayOnly, sameAccountConnect);
                                                   if (stop.stop_requested() && result.accepted) app->m_remoteSessions->Cancel(result.sessionId);
                                               }
                                               winrt::uninit_apartment();
                                           }
                                           catch (...)
                                           {
                                               result.message = L"Could not start the remote connection.";
                                           }
                                           dispatcher.TryEnqueue([weak, result = std::move(result)]
                                                                 {
                                                                     auto app = weak.get();
                                                                     if (!app || app->m_exiting) return;
                                                                     app->m_activeConnectSessionId = result.sessionId;
                                                                     if (!result.accepted || !app->m_remoteSessions->HasClientSession(result.sessionId))
                                                                     {
                                                                         app->m_activeConnectSessionId.clear();
                                                                         app->m_remoteConnectViewModel.IsConnecting(false);
                                                                         const auto failure = result.accepted ? app->m_remoteSessions->LastState() : result.message;
                                                                         app->m_remoteConnectViewModel.Status(failure);
                                                                         if (app->m_remoteConnectionWindowPending && app->m_pendingRemoteConnectionWindow)
                                                                             app->m_pendingRemoteConnectionWindow.ShowConnectionFailure(hstring(failure));
                                                                         app->m_remoteConnectionWindowPending = false;
                                                                         return;
                                                                     }
                                                                     if (app->m_clientSessionWindows.contains(result.sessionId))
                                                                     {
                                                                         app->m_activeConnectSessionId.clear();
                                                                         app->m_remoteConnectViewModel.IsConnecting(false);
                                                                     }
                                                                     if (app->m_connectCancelRequested) app->m_remoteSessions->Cancel(result.sessionId);
                                                                     else app->m_remoteConnectViewModel.Status(app->m_remoteSessions->LastState());
                                                                 });
                                       });
    }

    void App::CancelClientConnect()
    {
        m_connectCancelRequested = true;
        auto pendingWindow = m_remoteConnectionWindowPending
            ? std::exchange(m_pendingRemoteConnectionWindow, nullptr) : nullptr;
        m_remoteConnectionWindowPending = false;
        m_remoteConnectViewModel.Status(L"Cancelling connection...");
        if (m_remoteSessions && !m_activeConnectSessionId.empty()) m_remoteSessions->Cancel(m_activeConnectSessionId);
        else m_connectWorker.request_stop();
        if (pendingWindow)
        {
            try
            {
                pendingWindow.Close();
            }
            catch (...)
            {
            }
        }
    }

    void App::RefreshRecentSessions()
    {
        auto entries = m_remoteConnectViewModel.RecentSessions();
        entries.Clear();
        for (auto const& session : m_settingsModel.RecentSessions)
            entries.Append(winrt::Osmium::ViewModels::RemoteDeviceEntry(session.DeviceId,
                                                                        session.DisplayName() + L" · " + session.FormattedId(), session.Remark.value_or(L""), false));
    }

    void App::RememberRemoteSession(std::wstring const& id)
    {
        try
        {
            const ::Osmium::Core::SettingsService service(::Osmium::Core::ExecutableDirectory());
            auto preferences = service.ReadSettings();
            auto& sessions = preferences.RecentSessions;
            auto it = std::ranges::find(sessions, id, &::Osmium::Core::RecentSessionRecord::DeviceId);
            ::Osmium::Core::RecentSessionRecord entry;
            if (it != sessions.end())
            {
                entry = std::move(*it); sessions.erase(it);
            }
            entry.DeviceId = id;
            entry.LastConnectedAt = winrt::clock::now();
            for (auto const& device : m_remoteConnectViewModel.AccountDevices())
            {
                const auto deviceName = device.Name();
                const std::wstring_view alias(deviceName.c_str(), deviceName.size());
                if (device.DeviceId() == id && alias.find_first_not_of(L" \t\r\n") != std::wstring_view::npos)
                {
                    entry.Alias.assign(alias);
                    break;
                }
            }
            sessions.insert(sessions.begin(), std::move(entry));
            // Match the legacy SettingsService cap; ordering is most-recent first.
            // 最近连接只保留 12 条，保持旧设置的容量语义。
            if (sessions.size() > 12) sessions.resize(12);
            service.SaveSettings(preferences);
            m_settingsModel.RecentSessions = std::move(sessions);
            RefreshRecentSessions();
        }
        catch (...)
        {
        }
    }

    void App::ModifyRecentSessions(winrt::hstring const& action, winrt::hstring const& deviceId)
    {
        try
        {
            const ::Osmium::Core::SettingsService service(::Osmium::Core::ExecutableDirectory());
            auto preferences = service.ReadSettings();
            auto& sessions = preferences.RecentSessions;
            if (action == L"ClearRecent") sessions.clear();
            else if (action == L"RemoveRecent")
            {
                if (std::erase_if(sessions, [&](auto const& entry)
                                  {
                                      return entry.DeviceId == std::wstring_view(deviceId);
                                  }) == 0) return;
            }
            else
            {
                auto selected = m_remoteConnectViewModel.SelectedRecentSession();
                if (!selected) return;
                const std::wstring id(selected.DeviceId());
                auto it = std::ranges::find(sessions, id, &::Osmium::Core::RecentSessionRecord::DeviceId);
                if (it == sessions.end()) return;
                const std::wstring remark(m_remoteConnectViewModel.RenameName());
                it->Remark = remark.empty() ? std::nullopt : std::optional<std::wstring>(remark);
            }
            service.SaveSettings(preferences);
            m_settingsModel.RecentSessions = std::move(sessions);
            RefreshRecentSessions();
        }
        catch (...)
        {
            m_remoteConnectViewModel.Status(L"Could not save recent sessions.");
        }
    }

    void App::SyncSignalingDeviceIdentity()
    {
        if (m_exiting || !m_signaling) return;
        const auto [assignedId, assignedSecret] = m_signaling->DeviceIdentitySnapshot();
        const auto normalized = ::Osmium::Core::DeviceIdentity::NormalizeDeviceId(assignedId);
        if (normalized.size() < 6 || normalized.size() > 12) return;

        try
        {
            const ::Osmium::Core::SettingsService settings(::Osmium::Core::ExecutableDirectory());
            const auto current = settings.ReadLocalProfile();
            if (::Osmium::Core::DeviceIdentity::NormalizeDeviceId(std::wstring(current.deviceId)) == normalized &&
                std::wstring(current.deviceSecret) == assignedSecret && std::wstring(m_deviceId) == normalized) return;

            // The registration acknowledgement is authoritative for server-assigned identity; persist it before updating dependent services.
            // server 分配的设备 ID 和回退密钥必须同步到账户、协调器和快速启动主机模型。
            static_cast<void>(settings.AdoptAssignedDeviceId(normalized, assignedSecret));
            const auto profile = settings.ReadLocalProfile();
            m_deviceId = profile.deviceId;
            m_overviewViewModel.HasDeviceId(!profile.deviceId.empty());
            m_overviewViewModel.DeviceName(profile.deviceName);
            m_settingsViewModel.WallpaperDeviceId(profile.deviceId);
            UpdateLocalDeviceCard(profile);
            if (m_account) m_account->UpdateLocalIdentity(std::wstring(profile.deviceId), std::wstring(profile.deviceSecret));
            if (m_remoteSessions)
            {
                m_remoteSessions->UpdateProfile(profile);
                const auto userId = m_account && m_account->IsLoggedIn() && !m_account->IsLocked()
                    ? m_account->UserId() : std::wstring{};
                m_remoteSessions->UpdateSessionVirtualDisplayAccount(userId);
            }
            if (m_quickLaunchHost)
            {
                const auto userId = m_account && m_account->IsLoggedIn() && !m_account->IsLocked()
                    ? m_account->UserId() : std::wstring{};
                m_quickLaunchHost->UpdatePolicy(userId, std::wstring(profile.deviceId),
                                                m_settingsModel.HostAllowQuickLaunch, profile.allowRemoteControl);
            }
            if (m_lanRemote) m_lanRemote->UpdateLocalName(std::wstring(profile.deviceName));
            m_signaling->UpdateDeviceIdentity(std::wstring(profile.deviceId), std::wstring(profile.deviceSecret));
            UpdateQuickLaunchPolicy();
            RefreshQuickLaunchEligibleHosts();
            RefreshSidebarNavigation();
            RefreshPeerActions();
        }
        catch (winrt::hresult_error const& error)
        {
            if (m_logging) m_logging->Warn("Could not persist the signaling-assigned device identity: " + winrt::to_string(error.message()));
        }
        catch (std::exception const& error)
        {
            if (m_logging) m_logging->Warn(std::string("Could not persist signaling-assigned device identity: ") + error.what());
        }
    }

    void App::OnAccountAuthenticated()
    {
        m_accountViewModel.IsSignedIn(m_account && m_account->IsLoggedIn());
        StartLtokenRefresh();
        RefreshConnectCooldown();
        UpdateQuickLaunchPolicy();
        if (m_account && m_account->IsLoggedIn())
        {
            RefreshAccountDevices();
            RefreshLoginKeys();
            RefreshQuickLaunchApps();
            RefreshBlacklist();
            RefreshAccountHistory();
        }
        else
        {
            ++m_deviceListRevision;
            ApplyAccountDeviceList({});
        }
    }

    void App::CloseRemoteSessionWindow() noexcept
    {
        const auto primary = std::exchange(m_remoteSessionWindow, nullptr);
        const auto pending = std::exchange(m_pendingRemoteConnectionWindow, nullptr);
        m_activeClipboardSessionId.clear();
        m_clipboardSyncSessionId.clear();
        m_remoteConnectionWindowPending = false;
        auto windows = std::move(m_clientSessionWindows);
        m_clientSessionWindows.clear();
        bool primaryClosed{};
        for (auto const& entry : windows)
        {
            primaryClosed = primaryClosed || entry.second == primary;
            try
            {
                entry.second.Close();
            }
            catch (...)
            {
            }
        }
        if (pending && pending != primary)
            try
            {
                pending.Close();
            }
            catch (...)
            {
            }
            if (primary && !primaryClosed)
                try
                {
                    primary.Close();
                }
                catch (...)
                {
                }
                windows.clear();
    }

    void App::RequestExit()
    {
        if (m_exiting) return;
        ResetHostSessionUi();
        m_exiting = true;
        m_activationRevoker.revoke();
        m_connectWorker.request_stop();
        if (m_connectWorker.joinable()) m_connectWorker.join();
        CloseRemoteSessionWindow();
        if (m_lanRemote) m_lanRemote->Shutdown();
        if (m_remoteSessions) m_remoteSessions->StopClientSessions();
        if (m_remoteSessions) m_remoteSessions->StopHostSessions();
        auto shellWindows = std::move(m_shellWindows);
        m_shellWindows.clear();
        for (auto& entry : shellWindows)
        {
            try
            {
                entry.second.Close();
            }
            catch (...)
            {
            }
        }
        shellWindows.clear();
        auto remoteTerminalWindows = std::move(m_remoteTerminalWindows);
        m_remoteTerminalWindows.clear();
        for (auto& entry : remoteTerminalWindows)
        {
            try
            {
                entry.second.Close();
            }
            catch (...)
            {
            }
        }
        remoteTerminalWindows.clear();
        if (m_captchaPresenter)
        {
            m_captchaPresenter->CloseAll();
            m_captchaPresenter.reset();
        }
        if (m_clipboardSyncTimer) m_clipboardSyncTimer.Stop();
        m_clipboardSyncTimer = nullptr;
        if (m_ltokenRefreshTimer) m_ltokenRefreshTimer.Stop();
        m_ltokenRefreshTimer = nullptr;
        if (m_account) m_account->SetLtokenChangedHandler({});
        if (m_uiStateTimer) m_uiStateTimer.Stop();
        m_uiStateTimer = nullptr;
        CloseAnnouncementWindow();
        CancelQuickLaunch(L"Application exiting.");
        m_extendedDisplayInviteCancellation.request_stop();
        m_qrWorker.request_stop();
        if (m_qrWorker.joinable()) m_qrWorker.join();
        m_qrWorker.request_stop();
        if (m_qrWorker.joinable()) m_qrWorker.join();
        if (m_fileWorkspaceQueue)
        {
            m_fileWorkspaceQueue->Cancel(); m_fileWorkspaceQueue->Shutdown();
        }
        for (auto& worker : m_portMappingWorkers) worker.request_stop();
        m_portMappingWorkers.clear();
        RemoveTrayIcon();
        if (m_taskbarFlash) m_taskbarFlash->Clear();
        if (m_quickLaunchHost) m_quickLaunchHost->Stop();
        if (m_signaling) m_signaling->Stop();
        auto window = std::exchange(m_window, nullptr);
        try
        {
            if (window) window.Close();
        }
        catch (...)
        {
        }
        window = nullptr;
        try
        {
            winrt::Microsoft::UI::Xaml::Application::Current().Exit();
        }
        catch (...)
        {
        }
    }

    void App::ShowMainWindow()
    {
        if (m_exiting || !m_window) return;
        const auto appWindow = m_window.AppWindow();
        if (auto presenter = appWindow.Presenter().try_as<winrt::Microsoft::UI::Windowing::OverlappedPresenter>();
            presenter && presenter.State() == winrt::Microsoft::UI::Windowing::OverlappedPresenterState::Minimized)
            presenter.Restore();
        appWindow.Show();
        m_window.Activate();
    }

    void App::RemoveTrayIcon() noexcept
    {
        if (!m_trayIcon) return;
        const auto tray = std::exchange(m_trayIcon, nullptr);
        winrt::get_self<winrt::Osmium::UI::Shell::implementation::NotifyIconXamlHostWindow>(tray)->Remove();
    }

    void App::RequestServiceAutoStart(bool enabled, ::Osmium::Core::SettingsService const& settings)
    {
        try
        {
            if (enabled)
            {
                if (m_account) m_account->StageServiceSessionForElevation();
                settings.StageServiceIdentityForElevation();
            }
        }
        catch (...)
        {
            m_settingsViewModel.ServiceAutoStart(::Osmium::Core::IsServiceAutoStartEnabled());
            m_accountViewModel.AccountStatus(L"Could not stage the account identity for the background host.");
            return;
        }
        const auto dataDirectory = settings.DataDirectory();
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountStatus(enabled ? L"Enabling the background host…" : L"Disabling the background host…");
        std::thread([weak = get_weak(), dispatcher, enabled, dataDirectory]
                    {
                        bool success = false;
                        try
                        {
                            success = enabled ? ::Osmium::Core::EnableServiceAutoStart(dataDirectory) :
                                ::Osmium::Core::DisableServiceAutoStart();
                        }
                        catch (...)
                        {
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, success, enabled]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      const bool active = ::Osmium::Core::IsServiceAutoStartEnabled();
                                                                      app->m_settingsViewModel.ServiceAutoStart(active);
                                                                      app->m_accountViewModel.AccountStatus(success ? L"Background host setting updated" :
                                                                                                            L"Could not update the background host setting");
                                                                  }
                                                              });
                    }).detach();
    }

    void App::StartQrLogin()
    {
        try
        {
            InitializeAccount();
        }
        catch (winrt::hresult_error const& error)
        {
            m_accountViewModel.QrStatus(error.message()); return;
        }
        m_qrWorker.request_stop();
        if (m_qrWorker.joinable()) m_qrWorker.join();
        m_qrId.clear();
        m_qrPollSecret.clear();
        m_accountViewModel.QrImageSource(nullptr);
        m_accountViewModel.QrImageVisibility(winrt::Microsoft::UI::Xaml::Visibility::Collapsed);
        m_accountViewModel.QrStatus(L"Creating a sign-in QR code…");
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_qrWorker = std::jthread([weak = get_weak(), dispatcher](std::stop_token stopToken)
                                  {
                                      auto app = weak.get();
                                      if (!app) return;
                                      try
                                      {
                                          const auto created = app->m_account->CreateQrLogin();
                                          if (stopToken.stop_requested()) return;
                                          if (!created.ok || !created.data || created.data.ValueType() != winrt::Windows::Data::Json::JsonValueType::Object)
                                          {
                                              if (dispatcher) dispatcher.TryEnqueue([weak, code = created.code]
                                                                                    {
                                                                                        if (auto target = weak.get()) target->m_accountViewModel.QrStatus(L"Could not create QR sign-in session (" + std::to_wstring(code) + L")");
                                                                                    });
                                              return;
                                          }
                                          const auto session = created.data.GetObject();
                                          const auto qrUrl = session.GetNamedString(L"qr_url", L"");
                                          const auto pollUrl = session.GetNamedString(L"poll_url", L"");
                                          const auto qrId = session.GetNamedString(L"qr_id", L"");
                                          const auto pollSecret = session.GetNamedString(L"poll_secret", L"");
                                          const int pollInterval = session.HasKey(L"poll_interval_ms")
                                              ? static_cast<int>(session.GetNamedNumber(L"poll_interval_ms")) : 1500;
                                          const int expiresIn = session.HasKey(L"expires_in")
                                              ? static_cast<int>(session.GetNamedNumber(L"expires_in")) : 180;
                                          if (qrUrl.empty() || pollUrl.empty() || qrId.empty() || pollSecret.empty())
                                          {
                                              if (dispatcher) dispatcher.TryEnqueue([weak]
                                                                                    {
                                                                                        if (auto target = weak.get()) target->m_accountViewModel.QrStatus(L"The QR sign-in response was incomplete.");
                                                                                    });
                                              return;
                                          }
                                          if (dispatcher) dispatcher.TryEnqueue([weak, qrUrl, qrId, pollSecret]
                                                                                {
                                                                                    if (auto target = weak.get())
                                                                                    {
                                                                                        target->m_qrId = qrId;
                                                                                        target->m_qrPollSecret = pollSecret;
                                                                                        target->m_accountViewModel.QrImageSource(::Osmium::Core::CreateQrCodeBitmap(qrUrl, 416));
                                                                                        target->m_accountViewModel.QrImageVisibility(winrt::Microsoft::UI::Xaml::Visibility::Visible);
                                                                                        target->m_accountViewModel.QrStatus(L"Scan this code with your phone to sign in.");
                                                                                    }
                                                                                });
                                          const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(std::clamp(expiresIn, 15, 600));
                                          const auto interval = std::chrono::milliseconds(std::clamp(pollInterval, 1000, 4000));
                                          int networkErrors = 0;
                                          while (!stopToken.stop_requested() && std::chrono::steady_clock::now() < deadline)
                                          {
                                              for (auto elapsed = std::chrono::milliseconds(0); elapsed < interval && !stopToken.stop_requested();
                                                   elapsed += std::chrono::milliseconds(100)) std::this_thread::sleep_for(std::chrono::milliseconds(100));
                                              if (stopToken.stop_requested()) return;
                                              const auto status = app->m_account->PollQrLoginStatus(pollUrl, pollSecret);
                                              if (status.code == ::Osmium::Core::OsmiumErrorCode::NetworkError)
                                              {
                                                  if (++networkErrors >= 6)
                                                  {
                                                      if (dispatcher) dispatcher.TryEnqueue([weak]
                                                                                            {
                                                                                                if (auto target = weak.get()) target->m_accountViewModel.QrStatus(L"QR sign-in expired after repeated network errors.");
                                                                                            });
                                                      return;
                                                  }
                                                  continue;
                                              }
                                              networkErrors = 0;
                                              if (!status.ok || !status.data || status.data.ValueType() != winrt::Windows::Data::Json::JsonValueType::Object)
                                              {
                                                  if (dispatcher) dispatcher.TryEnqueue([weak, code = status.code]
                                                                                        {
                                                                                            if (auto target = weak.get()) target->m_accountViewModel.QrStatus(L"QR sign-in expired (" + std::to_wstring(code) + L")");
                                                                                        });
                                                  return;
                                              }
                                              const auto data = status.data.GetObject();
                                              const auto state = data.GetNamedString(L"state", L"");
                                              if (state == L"scanned" || state == L"awaiting_confirm")
                                              {
                                                  const auto message = state == L"scanned" ? L"QR scanned; waiting for confirmation…" : L"Confirm sign-in on your phone…";
                                                  if (dispatcher) dispatcher.TryEnqueue([weak, message]
                                                                                        {
                                                                                            if (auto target = weak.get()) target->m_accountViewModel.QrStatus(message);
                                                                                        });
                                              }
                                              else if (state == L"confirmed")
                                              {
                                                  const bool applied = app->m_account->ApplyQrLoginSession(data);
                                                  if (dispatcher) dispatcher.TryEnqueue([weak, applied]
                                                                                        {
                                                                                            if (auto target = weak.get())
                                                                                            {
                                                                                                target->m_accountViewModel.QrStatus(applied ? L"QR sign-in succeeded." : L"QR sign-in returned an invalid session.");
                                                                                                target->m_accountViewModel.QrImageVisibility(winrt::Microsoft::UI::Xaml::Visibility::Collapsed);
                                                                                                target->m_qrId.clear(); target->m_qrPollSecret.clear();
                                                                                                if (applied)
                                                                                                {
                                                                                                    target->OnAccountAuthenticated();
                                                                                                }
                                                                                            }
                                                                                        });
                                                  return;
                                              }
                                              else if (state == L"cancelled" || state == L"expired")
                                              {
                                                  if (dispatcher) dispatcher.TryEnqueue([weak]
                                                                                        {
                                                                                            if (auto target = weak.get()) target->m_accountViewModel.QrStatus(L"QR sign-in was cancelled or expired.");
                                                                                        });
                                                  return;
                                              }
                                          }
                                          if (!stopToken.stop_requested() && dispatcher) dispatcher.TryEnqueue([weak]
                                                                                                               {
                                                                                                                   if (auto target = weak.get()) target->m_accountViewModel.QrStatus(L"QR sign-in expired.");
                                                                                                               });
                                      }
                                      catch (std::exception const& error)
                                      {
                                          if (dispatcher) dispatcher.TryEnqueue([weak, message = std::string(error.what())]
                                                                                {
                                                                                    if (auto target = weak.get()) target->m_accountViewModel.QrStatus(winrt::to_hstring(message));
                                                                                });
                                      }
                                  });
    }

    void App::CancelQrLogin()
    {
        m_qrWorker.request_stop();
        if (m_qrWorker.joinable()) m_qrWorker.join();
        if (m_account && !m_qrId.empty() && !m_qrPollSecret.empty())
        {
            try
            {
                m_account->CancelQrLogin(m_qrId, m_qrPollSecret);
            }
            catch (...)
            {
            }
        }
        m_qrId.clear();
        m_qrPollSecret.clear();
        m_accountViewModel.QrImageSource(nullptr);
        m_accountViewModel.QrImageVisibility(winrt::Microsoft::UI::Xaml::Visibility::Collapsed);
        m_accountViewModel.QrStatus(L"QR sign-in cancelled.");
    }

    void App::RunServiceInstaller(bool install)
    {
        if (m_exiting || m_serviceInstallerBusy || (m_remoteSessions && m_remoteSessions->HasActiveSessions()) ||
            ::Osmium::Core::IsServiceHostStreaming()) return;
        using ::Osmium::Core::LocalizationService;
        m_serviceInstallerBusy = true;
        RefreshHomeActions();
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_settingsViewModel.SystemServiceStatus(LocalizationService::GetString(install ? L"Home_ServiceInstalling" : L"Home_ServiceRemoving"));
        std::thread([weak = get_weak(), dispatcher, install]
                    {
                        const bool success = ::Osmium::Core::RunElevatedCommand(install ? L"--install-service" : L"--uninstall-service");
                        if (dispatcher) dispatcher.TryEnqueue([weak, install, success]
                                                              {
                                                                  if (auto app = weak.get(); app && !app->m_exiting)
                                                                  {
                                                                      app->m_serviceInstallerBusy = false;
                                                                      app->m_homeNextServiceCheck = {};
                                                                      app->RefreshHomeActions();
                                                                      app->m_settingsViewModel.SystemServiceStatus(LocalizationService::GetString(!success ? L"Home_ServiceFailed" :
                                                                                                                                                  app->m_homeServiceReady ? L"Home_ServiceRunning" : install ? L"Home_ServiceInstalled" : L"Home_ServiceRemoved"));
                                                                      if (!success) app->ShowErrorDialog(LocalizationService::GetString(L"Home_ServiceFailed"));
                                                                  }
                                                              });
                    }).detach();
    }

    void App::HandleRemotePowerMessage(winrt::Windows::Data::Json::JsonObject const& message)
    {
        if (!m_remotePower) return;
        const auto type = message.GetNamedString(L"type", L"");
        const auto readString = [&message](wchar_t const* key)
            {
                return message.HasKey(key) && message.GetNamedValue(key).ValueType() ==
                    winrt::Windows::Data::Json::JsonValueType::String
                    ? std::wstring(message.GetNamedString(key)) : std::wstring{};
            };
        if (type == L"power_command")
        {
            ::Osmium::Core::RemotePowerCommand command;
            command.commandId = readString(L"commandId");
            command.action = readString(L"action");
            command.requesterUserId = readString(L"requesterUserId");
            command.requesterDeviceId = readString(L"requesterDeviceId");
            command.requesterDeviceName = readString(L"requesterDeviceName");
            if (message.HasKey(L"delaySeconds") && message.GetNamedValue(L"delaySeconds").ValueType() ==
                winrt::Windows::Data::Json::JsonValueType::Number)
                command.delaySeconds = static_cast<int>(message.GetNamedNumber(L"delaySeconds"));
            m_remotePower->HandlePowerCommand(command);
        }
        else if (type == L"power_wol_relay")
        {
            ::Osmium::Core::RemotePowerWolRelay relay;
            relay.commandId = readString(L"commandId");
            relay.requesterUserId = readString(L"requesterUserId");
            relay.requesterDeviceId = readString(L"requesterDeviceId");
            relay.targetDeviceId = readString(L"targetDeviceId");
            relay.targetDeviceName = readString(L"targetDeviceName");
            const auto readArray = [&message](wchar_t const* key, std::vector<std::wstring>& output)
                {
                    if (!message.HasKey(key) || message.GetNamedValue(key).ValueType() !=
                        winrt::Windows::Data::Json::JsonValueType::Array) return;
                    for (auto const& value : message.GetNamedArray(key))
                        if (value.ValueType() == winrt::Windows::Data::Json::JsonValueType::String)
                            output.emplace_back(value.GetString());
                };
            readArray(L"macs", relay.macs);
            readArray(L"broadcasts", relay.broadcasts);
            m_remotePower->HandleWolRelay(relay);
        }
    }

    void App::RefreshQuickLaunchEligibleHosts()
    {
        using ::Osmium::Core::DeviceIdentity;
        using ::Osmium::Core::LocalizationService;
        using winrt::Osmium::ViewModels::ListEntry;
        if (m_exiting || !m_quickLaunchViewModel) return;

        const auto localId = DeviceIdentity::NormalizeDeviceId(m_deviceId);
        std::vector<::Osmium::Core::AccountDevice> devices;
        if (m_account && m_account->IsLoggedIn() && !m_account->IsLocked()) devices = m_account->Devices();
        std::vector<ListEntry> eligible;
        eligible.reserve(devices.size() + 1);
        std::set<std::wstring, std::less<>> seen;

        // Match the legacy Add Wizard: local only when enabled, remote hosts only when online and launch-authorized.
        // 候选主机不依赖 Remote Connect 当前选中的设备。
        if (!localId.empty() && m_identityInitialized && m_settingsModel.HostAllowQuickLaunch)
        {
            std::wstring localName = DeviceIdentity::FormatDeviceId(localId);
            const auto effectiveLocalName = m_overviewViewModel.EffectiveDeviceName();
            if (!effectiveLocalName.empty()) localName.assign(effectiveLocalName.c_str(), effectiveLocalName.size());
            for (auto const& device : devices)
            {
                if (DeviceIdentity::NormalizeDeviceId(device.deviceId) != localId) continue;
                const std::wstring_view name(device.deviceName);
                if (name.find_first_not_of(L" \t\r\n") != std::wstring_view::npos) localName.assign(name);
                break;
            }
            ListEntry host{ winrt::hstring(localId), winrt::hstring(localName + L" (" +
                LocalizationService::GetString(L"QL_ThisPcTag") + L")") };
            host.Subtitle(DeviceIdentity::FormatDeviceId(localId));
            eligible.push_back(std::move(host));
            seen.emplace(localId);
        }

        for (auto const& device : devices)
        {
            const auto id = DeviceIdentity::NormalizeDeviceId(device.deviceId);
            if (id.empty() || id == localId || !device.IsComputerDevice() || !device.online || !device.allowQuickLaunch ||
                !seen.emplace(id).second) continue;
            auto name = device.deviceName;
            if (name.find_first_not_of(L" \t\r\n") == std::wstring::npos) name = DeviceIdentity::FormatDeviceId(id);
            ListEntry host{ winrt::hstring(id), winrt::hstring(name) };
            host.Subtitle(DeviceIdentity::FormatDeviceId(id));
            eligible.push_back(std::move(host));
        }

        auto hosts = winrt::single_threaded_vector<ListEntry>(std::move(eligible));
        m_quickLaunchViewModel.ReplaceEligibleHosts(hosts.GetView());
    }

    void App::UpdateQuickLaunchPolicy()
    {
        RefreshQuickLaunchEligibleHosts();
        if (!m_quickLaunchHost) return;
        const auto user = !m_quickLaunchSigningOut && m_account && m_account->IsLoggedIn() && !m_account->IsLocked() ? m_account->UserId() : std::wstring{};
        m_quickLaunchHost->UpdatePolicy(user, std::wstring(m_deviceId), m_settingsModel.HostAllowQuickLaunch, m_settingsModel.AllowRemoteControl);
    }

    void App::HandleQuickLaunchMessage(winrt::Windows::Data::Json::JsonObject const& message)
    {
        if (!m_quickLaunchHost || m_exiting) return;
        try
        {
            UpdateQuickLaunchPolicy();
            m_quickLaunchHost->HandleMessage(message);
        }
        catch (...)
        {
        }
    }

    winrt::fire_and_forget App::ShowIncomingSessionApproval(std::wstring deviceName, std::wstring deviceId,
                                                            std::shared_ptr<std::promise<bool>> result)
    {
        auto self = get_strong();
        bool accepted = false;
        try
        {
            accepted = co_await self->m_window.ConfirmRemoteSessionAsync(L"Allow " + deviceName + L" (" + deviceId + L") to connect?");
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

    void App::PollLanPairingPrompt()
    {
        if (!m_lanRemote || m_lanPairingPromptVisible) return;
        auto prompt = m_lanRemote->TakeIncomingPairingPrompt();
        if (!prompt) return;
        m_lanPairingPromptVisible = true;
        try
        {
            ShowLanPairingPrompt(std::move(*prompt));
        }
        catch (...)
        {
            m_lanRemote->CompleteIncomingPairing(false);
            m_lanPairingPromptVisible = false;
        }
    }

    winrt::fire_and_forget App::ShowLanPairingPrompt(::Osmium::Core::LanPairingPrompt prompt)
    {
        auto self = get_strong();
        bool approved{};
        try
        {
            const std::array arguments{ prompt.PeerName, prompt.PeerAddress, prompt.Code };
            const auto message = ::Osmium::Core::LocalizationService::Format(L"Lan_PairIncomingFmt", arguments);
            auto* window = winrt::get_self<winrt::Osmium::UI::Xaml::View::Windows::implementation::MainWindow>(self->m_window);
            approved = co_await window->ConfirmLanPairingAsync(
                hstring(message), prompt.Cancellation, prompt.Expires);
        }
        catch (...)
        {
        }
        try
        {
            if (self->m_lanRemote) self->m_lanRemote->CompleteIncomingPairing(approved);
        }
        catch (...)
        {
        }
        self->m_lanPairingPromptVisible = false;
    }

    winrt::fire_and_forget App::ShowLanAccessApproval(std::wstring peerName, std::wstring peerAddress,
                                                      ::Osmium::Core::LanDeadline deadline, std::stop_token cancellation,
                                                      std::shared_ptr<std::promise<bool>> result)
    {
        if (cancellation.stop_requested() || std::chrono::steady_clock::now() >= deadline)
        {
            try
            {
                result->set_value(false);
            }
            catch (...)
            {
            }
            co_return;
        }
        auto self = get_strong();
        bool approved{};
        try
        {
            const std::array arguments{ peerName, peerAddress };
            const auto message = ::Osmium::Core::LocalizationService::Format(L"Lan_AccessPromptFmt", arguments);
            auto* window = winrt::get_self<winrt::Osmium::UI::Xaml::View::Windows::implementation::MainWindow>(self->m_window);
            approved = co_await window->ConfirmLanAccessAsync(hstring(message), cancellation, deadline);
        }
        catch (...)
        {
        }
        try
        {
            result->set_value(approved);
        }
        catch (...)
        {
        }
    }

    winrt::fire_and_forget App::ShowPortMappingApproval(std::wstring address, int port,
                                                        std::shared_ptr<std::promise<bool>> result)
    {
        auto self = get_strong();
        bool accepted = false;
        try
        {
            accepted = co_await self->m_window.ConfirmPortMappingAsync(L"Allow a remote peer to connect to " + address + L":" + std::to_wstring(port) + L" on this device?");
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

    void App::ShowErrorDialog(winrt::hstring const& message)
    {
        ShowErrorDialogAsync(std::wstring(message));
    }

    void App::ShowErrorDialog(wchar_t const* message)
    {
        ShowErrorDialogAsync(message ? std::wstring(message) : std::wstring{});
    }

    void App::ShowErrorDialog(std::wstring message)
    {
        ShowErrorDialogAsync(std::move(message));
    }

    winrt::fire_and_forget App::ShowErrorDialogAsync(std::wstring message)
    {
        auto self = get_strong();
        try
        {
            co_await self->m_window.ShowErrorAsync(message);
        }
        catch (...)
        {
        }
    }

    void App::RefreshOAuthProviders()
    {
        if (m_oauthLookupStarted) return;
        m_oauthLookupStarted = true;
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        std::thread([weak = get_weak(), dispatcher]
                    {
                        std::array<bool, 3> available{};
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const auto result = app->m_account->GetOAuthProviders();
                                if (result.ok && result.data && result.data.ValueType() == winrt::Windows::Data::Json::JsonValueType::Object)
                                {
                                    const auto value = result.data.GetObject();
                                    const auto has = [&](wchar_t const* key)
                                        {
                                            return value.HasKey(key) && value.GetNamedValue(key).ValueType() ==
                                                winrt::Windows::Data::Json::JsonValueType::Boolean && value.GetNamedBoolean(key);
                                        };
                                    available = { has(L"google"), has(L"qq"), has(L"wechat") };
                                }
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, available]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      using winrt::Microsoft::UI::Xaml::Visibility;
                                                                      app->m_accountViewModel.OAuthGoogleVisibility(available[0] ? Visibility::Visible : Visibility::Collapsed);
                                                                      app->m_accountViewModel.OAuthQqVisibility(available[1] ? Visibility::Visible : Visibility::Collapsed);
                                                                      app->m_accountViewModel.OAuthWechatVisibility(available[2] ? Visibility::Visible : Visibility::Collapsed);
                                                                  }
                                                              });
                    }).detach();
    }

    void App::ApplyAccountDeviceList(std::vector<::Osmium::Core::AccountDevice> const& devices)
    {
        using winrt::Osmium::ViewModels::RemoteDeviceEntry;
        const auto previous = m_remoteConnectViewModel.SelectedAccountDevice();
        const auto selectedId = previous ? previous.DeviceId() : winrt::hstring{};
        const auto targetId = m_remoteConnectViewModel.TargetDeviceId();
        const auto accessCode = m_remoteConnectViewModel.AccessCode();
        const auto renameName = m_remoteConnectViewModel.RenameName();
        auto entries = m_remoteConnectViewModel.AccountDevices();
        std::vector<RemoteDeviceEntry> next;
        RemoteDeviceEntry selected{ nullptr };
        next.reserve(devices.size());
        for (auto const& device : devices)
        {
            // Preserve the legacy card's detail order and show a dash when the server has no last-IP value.
            const auto status = ::Osmium::Core::LocalizationService::GetString(
                device.isBeingControlled ? L"Status_Streaming" : (device.online ? L"Status_Online" : L"Status_Offline"));
            const std::wstring_view lastIp(device.lastIp);
            const auto firstIpCharacter = lastIp.find_first_not_of(L" \t\r\n");
            const std::wstring_view ipText = firstIpCharacter == std::wstring_view::npos ? std::wstring_view{ L"-" } : lastIp;
            const auto detail = status + L" - " + device.osVersion + L" - " + std::wstring(ipText);
            const auto displayText = device.deviceName + L" - " +
                ::Osmium::Core::DeviceIdentity::FormatDeviceId(device.deviceId);
            auto entry = RemoteDeviceEntry(device.deviceId, displayText, device.deviceName, detail, device.online);
            if (previous && entry.DeviceId() == selectedId) selected = entry;
            next.push_back(std::move(entry));
        }
        m_remoteConnectViewModel.SelectedAccountDevice(nullptr);
        entries.ReplaceAll(next);
        if (selected)
        {
            m_remoteConnectViewModel.SelectedAccountDevice(selected);
            m_remoteConnectViewModel.TargetDeviceId(targetId);
            m_remoteConnectViewModel.AccessCode(accessCode);
            m_remoteConnectViewModel.RenameName(previous.Name() == renameName ? selected.Name() : renameName);
        }
        m_overviewViewModel.EffectiveDeviceName(L"");
        if (m_account && m_account->IsLoggedIn() && !m_quickLaunchSigningOut)
        {
            for (auto const& device : devices)
            {
                if (device.deviceId == std::wstring_view(m_deviceId))
                {
                    m_overviewViewModel.EffectiveDeviceName(device.deviceName);
                    break;
                }
            }
        }
        RefreshSidebarNavigation();
        RefreshPeerDetails();
        RefreshQuickLaunchEligibleHosts();
        UpdateQuickLaunchAppPresentation();
    }

    void App::RefreshSidebarNavigation()
    {
        if (!m_window || !m_remoteConnectViewModel) return;
        auto entries = m_remoteConnectViewModel.AccountDevices();
        m_window.UpdatePeerNavigation(entries.GetView(), m_deviceId);
        std::vector<hstring> visible;
        if (m_settingsModel.ShowSameAccountDevicesInSidebar && m_account && m_account->IsLoggedIn() && !m_quickLaunchSigningOut)
        {
            for (auto const& device : m_account->Devices())
            {
                const auto id = ::Osmium::Core::DeviceIdentity::NormalizeDeviceId(device.deviceId);
                if (id.empty() || id == std::wstring_view(m_deviceId) || !device.SupportsRemoteHost() ||
                    m_settingsModel.HiddenSidebarDeviceIds.contains(id)) continue;
                visible.emplace_back(device.deviceId);
            }
        }
        m_window.ApplySidebarVisibility(m_settingsModel.ShowLocalDeviceInSidebar, winrt::single_threaded_vector<hstring>(std::move(visible)).GetView());
    }

    void App::SaveSidebarPreference(hstring const& propertyName)
    {
        if (!m_identityInitialized || m_exiting) return;
        const bool peers = propertyName == L"ShowSameAccountDevicesInSidebar";
        auto& saved = peers ? m_settingsModel.ShowSameAccountDevicesInSidebar : m_settingsModel.ShowLocalDeviceInSidebar;
        const bool value = peers ? m_settingsViewModel.ShowSameAccountDevicesInSidebar() : m_settingsViewModel.ShowLocalDeviceInSidebar();
        if (saved == value) return;
        try
        {
            const ::Osmium::Core::SettingsService service(::Osmium::Core::ExecutableDirectory());
            auto preferences = service.ReadSettings();
            if (peers) preferences.ShowSameAccountDevicesInSidebar = value;
            else preferences.ShowLocalDeviceInSidebar = value;
            service.SaveSettings(preferences);
            saved = value;
            RefreshSidebarNavigation();
        }
        catch (...)
        {
            if (peers) m_settingsViewModel.ShowSameAccountDevicesInSidebar(saved);
            else m_settingsViewModel.ShowLocalDeviceInSidebar(saved);
            ShowErrorDialog(L"Could not save the sidebar preference.");
        }
    }

    std::optional<::Osmium::Core::AccountDevice> App::SelectedPeerDevice() const
    {
        if (!m_account || !m_account->IsLoggedIn() || m_quickLaunchSigningOut || !m_window) return std::nullopt;
        const auto id = m_window.SelectedPeerDeviceId();
        if (id.empty() || id == m_deviceId) return std::nullopt;
        const auto devices = m_account->Devices();
        const auto found = std::ranges::find_if(devices, [&](auto const& device)
                                                {
                                                    return device.deviceId == std::wstring_view(id);
                                                });
        if (found == devices.end()) return std::nullopt;
        return *found;
    }

    void App::RefreshPeerDetails()
    {
        auto device = SelectedPeerDevice();
        if (!device) return;
        using ::Osmium::Core::LocalizationService;
        const std::wstring controller = device->controllerUserId == m_account->UserId() && !device->controllerDeviceName.empty() ?
            device->controllerDeviceName : !device->controllerUserName.empty() ? device->controllerUserName :
            !device->controllerDeviceName.empty() ? device->controllerDeviceName : LocalizationService::GetString(L"Acc_DefaultUser");
        const std::array sessionArgs{ controller, device->hostDisplayName.empty() ? device->deviceName : device->hostDisplayName };
        const auto sessionTitle = LocalizationService::Format(L"Session_WhoControllingWhomFmt", sessionArgs);
        std::wstring lastActive = L"-";
        if (device->lastActiveAt > 0)
        {
            try
            {
                const auto time = std::chrono::sys_time<std::chrono::milliseconds>{ std::chrono::milliseconds{ device->lastActiveAt } };
                lastActive = std::format(L"{:%Y-%m-%d %H:%M:%S}", std::chrono::floor<std::chrono::seconds>(std::chrono::current_zone()->to_local(time)));
            }
            catch (...)
            {
            }
        }
        std::wstring wallpaperPath;
        try
        {
            EnsureWallpaperStore();
            wallpaperPath = m_wallpapers->GetWallpaperPath(device->deviceId).native();
        }
        catch (...)
        {
        }
        m_window.PeerDetails().SetDevice(::Osmium::Core::DeviceIdentity::FormatDeviceId(device->deviceId), device->deviceName, device->osVersion,
                                         device->lastIp, lastActive, device->online, device->isBeingControlled, sessionTitle,
                                         ::Osmium::Core::DeviceIdentity::FormatDeviceId(device->controllerDeviceId), wallpaperPath);
        RefreshPeerActions();
    }

    void App::RefreshPeerActions()
    {
        if (!m_window || m_window.SelectedPeerDeviceId().empty()) return;
        const auto device = SelectedPeerDevice();
        if (!device)
        {
            m_window.PeerDetails().SetActions(false, false, false, false, 0, L"");
            m_window.PeerDetails().SetManagementActions(false, false, false, false, false, false, false);
            m_window.PeerDetails().SetRemoteUpdateAction(false, false);
            m_window.PeerDetails().SetExtendedDisplayAction(false, false, false, L"");
            return;
        }
        const bool authorized = m_account->IsLoggedIn() && !m_account->IsLocked();
        const int cooldown = m_remoteConnectViewModel.ConnectCooldownSeconds();
        const bool computer = device->IsComputerDevice();
        const bool connect = authorized && device->SupportsRemoteHost() && device->online && device->allowRemote && m_remoteSessions &&
            cooldown == 0 && !m_remoteConnectViewModel.IsConnecting() && !m_remoteSessions->IsControllingDevice(device->deviceId);
        const bool disconnect = authorized && m_remoteSessions && device->isBeingControlled;
        const bool blacklist = disconnect && computer && !device->controllerUserId.empty() && device->controllerUserId != m_account->UserId();
        std::wstring duration;
        if (device->isBeingControlled && device->sessionStartedAt > 0)
        {
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
            const auto seconds = std::max<int64_t>(0, (now - device->sessionStartedAt) / 1000);
            duration = seconds >= 3600 ? std::format(L"{:02}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60) :
                std::format(L"{:02}:{:02}", seconds / 60, seconds % 60);
        }
        auto page = m_window.PeerDetails();
        const auto displays = m_remoteSessions ? m_remoteSessions->ActiveExtendedDisplays() :
            std::vector<::Osmium::Core::ActiveExtendedDisplay>{};
        const auto normalizedDeviceId = ::Osmium::Core::DeviceIdentity::NormalizeDeviceId(device->deviceId);
        const auto active = std::ranges::find_if(displays, [&](::Osmium::Core::ActiveExtendedDisplay const& display)
                                                 {
                                                     return ::Osmium::Core::DeviceIdentity::NormalizeDeviceId(display.DeviceId) == normalizedDeviceId;
                                                 });
        const bool extendedDisplayActive = active != displays.end();
        std::wstring displayStatus;
        if (extendedDisplayActive)
        {
            using ::Osmium::Core::LocalizationService;
            const std::array dimensions{ std::to_wstring(active->Width), std::to_wstring(active->Height),
                std::to_wstring(active->RefreshRate) };
            const std::array output{ active->OutputName };
            displayStatus = LocalizationService::Format(L"ExtDisplay_ActiveBannerTitleFmt", dimensions) + L"\n" +
                LocalizationService::Format(L"ExtDisplay_ActiveBannerDescFmt", output);
        }
        const bool extendedDisplayVisible = m_engine && ::Osmium::Core::SupportsVirtualDisplay() &&
            ::Osmium::Core::RemoteSessionCoordinator::SupportsExtendedDisplayTarget(*device);
        page.SetExtendedDisplayAction(extendedDisplayVisible, extendedDisplayActive ||
                                      (authorized && device->online && m_remoteSessions && !m_extendedDisplayBusy), extendedDisplayActive, displayStatus);
        page.SetActions(computer, connect, disconnect, blacklist, cooldown, duration);
        page.SetRemoteUpdateAction(authorized && device->online && device->supportsRemoteUpdate,
                                   !m_peerRemoteUpdateBusy && !m_peerManagementBusy);
        const bool canManage = authorized && !m_peerRemoteUpdateBusy && !m_peerManagementBusy && (!m_remoteSessions || !m_remoteSessions->IsHostStreaming());
        const bool power = computer && device->allowRemotePower;
        const bool profileComplete = m_account->IsProfileComplete();
        const bool canPower = power && canManage && profileComplete;
        const bool hasMacs = !device->wolMacs.empty();
        page.SetManagementActions(canManage, power && !device->online, power && device->online,
                                  canPower && !device->online && hasMacs, canPower && device->online, profileComplete, hasMacs);
    }

    void App::HandlePeerAction(hstring const& action)
    {
        const auto device = SelectedPeerDevice();
        if (!device) return;
        if (action == L"CopyId")
        {
            if (!::Osmium::Core::ClipboardService::WriteText(::Osmium::Core::DeviceIdentity::FormatDeviceId(device->deviceId)))
                ShowErrorDialog(L"Could not copy the device ID.");
        }
        else if (action == L"Refresh") RefreshAccountDevices();
        else if (action == L"ManageDevices") m_window.NavigateTo(L"Account");
        else if (action == L"FileTransfer" && device->IsComputerDevice()) OpenPeerFileWorkspace(device->deviceId, device->deviceName);
        else if (action == L"Rename" || action == L"Wake" || action == L"Restart" || action == L"Shutdown") RunPeerManagement(action);
        else if (action == L"RemoteUpdate") RequestPeerRemoteUpdate();
        else if (action == L"InviteExtendedDisplay") InviteExtendedDisplay(*device);
        else if (action == L"DisconnectExtendedDisplay" && m_remoteSessions)
        {
            const auto displays = m_remoteSessions->ActiveExtendedDisplays();
            const auto normalizedDeviceId = ::Osmium::Core::DeviceIdentity::NormalizeDeviceId(device->deviceId);
            const auto active = std::ranges::find_if(displays, [&](::Osmium::Core::ActiveExtendedDisplay const& display)
                                                     {
                                                         return ::Osmium::Core::DeviceIdentity::NormalizeDeviceId(display.DeviceId) == normalizedDeviceId;
                                                     });
            if (active != displays.end()) m_remoteSessions->DisconnectExtendedDisplay(active->SessionId);
            RefreshExtendedDisplays();
            RefreshPeerActions();
        }
        else if (action == L"Connect" || action == L"ViewOnly")
        {
            RefreshConnectCooldown();
            if (!m_account->IsLoggedIn() || m_account->IsLocked() || !device->SupportsRemoteHost() || !device->online || !device->allowRemote ||
                !m_remoteSessions || m_remoteConnectViewModel.IsConnecting() || m_remoteConnectViewModel.ConnectCooldownSeconds() > 0 ||
                m_remoteSessions->IsControllingDevice(device->deviceId)) return;
            m_remoteConnectViewModel.TargetDeviceId(device->deviceId);
            m_remoteConnectViewModel.AccessCode(L"");
            m_remoteConnectViewModel.ViewOnly(action == L"ViewOnly");
            m_remoteConnectViewModel.RelayOnly(false);
            m_window.NavigateTo(L"RemoteConnect");
            ConnectSelectedDevice(true);
        }
        else if (action == L"Disconnect" || action == L"Blacklist")
        {
            if (!m_remoteSessions || !device->isBeingControlled || m_account->IsLocked()) return;
            if (action == L"Blacklist" && (!device->IsComputerDevice() || device->controllerUserId.empty() || device->controllerUserId == m_account->UserId())) return;
            const bool sent = action == L"Disconnect" ? m_remoteSessions->ForceDisconnectAccountDevice(device->deviceId) :
                m_remoteSessions->BlacklistControllerOnDevice(device->deviceId);
            if (!sent) ShowErrorDialog(L"Could not send the device request.");
            else RefreshAccountDevices();
        }
    }

    winrt::fire_and_forget App::SubmitDeviceRename(
        hstring deviceId, hstring name, std::wstring userId, bool local,
        Microsoft::UI::Xaml::Controls::ContentDialogButtonClickEventArgs args,
        winrt::Osmium::ViewModels::DeviceRenameDialogViewModel viewModel)
    {
        auto lifetime = get_strong();
        auto deferral = args.GetDeferral();
        args.Cancel(true);
        const winrt::apartment_context uiThread;
        bool ok = false;
        int code = ::Osmium::Core::OsmiumErrorCode::AccountAuthRequired;
        const auto current = [&]
            {
                return !m_exiting && !m_quickLaunchSigningOut && m_account && m_account->IsLoggedIn() &&
                    !m_account->IsLocked() && m_account->UserId() == userId &&
                    (!m_remoteSessions || !m_remoteSessions->HasActiveSessions()) && !::Osmium::Core::IsServiceHostStreaming() &&
                    (local ? m_deviceId == deviceId : m_window.SelectedPeerDeviceId() == deviceId);
            };
        if (current())
        {
            co_await winrt::resume_background();
            try
            {
                const WorkerApartment apartment;
                const auto result = m_account->RenameDevice(deviceId, name);
                ok = result.ok;
                code = result.code;
            }
            catch (...)
            {
                code = ::Osmium::Core::OsmiumErrorCode::NetworkError;
            }
            co_await uiThread;
        }
        try
        {
            ok = ok && current();
            args.Cancel(!ok);
            if (!ok)
            {
                viewModel.ErrorText(AccountError(
                    code == 0 ? ::Osmium::Core::OsmiumErrorCode::AccountAuthRequired : code,
                    ::Osmium::Core::LocalizationService::GetString(L"Set_DeviceRenameTitle") + L": "));
            }
        }
        catch (...)
        {
        }
        deferral.Complete();
    }

    winrt::fire_and_forget App::RunPeerManagement(hstring action)
    {
        auto lifetime = get_strong();
        const auto device = SelectedPeerDevice();
        if (!device || m_peerRemoteUpdateBusy || m_peerManagementBusy || !m_account->IsLoggedIn() || m_account->IsLocked() ||
            (m_remoteSessions && m_remoteSessions->IsHostStreaming())) co_return;
        using namespace Microsoft::UI::Xaml;
        using namespace Microsoft::UI::Xaml::Controls;
        using ::Osmium::Core::LocalizationService;
        auto page = m_window.PeerDetails();
        auto root = page.XamlRoot();
        if (!root) co_return;

        const bool rename = action == L"Rename";
        const bool wake = action == L"Wake";
        if (!rename && (!device->IsComputerDevice() || !device->allowRemotePower || !m_account->IsProfileComplete() ||
                        (wake ? device->online || device->wolMacs.empty() : !device->online))) co_return;

        m_peerManagementBusy = true;
        struct ResetBusy
        {
            bool& busy;
            ~ResetBusy()
            {
                busy = false;
            }
        } resetBusy{ m_peerManagementBusy };

        const auto id = hstring(device->deviceId);
        const auto name = device->deviceName.empty() ? ::Osmium::Core::DeviceIdentity::FormatDeviceId(device->deviceId) : device->deviceName;
        const winrt::apartment_context uiThread;
        auto showMessage = [root, page](std::wstring_view title, std::wstring_view message) -> ContentDialog
            {
                ContentDialog dialog;
                dialog.XamlRoot(root);
                dialog.RequestedTheme(page.ActualTheme());
                dialog.Title(box_value(hstring{ title }));
                dialog.Content(box_value(hstring{ message }));
                dialog.ContentTemplate(Application::Current().Resources().Lookup(
                    box_value(L"OsmiumDialogMessageMax420Template")).as<DataTemplate>());
                dialog.CloseButtonText(LocalizationService::GetString(L"Assist_OkBtn"));
                dialog.DefaultButton(ContentDialogButton::Close);
                return dialog;
            };

        try
        {
            RefreshPeerActions();
            if (rename)
            {
                const auto originalName = device->rawDeviceName.empty() ? device->deviceName : device->rawDeviceName;
                const std::array hintArgs{ originalName };
                winrt::Osmium::ViewModels::DeviceRenameDialogViewModel viewModel(
                    hstring(originalName), hstring(device->customName),
                    hstring(LocalizationService::Format(L"Set_DeviceRenameHintFmt", hintArgs)));
                ContentDialog dialog;
                dialog.XamlRoot(root);
                dialog.RequestedTheme(page.ActualTheme());
                dialog.Title(box_value(hstring(LocalizationService::GetString(L"Set_DeviceRenameTitle"))));
                dialog.Content(viewModel);
                dialog.ContentTemplate(Application::Current().Resources().Lookup(
                    box_value(L"DeviceRenameDialogContentTemplate")).as<DataTemplate>());
                dialog.PrimaryButtonText(LocalizationService::GetString(L"Acc_SaveBtn"));
                if (!device->customName.empty()) dialog.SecondaryButtonText(LocalizationService::GetString(L"Set_DeviceClearRenameBtn"));
                dialog.CloseButtonText(LocalizationService::GetString(L"Dialog_Cancel"));
                dialog.DefaultButton(ContentDialogButton::Primary);
                const auto renameUser = m_account->UserId();
                dialog.PrimaryButtonClick([weak = get_weak(), id, viewModel, renameUser](ContentDialog const&, ContentDialogButtonClickEventArgs const& args)
                                          {
                                              if (auto app = weak.get()) app->SubmitDeviceRename(id, viewModel.CustomName(), renameUser, false, args, viewModel);
                                              else args.Cancel(true);
                                          });
                dialog.SecondaryButtonClick([weak = get_weak(), id, viewModel, renameUser](ContentDialog const&, ContentDialogButtonClickEventArgs const& args)
                                            {
                                                if (auto app = weak.get()) app->SubmitDeviceRename(id, L"", renameUser, false, args, viewModel);
                                                else args.Cancel(true);
                                            });
                const auto result = co_await dialog.ShowAsync();
                if (result != ContentDialogResult::None && !m_exiting) RefreshAccountDevices();
                co_return;
            }

            const bool restart = action == L"Restart";
            if (!wake)
            {
                const std::array args{ name };
                auto confirmation = showMessage(
                    LocalizationService::GetString(restart ? L"Power_ConfirmRestartTitle" : L"Power_ConfirmShutdownTitle"),
                    LocalizationService::Format(restart ? L"Power_ConfirmRestartBodyFmt" : L"Power_ConfirmShutdownBodyFmt", args));
                confirmation.PrimaryButtonText(LocalizationService::GetString(restart ? L"Power_ActionRestart" : L"Power_ActionShutdown"));
                confirmation.CloseButtonText(LocalizationService::GetString(L"Dialog_Cancel"));
                if (co_await confirmation.ShowAsync() != ContentDialogResult::Primary) co_return;
            }
            const auto current = SelectedPeerDevice();
            if (m_exiting || !current || current->deviceId != device->deviceId || !m_account->IsLoggedIn() || m_account->IsLocked() ||
                !m_account->IsProfileComplete() || !current->allowRemotePower ||
                (m_remoteSessions && m_remoteSessions->IsHostStreaming()) ||
                (wake ? current->online || current->wolMacs.empty() : !current->online)) co_return;

            ::Osmium::Core::RemotePowerResult result{};
            result.errorCode = ::Osmium::Core::OsmiumErrorCode::NetworkError;
            co_await winrt::resume_background();
            try
            {
                const WorkerApartment apartment;
                result = m_account->SendRemotePower(id, wake ? L"wake" : restart ? L"restart" : L"shutdown");
            }
            catch (...)
            {
            }
            co_await uiThread;
            if (m_exiting) co_return;
            std::wstring message;
            if (!result.ok)
            {
                using Error = ::Osmium::Core::OsmiumErrorCode;
                switch (result.errorCode)
                {
                    case Error::DeviceOffline: message = LocalizationService::GetString(L"Power_ErrDeviceOffline"); break;
                    case Error::SelfConnect: message = LocalizationService::GetString(L"Power_ErrSelfTarget"); break;
                    case Error::PowerDisabled: message = LocalizationService::GetString(L"Power_ErrDisabled"); break;
                    case Error::PowerUnsupported: message = LocalizationService::GetString(L"Power_ErrUnsupported"); break;
                    case Error::PowerCooldown: message = LocalizationService::GetString(L"Power_ErrCooldown"); break;
                    default: message = AccountError(result.errorCode, LocalizationService::GetString(L"Power_DockLabel") + L": "); break;
                }
            }
            else if (wake)
            {
                if (result.alreadyOnline)
                {
                    const std::array args{ name };
                    message = LocalizationService::Format(L"Power_WakeAlreadyOnlineFmt", args);
                }
                else if (result.relayedCount > 0)
                {
                    const std::array args{ name, std::to_wstring(result.relayedCount) };
                    message = LocalizationService::Format(L"Power_WakeSentWithRelayFmt", args);
                }
                else
                {
                    const std::array args{ name };
                    message = LocalizationService::Format(L"Power_WakeSentLanOnlyFmt", args);
                }
            }
            else
            {
                const std::array args{ name, std::to_wstring(std::max(1, result.delaySeconds)) };
                message = LocalizationService::Format(restart ? L"Power_RestartSentFmt" : L"Power_ShutdownSentFmt", args);
            }
            auto resultDialog = showMessage(LocalizationService::GetString(L"Power_DockLabel"), message);
            co_await resultDialog.ShowAsync();
            if (!m_exiting) RefreshAccountDevices();
        }
        catch (winrt::hresult_error const& error)
        {
            if (!m_exiting && m_window.SelectedPeerDeviceId() == id) page.SetStatus(error.message());
        }
        catch (std::exception const& error)
        {
            if (!m_exiting && m_window.SelectedPeerDeviceId() == id) page.SetStatus(winrt::to_hstring(error.what()));
        }
        catch (...)
        {
            if (!m_exiting && m_window.SelectedPeerDeviceId() == id) page.SetStatus(LocalizationService::GetString(L"Power_DockLabel"));
        }
    }

    winrt::fire_and_forget App::RequestPeerRemoteUpdate()
    {
        auto lifetime = get_strong();
        const auto device = SelectedPeerDevice();
        if (!device || !device->online || !device->supportsRemoteUpdate || m_peerRemoteUpdateBusy ||
            m_peerManagementBusy || !m_account->IsLoggedIn() || m_account->IsLocked()) co_return;

        using namespace Microsoft::UI::Xaml;
        using namespace Microsoft::UI::Xaml::Controls;
        using ::Osmium::Core::LocalizationService;
        auto page = m_window.PeerDetails();
        const auto root = page.XamlRoot();
        if (!root) co_return;
        const auto id = hstring(device->deviceId);
        const auto userId = m_account->UserId();

        m_peerRemoteUpdateBusy = true;
        struct ResetBusy
        {
            bool& busy;
            ~ResetBusy()
            {
                busy = false;
            }
        } resetBusy{ m_peerRemoteUpdateBusy };

        const auto isCurrent = [&]
            {
                return !m_exiting && !m_quickLaunchSigningOut && m_account->IsLoggedIn() && !m_account->IsLocked() &&
                    m_account->UserId() == userId && m_window.SelectedPeerDeviceId() == id && page.XamlRoot() == root;
            };
        const auto createDialog = [&](std::wstring_view message)
            {
                ContentDialog dialog;
                dialog.XamlRoot(root);
                dialog.RequestedTheme(page.ActualTheme());
                dialog.Title(box_value(hstring(LocalizationService::GetString(L"Peer_RemoteUpdate"))));
                dialog.Content(box_value(hstring{ message }));
                dialog.ContentTemplate(Application::Current().Resources().Lookup(
                    box_value(L"OsmiumDialogMessageMax400Template")).as<DataTemplate>());
                dialog.CloseButtonText(LocalizationService::GetString(L"Assist_OkBtn"));
                dialog.DefaultButton(ContentDialogButton::Close);
                return dialog;
            };

        try
        {
            RefreshPeerActions();
            const std::array args{ device->deviceName };
            auto confirm = createDialog(LocalizationService::Format(L"Peer_RemoteUpdateConfirm", args));
            confirm.PrimaryButtonText(LocalizationService::GetString(L"Peer_RemoteUpdate"));
            confirm.CloseButtonText(LocalizationService::GetString(L"Dialog_Cancel"));
            if (co_await confirm.ShowAsync() != ContentDialogResult::Primary || !isCurrent()) co_return;
            const auto current = SelectedPeerDevice();
            if (!current || !current->online || !current->supportsRemoteUpdate) co_return;

            const winrt::apartment_context uiThread;
            std::wstring status;
            unsigned httpStatus{};
            co_await winrt::resume_background();
            try
            {
                const WorkerApartment apartment;
                const auto result = m_account->RequestDeviceUpdate(id);
                httpStatus = result.httpStatusCode;
                if (result.ok && result.data && result.data.ValueType() == Windows::Data::Json::JsonValueType::Object)
                    status = result.data.GetObject().GetNamedString(L"status", L"");
            }
            catch (...)
            {
            }
            co_await uiThread;
            if (!isCurrent()) co_return;

            const auto key =
                status == L"started" ? L"Peer_RemoteUpdateStarted" :
                status == L"current" ? L"Peer_RemoteUpdateCurrent" :
                status == L"busy" ? L"Peer_RemoteUpdateBusy" :
                status == L"unavailable" ? L"Peer_RemoteUpdateUnavailable" :
                status == L"unconfirmed" || httpStatus == 0 ? L"Peer_RemoteUpdateUnconfirmed" : L"Peer_RemoteUpdateFailed";
            co_await createDialog(LocalizationService::GetString(key)).ShowAsync();
        }
        catch (...)
        {
            if (isCurrent()) page.SetStatus(LocalizationService::GetString(L"Peer_RemoteUpdateFailed"));
        }
    }

    void App::HandleAccountDeviceSync(winrt::Windows::Data::Json::JsonObject const& message)
    {
        if (m_exiting || m_quickLaunchSigningOut || !m_account || !m_account->IsLoggedIn()) return;
        if (m_account->ApplyDeviceSync(message))
        {
            ++m_deviceListRevision;
            ApplyAccountDeviceList(m_account->Devices());
        }
    }

    void App::RefreshAccountDevices()
    {
        try
        {
            InitializeAccount();
        }
        catch (winrt::hresult_error const& error)
        {
            m_accountViewModel.AccountStatus(error.message());
            return;
        }
        if (m_quickLaunchSigningOut || !m_account->IsLoggedIn()) return;
        const auto revision = ++m_deviceListRevision;
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountStatus(L"Loading account devices…");
        if (!m_window.SelectedPeerDeviceId().empty()) m_window.PeerDetails().SetStatus(L"Loading account devices…");
        std::thread([weak = get_weak(), dispatcher, revision]
                    {
                        int errorCode = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const WorkerApartment apartment;
                                errorCode = app->m_account->RefreshDevices().code;
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, revision, errorCode]
                                                              {
                                                                  if (auto app = weak.get(); app && !app->m_exiting && !app->m_quickLaunchSigningOut &&
                                                                      app->m_account->IsLoggedIn() && app->m_deviceListRevision == revision)
                                                                  {
                                                                      if (errorCode == 0)
                                                                      {
                                                                          const auto devices = app->m_account->Devices();
                                                                          app->ApplyAccountDeviceList(devices);
                                                                          app->m_remoteConnectViewModel.Status(L"Loaded " + std::to_wstring(devices.size()) + L" account devices");
                                                                      }
                                                                      else app->m_remoteConnectViewModel.Status(L"Could not load devices (" + std::to_wstring(errorCode) + L")");
                                                                      if (!app->m_window.SelectedPeerDeviceId().empty()) app->m_window.PeerDetails().SetStatus(errorCode == 0 ? hstring{} : hstring(L"Could not load devices (" + std::to_wstring(errorCode) + L")"));
                                                                  }
                                                              });
                    }).detach();
    }

    void App::UpdateAccountProfile()
    {
        const std::wstring username(m_accountViewModel.AccountUsername());
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountStatus(L"Updating account profile…");
        std::thread([weak = get_weak(), dispatcher, username]
                    {
                        bool ok = false;
                        int code = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const auto result = app->m_account->UpdateUsername(username);
                                ok = result.ok;
                                code = result.code;
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, ok, code]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      app->m_accountViewModel.AccountStatus(ok ? L"Account profile updated" :
                                                                                                            L"Profile update failed (" + std::to_wstring(code) + L")");
                                                                      if (ok) app->m_accountViewModel.AccountUsername(app->m_account->Username());
                                                                  }
                                                              });
                    }).detach();
    }

    void App::SendRemotePower(std::wstring const& action)
    {
        if (m_selectedAccountDevice.empty())
        {
            m_accountViewModel.AccountStatus(L"Select a device first.");
            return;
        }
        const auto deviceId = std::wstring(m_selectedAccountDevice);
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountStatus(L"Sending " + action + L" request…");
        std::thread([weak = get_weak(), dispatcher, deviceId, action]
                    {
                        ::Osmium::Core::RemotePowerResult result{};
                        if (auto app = weak.get())
                        {
                            try
                            {
                                result = app->m_account->SendRemotePower(deviceId, action);
                            }
                            catch (...)
                            {
                                result.errorCode = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, action, result]
                                                              {
                                                                  if (auto app = weak.get())
                                                                      app->m_accountViewModel.AccountStatus(result.ok ? L"Power request accepted · local WoL packets " +
                                                                                                            std::to_wstring(result.localPacketsSent) : L"Power request failed (" +
                                                                                                            std::to_wstring(result.errorCode) + L")");
                                                              });
                    }).detach();
    }

    void App::RefreshQuickLaunchPageState()
    {
        if (!m_quickLaunchViewModel || m_exiting) return;
        m_quickLaunchPageSyncing = true;
        const bool signedIn = m_account && m_account->IsLoggedIn() && !m_account->IsLocked() && !m_quickLaunchSigningOut;
        const bool hostBusy = (m_remoteSessions && m_remoteSessions->HasActiveHostPipeline()) || ::Osmium::Core::IsServiceHostStreaming();
        m_quickLaunchViewModel.UpdatePageState(signedIn, m_quickLaunchAppsLoading || m_quickLaunchDeleting,
                                               m_settingsModel.HostAllowQuickLaunch, m_identityInitialized && !hostBusy);
        m_quickLaunchPageSyncing = false;
    }

    void App::SaveQuickLaunchHostPolicy()
    {
        if (m_quickLaunchPageSyncing || m_exiting || !m_identityInitialized) return;
        if ((m_remoteSessions && m_remoteSessions->HasActiveHostPipeline()) || ::Osmium::Core::IsServiceHostStreaming())
        {
            RefreshQuickLaunchPageState();
            return;
        }
        const auto enabled = m_quickLaunchViewModel.AllowLocalQuickLaunch();
        if (enabled == m_settingsModel.HostAllowQuickLaunch) return;
        try
        {
            const ::Osmium::Core::SettingsService service(::Osmium::Core::ExecutableDirectory());
            auto preferences = service.ReadSettings();
            preferences.HostAllowQuickLaunch = enabled;
            service.SaveSettings(preferences);
            m_settingsModel.HostAllowQuickLaunch = enabled;
            m_settingsViewModel.HostAllowQuickLaunch(enabled);
            UpdateQuickLaunchAppPresentation();
            if (m_remoteSessions) m_remoteSessions->UpdateProfile(service.ReadLocalProfile());
            if (m_remoteSessions) m_remoteSessions->UpdateSettings(m_settingsModel);
            UpdateQuickLaunchPolicy();
            if (m_signaling && m_signaling->IsConnected())
            {
                const auto profile = service.ReadLocalProfile();
                const auto power = ::Osmium::Core::CollectLocalPowerProfile(profile.hostAllowRemotePower);
                m_signaling->UpdateStatus(profile.allowRemoteControl, m_settingsModel.AllowStandaloneFiles(profile.allowRemoteControl),
                                          power.allowRemotePower, profile.hostAllowQuickLaunch,
                                          profile.deviceName, power.macAddresses, power.broadcastAddresses, power.wolReady);
            }
        }
        catch (...)
        {
            ShowErrorDialog(::Osmium::Core::LocalizationService::GetString(L"QL_ErrGeneric"));
        }
        RefreshQuickLaunchPageState();
    }

    void App::RefreshQuickLaunchApps()
    {
        using ::Osmium::Core::LocalizationService;
        using winrt::Osmium::ViewModels::QuickLaunchEntry;
        if (m_exiting || !m_account || !m_account->IsLoggedIn() || m_account->IsLocked() || m_quickLaunchSigningOut)
        {
            ++m_quickLaunchAppsRevision;
            m_quickLaunchAppsLoading = false;
            if (m_quickLaunchViewModel.IsAddWizardOpen()) m_quickLaunchViewModel.IsAddWizardOpen(false);
            m_quickLaunchAppData.clear();
            m_quickLaunchViewModel.ReplaceSavedApps(winrt::single_threaded_vector<QuickLaunchEntry>().GetView());
            RefreshQuickLaunchPageState();
            return;
        }
        const auto user = m_account->UserId();
        const auto revision = ++m_quickLaunchAppsRevision;
        m_quickLaunchAppsLoading = true;
        RefreshQuickLaunchPageState();
        m_quickLaunchViewModel.SavedStatus(L"");
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        std::thread([weak = get_weak(), dispatcher, user, revision]
                    {
                        std::vector<::Osmium::Core::QuickLaunchAppDto> apps;
                        bool ok{};
                        int code{ ::Osmium::Core::OsmiumErrorCode::NetworkError };
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const WorkerApartment apartment;
                                const auto result = app->m_account->GetQuickLaunchApps();
                                code = result.code;
                                if (result.ok && result.data && result.data.ValueType() == winrt::Windows::Data::Json::JsonValueType::Object)
                                {
                                    const auto data = result.data.GetObject();
                                    if (data.HasKey(L"apps")) for (auto const& value : data.GetNamedArray(L"apps"))
                                    {
                                        if (value.ValueType() != winrt::Windows::Data::Json::JsonValueType::Object) continue;
                                        const auto item = value.GetObject();
                                        ::Osmium::Core::QuickLaunchAppDto entry;
                                        entry.Id = item.GetNamedString(L"id", L"");
                                        entry.DeviceId = item.GetNamedString(L"device_id", L"");
                                        entry.DeviceName = item.GetNamedString(L"device_name", L"");
                                        entry.DeviceCached = item.GetNamedBoolean(L"device_cached", false);
                                        entry.DeviceOnline = item.GetNamedBoolean(L"device_online", false);
                                        entry.AllowRemote = item.GetNamedBoolean(L"allow_remote", false);
                                        entry.AllowQuickLaunch = item.GetNamedBoolean(L"allow_quick_launch", false);
                                        entry.Name = item.GetNamedString(L"name", L"");
                                        entry.ExePath = item.GetNamedString(L"exe_path", L"");
                                        if (item.HasKey(L"icon_data") && item.GetNamedValue(L"icon_data").ValueType() == winrt::Windows::Data::Json::JsonValueType::String)
                                            entry.IconData = std::wstring(item.GetNamedString(L"icon_data", L""));
                                        if (!entry.Id.empty() && !entry.DeviceId.empty()) apps.push_back(std::move(entry));
                                    }
                                    ok = true;
                                }
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, apps = std::move(apps), user, revision, code, ok]
                                                              {
                                                                  if (auto app = weak.get(); app && !app->m_exiting && revision == app->m_quickLaunchAppsRevision)
                                                                  {
                                                                      app->m_quickLaunchAppsLoading = false;
                                                                      if (!app->m_account->IsLoggedIn() || app->m_account->IsLocked() || app->m_quickLaunchSigningOut || app->m_account->UserId() != user)
                                                                      {
                                                                          app->m_quickLaunchViewModel.ReplaceSavedApps(winrt::single_threaded_vector<QuickLaunchEntry>().GetView());
                                                                      }
                                                                      else if (ok)
                                                                      {
                                                                          app->m_quickLaunchAppData = std::move(apps);
                                                                          app->UpdateQuickLaunchAppPresentation();
                                                                          app->m_quickLaunchViewModel.SavedStatus(L"");
                                                                      }
                                                                      else app->m_quickLaunchViewModel.SavedStatus(app->AccountError(code, LocalizationService::GetString(L"QL_ErrGeneric") + L" "));
                                                                      app->RefreshQuickLaunchPageState();
                                                                  }
                                                              });
                    }).detach();
    }

    void App::UpdateQuickLaunchAppPresentation()
    {
        using ::Osmium::Core::LocalizationService;
        using winrt::Osmium::ViewModels::QuickLaunchEntry;

        if (m_exiting || !m_quickLaunchViewModel) return;
        if (!m_account || !m_account->IsLoggedIn() || m_account->IsLocked() || m_quickLaunchSigningOut)
        {
            m_quickLaunchAppData.clear();
            m_quickLaunchViewModel.ReplaceSavedApps(winrt::single_threaded_vector<QuickLaunchEntry>().GetView());
            return;
        }

        std::vector<QuickLaunchEntry> rows;
        rows.reserve(m_quickLaunchAppData.size());
        const auto devices = m_account && m_account->IsLoggedIn() ? m_account->Devices() : std::vector<::Osmium::Core::AccountDevice>{};
        const bool hasDeviceSnapshot = !devices.empty();

        for (auto const& app : m_quickLaunchAppData)
        {
            const auto deviceId = ::Osmium::Core::DeviceIdentity::NormalizeDeviceId(app.DeviceId);
            if (app.Id.empty() || deviceId.empty()) continue;

            const bool isLocal = deviceId == std::wstring_view(m_deviceId);
            const auto device = std::ranges::find_if(devices, [&](auto const& value)
                                                     {
                                                         return ::Osmium::Core::DeviceIdentity::NormalizeDeviceId(value.deviceId) == deviceId;
                                                     });
            bool isCached = app.DeviceCached;
            bool online = app.DeviceOnline;
            bool allowRemote = app.AllowRemote;
            bool allowQuickLaunch = app.AllowQuickLaunch;
            bool busy{};

            if (isLocal)
            {
                isCached = true;
                online = true;
                allowQuickLaunch = m_settingsModel.HostAllowQuickLaunch;
                allowRemote = m_remoteSessions ? m_remoteSessions->EffectiveAllowRemoteControl() : m_settingsModel.AllowRemoteControl;
                busy = (m_remoteSessions && m_remoteSessions->IsHostStreaming()) || ::Osmium::Core::IsServiceHostStreaming();
            }
            else if (device != devices.end())
            {
                isCached = true;
                online = device->online;
                allowRemote = device->allowRemote;
                allowQuickLaunch = device->allowQuickLaunch;
                busy = device->isBeingControlled;
            }
            else if (hasDeviceSnapshot)
            {
                // Once an account snapshot exists, an absent peer is no longer trusted as a cached, launchable host.
                // 已有设备快照却找不到设备时，按旧逻辑视为缓存失效，不能沿用 API 中的过期在线状态。
                isCached = false;
                online = false;
                allowRemote = false;
                allowQuickLaunch = false;
            }

            std::wstring label = app.DeviceName;
            if (isLocal)
            {
                const auto localName = m_overviewViewModel.EffectiveDeviceName();
                if (!localName.empty()) label.assign(localName.c_str(), localName.size());
            }
            else if (device != devices.end() && !device->deviceName.empty()) label = device->deviceName;
            if (label.empty()) label = deviceId;
            const auto deviceLabel = isLocal
                ? label + L" (" + LocalizationService::GetString(L"QL_ThisPcTag") + L")" : label;

            QuickLaunchEntry row(app.Id, deviceId, app.Name, app.ExePath, deviceLabel + L" · " + app.Name, false);
            row.DeviceLabel(deviceLabel);
            if (app.IconData) row.IconData(*app.IconData);
            row.SetDeviceStatus(isLocal, isCached, online, allowQuickLaunch, allowRemote, busy);
            rows.push_back(std::move(row));
        }

        m_quickLaunchViewModel.ReplaceSavedApps(winrt::single_threaded_vector<QuickLaunchEntry>(std::move(rows)).GetView());
    }

    void App::AddQuickLaunchApp()
    {
        if (m_quickLaunchViewModel.IsWorking() || !m_account || !m_account->IsLoggedIn() || m_account->IsLocked() || m_quickLaunchSigningOut)
        {
            m_quickLaunchViewModel.SavedStatus(::Osmium::Core::LocalizationService::GetString(L"QL_LoggedOutTitle"));
            return;
        }
        auto deviceId = QuickLaunchTarget();
        const auto name = std::wstring(m_quickLaunchViewModel.AppName());
        const auto path = std::wstring(m_quickLaunchViewModel.Path());
        if (deviceId != m_validatedQuickLaunchTarget || path != m_validatedQuickLaunchPath || path.empty())
        {
            m_quickLaunchViewModel.SavedStatus(L"Validate this executable on the target device before saving.");
            return;
        }
        const auto icon = m_validatedQuickLaunchIcon;
        if (deviceId.empty() || name.empty() || path.empty())
        {
            m_quickLaunchViewModel.SavedStatus(L"Enter a device ID, app name, and executable path.");
            return;
        }
        try
        {
            InitializeAccount();
        }
        catch (...)
        {
            m_quickLaunchViewModel.SavedStatus(L"Could not initialize the account service."); return;
        }
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        const auto user = m_account->UserId();
        m_quickLaunchViewModel.IsSaving(true);
        m_quickLaunchViewModel.SavedStatus(L"Saving quick-launch app…");
        std::thread([weak = get_weak(), dispatcher, deviceId, name, path, icon, user]
                    {
                        bool ok{};
                        int code{ ::Osmium::Core::OsmiumErrorCode::NetworkError };
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const auto result = app->m_account->AddQuickLaunchApp(deviceId, name, path, icon.empty() ? std::nullopt : std::optional<std::wstring_view>(icon));
                                ok = result.ok;
                                code = result.code;
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, ok, code, user]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      app->m_quickLaunchViewModel.IsSaving(false);
                                                                      if (!app->m_account || !app->m_account->IsLoggedIn() || app->m_account->IsLocked() ||
                                                                          app->m_quickLaunchSigningOut || app->m_account->UserId() != user) return;
                                                                      app->m_quickLaunchViewModel.SavedStatus(ok ? L"Quick-launch app saved." : L"Could not save app (" + std::to_wstring(code) + L")");
                                                                      if (ok)
                                                                      {
                                                                          app->m_quickLaunchViewModel.IsAddWizardOpen(false);
                                                                          app->RefreshQuickLaunchApps();
                                                                      }
                                                                  }
                                                              });
                    }).detach();
    }

    winrt::fire_and_forget App::DeleteQuickLaunchApp()
    {
        auto lifetime = get_strong();
        if (m_exiting || m_quickLaunchDeleting || !m_account || !m_account->IsLoggedIn() || m_account->IsLocked() || m_quickLaunchSigningOut) co_return;
        const auto item = m_quickLaunchViewModel.SelectedApp();
        if (!item) co_return;
        using namespace Microsoft::UI::Xaml;
        using namespace Microsoft::UI::Xaml::Controls;
        using ::Osmium::Core::LocalizationService;
        const auto id = std::wstring(item.Id());
        const auto user = m_account->UserId();
        const auto root = m_window.Content().as<FrameworkElement>().XamlRoot();
        if (!root) co_return;
        m_quickLaunchDeleting = true;
        RefreshQuickLaunchPageState();
        try
        {
            ContentDialog dialog;
            dialog.XamlRoot(root);
            dialog.RequestedTheme(m_window.Content().as<FrameworkElement>().ActualTheme());
            dialog.Title(box_value(hstring(LocalizationService::GetString(L"QL_DeleteTitle"))));
            const std::array args{ std::wstring(item.Name()) };
            dialog.Content(box_value(hstring(LocalizationService::Format(L"QL_DeleteConfirmFmt", args))));
            dialog.ContentTemplate(Application::Current().Resources().Lookup(
                box_value(L"OsmiumDialogMessageTemplate")).as<DataTemplate>());
            dialog.PrimaryButtonText(LocalizationService::GetString(L"QL_MenuDelete"));
            dialog.CloseButtonText(LocalizationService::GetString(L"Dialog_Cancel"));
            dialog.DefaultButton(ContentDialogButton::Close);
            const auto current = [&]
                {
                    return !m_exiting && m_account->IsLoggedIn() && !m_account->IsLocked() && !m_quickLaunchSigningOut && m_account->UserId() == user;
                };
            if (co_await dialog.ShowAsync() == ContentDialogResult::Primary && current())
            {
                const winrt::apartment_context uiThread;
                bool ok{};
                int code{ ::Osmium::Core::OsmiumErrorCode::NetworkError };
                co_await winrt::resume_background();
                try
                {
                    const WorkerApartment apartment;
                    const auto result = m_account->DeleteQuickLaunchApp(id);
                    ok = result.ok;
                    code = result.code;
                }
                catch (...)
                {
                }
                co_await uiThread;
                if (current())
                {
                    if (ok) RefreshQuickLaunchApps();
                    else ShowErrorDialog(AccountError(code, LocalizationService::GetString(L"QL_ErrGeneric") + L" "));
                }
            }
        }
        catch (...)
        {
            if (!m_exiting) ShowErrorDialog(LocalizationService::GetString(L"QL_ErrGeneric"));
        }
        m_quickLaunchDeleting = false;
        RefreshQuickLaunchPageState();
    }

    void App::RefreshBlacklist()
    {
        try
        {
            InitializeAccount();
        }
        catch (...)
        {
            m_accountViewModel.BlacklistStatus(L"Could not initialize the account service."); return;
        }
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        std::thread([weak = get_weak(), dispatcher]
                    {
                        std::vector<std::pair<std::wstring, std::wstring>> blocked;
                        int code{ ::Osmium::Core::OsmiumErrorCode::NetworkError };
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const auto result = app->m_account->GetBlacklist();
                                code = result.code;
                                if (result.ok && result.data && result.data.ValueType() == winrt::Windows::Data::Json::JsonValueType::Object)
                                {
                                    const auto data = result.data.GetObject();
                                    if (data.HasKey(L"items")) for (auto const& value : data.GetNamedArray(L"items"))
                                    {
                                        if (value.ValueType() != winrt::Windows::Data::Json::JsonValueType::Object) continue;
                                        const auto item = value.GetObject();
                                        blocked.emplace_back(std::wstring(item.GetNamedString(L"blocked_user_id", L"")),
                                                             std::wstring(item.GetNamedString(L"blocked_username", L"")));
                                    }
                                }
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, blocked = std::move(blocked), code]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      app->m_accountViewModel.SelectedBlacklist(nullptr);
                                                                      app->m_accountViewModel.Blacklist().Clear();
                                                                      for (auto const& [id, name] : blocked)
                                                                      {
                                                                          app->m_accountViewModel.Blacklist().Append(winrt::Osmium::ViewModels::ListEntry{ winrt::hstring(id), winrt::hstring(name) });
                                                                      }
                                                                      app->m_accountViewModel.BlacklistStatus(code == ::Osmium::Core::OsmiumErrorCode::Ok
                                                                                                              ? L"Blocked accounts refreshed." : L"Could not load blocked accounts (" + std::to_wstring(code) + L")");
                                                                  }
                                                              });
                    }).detach();
    }

    void App::RemoveBlacklistUser()
    {
        auto item = m_accountViewModel.SelectedBlacklist();
        if (!item) return;
        const auto id = std::wstring(item.Id());
        try
        {
            InitializeAccount();
        }
        catch (...)
        {
            m_accountViewModel.BlacklistStatus(L"Could not initialize the account service."); return;
        }
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        std::thread([weak = get_weak(), dispatcher, id]
                    {
                        bool ok{};
                        int code{ ::Osmium::Core::OsmiumErrorCode::NetworkError };
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const auto result = app->m_account->RemoveBlacklistUser(id); ok = result.ok; code = result.code;
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, ok, code]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      app->m_accountViewModel.BlacklistStatus(ok ? L"Account unblocked." : L"Could not unblock account (" + std::to_wstring(code) + L")");
                                                                      if (ok) app->RefreshBlacklist();
                                                                  }
                                                              });
                    }).detach();
    }

    void App::RefreshAccountHistory()
    {
        try
        {
            InitializeAccount();
        }
        catch (...)
        {
            m_accountViewModel.AccountHistoryStatus(L"Could not initialize the account service."); return;
        }
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountHistoryStatus(L"Loading account history…");
        std::thread([weak = get_weak(), dispatcher]
                    {
                        std::vector<std::wstring> logins, remote;
                        int code{ ::Osmium::Core::OsmiumErrorCode::NetworkError };
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const auto loginResult = app->m_account->GetLoginHistory();
                                code = loginResult.code;
                                if (loginResult.ok && loginResult.data && loginResult.data.ValueType() == winrt::Windows::Data::Json::JsonValueType::Object)
                                {
                                    const auto data = loginResult.data.GetObject();
                                    if (data.HasKey(L"records")) for (auto const& value : data.GetNamedArray(L"records"))
                                        if (value.ValueType() == winrt::Windows::Data::Json::JsonValueType::Object)
                                        {
                                            const auto record = value.GetObject();
                                            logins.push_back(std::wstring(record.GetNamedString(L"created_at", L"")) + L" · " +
                                                             std::wstring(record.GetNamedString(L"device_name", L"")) + L" · " +
                                                             std::wstring(record.GetNamedString(L"ip", L"")));
                                        }
                                }
                                const auto remoteResult = app->m_account->GetRemoteHistory();
                                if (!remoteResult.ok) code = remoteResult.code;
                                if (remoteResult.ok && remoteResult.data && remoteResult.data.ValueType() == winrt::Windows::Data::Json::JsonValueType::Object)
                                {
                                    const auto data = remoteResult.data.GetObject();
                                    if (data.HasKey(L"records")) for (auto const& value : data.GetNamedArray(L"records"))
                                        if (value.ValueType() == winrt::Windows::Data::Json::JsonValueType::Object)
                                        {
                                            const auto record = value.GetObject();
                                            remote.push_back(std::wstring(record.GetNamedString(L"started_at", L"")) + L" · " +
                                                             std::wstring(record.GetNamedString(L"local_device_name", L"")) + L" ↔ " +
                                                             std::wstring(record.GetNamedString(L"peer_device_name", L"")));
                                        }
                                }
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, logins = std::move(logins), remote = std::move(remote), code]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      app->m_accountViewModel.LoginHistory().Clear();
                                                                      app->m_accountViewModel.RemoteHistory().Clear();
                                                                      for (auto const& record : logins) app->m_accountViewModel.LoginHistory().Append(winrt::hstring(record));
                                                                      for (auto const& record : remote) app->m_accountViewModel.RemoteHistory().Append(winrt::hstring(record));
                                                                      app->m_accountViewModel.AccountHistoryStatus(code == ::Osmium::Core::OsmiumErrorCode::Ok
                                                                                                                   ? L"Account history refreshed." : L"Could not load all account history (" + std::to_wstring(code) + L")");
                                                                  }
                                                              });
                    }).detach();
    }

    void App::RenameAccountDevice()
    {
        const std::wstring customName(m_remoteConnectViewModel.RenameName());
        RunDeviceMutation(L"Renaming device…", [customName](::Osmium::Core::AccountService& account,
                                                            std::wstring const& deviceId)
                          {
                              return account.RenameDevice(deviceId, customName);
                          });
    }

    void App::RemoveAccountDevice()
    {
        RunDeviceMutation(L"Removing device…", [](::Osmium::Core::AccountService& account,
                                                  std::wstring const& deviceId)
                          {
                              return account.RemoveDevice(deviceId);
                          });
    }

    template <typename Mutation>
    void App::RunDeviceMutation(std::wstring_view progress, Mutation mutation)
    {
        if (m_selectedAccountDevice.empty())
        {
            m_accountViewModel.AccountStatus(L"Select a device first.");
            return;
        }
        const auto id = std::wstring(m_selectedAccountDevice);
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountStatus(progress);
        std::thread([weak = get_weak(), dispatcher, id, mutation = std::move(mutation)]() mutable
                    {
                        int code = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        bool ok = false;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const auto result = mutation(*app->m_account, id);
                                ok = result.ok;
                                code = result.code;
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, ok, code]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      app->m_accountViewModel.AccountStatus(ok ? L"Device updated" : L"Device request failed (" +
                                                                                                            std::to_wstring(code) + L")");
                                                                      if (ok) app->RefreshAccountDevices();
                                                                  }
                                                              });
                    }).detach();
    }

    void App::SignIn()
    {
        try
        {
            InitializeAccount();
        }
        catch (winrt::hresult_error const& error)
        {
            m_accountViewModel.AccountStatus(error.message());
            return;
        }
        const std::wstring email(m_accountViewModel.AccountEmail());
        const std::wstring password(m_accountViewModel.AccountPassword());
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountStatus(L"Signing in…");
        std::thread([weak = get_weak(), dispatcher, email, password]
                    {
                        bool succeeded = false;
                        int code = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        std::wstring accountName;
                        std::wstring twoFaToken;
                        if (auto self = weak.get())
                        {
                            try
                            {
                                const WorkerApartment apartment;
                                const auto response = self->ResolveCaptcha(self->m_account->Login(email, password), true);
                                succeeded = response.ok;
                                code = response.code;
                                twoFaToken = response.twoFaToken;
                                if (succeeded)
                                    accountName = self->m_account->Username().empty() ? self->m_account->Email() : self->m_account->Username();
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher)
                        {
                            dispatcher.TryEnqueue([weak, succeeded, code, twoFaToken = std::move(twoFaToken), accountName = std::move(accountName)]
                                                  {
                                                      if (auto self = weak.get())
                                                      {
                                                          self->m_accountViewModel.AccountPassword(L"");
                                                          if (code == ::Osmium::Core::OsmiumErrorCode::TwoFaRequired && !twoFaToken.empty())
                                                          {
                                                              self->m_twoFaToken = twoFaToken;
                                                              self->m_accountViewModel.TwoFaCodeVisibility(winrt::Microsoft::UI::Xaml::Visibility::Visible);
                                                              self->m_accountViewModel.AccountStatus(L"Enter the two-factor authentication code.");
                                                              return;
                                                          }
                                                          self->m_accountViewModel.AccountStatus(succeeded ? L"Signed in as " + accountName :
                                                                                                 AccountError(code, L"Sign-in failed with code "));
                                                          if (succeeded) self->OnAccountAuthenticated();
                                                          if (succeeded)
                                                          {
                                                              self->m_twoFaToken.clear();
                                                              self->m_accountViewModel.TwoFaCodeVisibility(winrt::Microsoft::UI::Xaml::Visibility::Collapsed);
                                                          }
                                                      }
                                                  });
                        }
                    }).detach();
    }

    void App::LookupRecovery()
    {
        try
        {
            InitializeAccount();
        }
        catch (winrt::hresult_error const& error)
        {
            m_accountViewModel.AccountStatus(error.message()); return;
        }
        const std::wstring email(m_accountViewModel.AccountEmail());
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountStatus(L"Looking up recovery options…");
        std::thread([weak = get_weak(), dispatcher, email]
                    {
                        std::wstring token;
                        std::wstring options;
                        int code = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const auto result = app->m_account->LookupAccountRecovery(email);
                                code = result.code;
                                if (result.ok && result.data && result.data.ValueType() == winrt::Windows::Data::Json::JsonValueType::Object)
                                {
                                    auto data = result.data.GetObject();
                                    token = data.GetNamedString(L"recovery_token", L"");
                                    if (data.HasKey(L"channels"))
                                        for (auto const& entry : data.GetNamedArray(L"channels"))
                                        {
                                            if (entry.ValueType() != winrt::Windows::Data::Json::JsonValueType::Object) continue;
                                            auto channel = entry.GetObject();
                                            const auto kind = channel.GetNamedString(L"channel", L"");
                                            const auto masked = channel.GetNamedString(L"masked", L"");
                                            options += kind + L"  " + masked + L"\n";
                                        }
                                }
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, token = std::move(token), options = std::move(options), code]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      app->m_recoveryToken = token;
                                                                      app->m_accountViewModel.RecoveryTokenStatus(token.empty() ?
                                                                                                                  L"No recovery options returned. Error " + std::to_wstring(code) : options);
                                                                  }
                                                              });
                    }).detach();
    }

    winrt::hstring App::SelectedRecoveryChannel() const
    {
        return m_accountViewModel.RecoveryChannelIndex() == 1 ? L"recovery" : L"primary";
    }

    void App::SendPasswordResetCode()
    {
        if (m_recoveryToken.empty())
        {
            m_accountViewModel.AccountStatus(L"Find recovery options first."); return;
        }
        SendRecoveryAction(false);
    }

    void App::SendRecoveryLoginCode()
    {
        if (m_recoveryToken.empty())
        {
            m_accountViewModel.AccountStatus(L"Find recovery options first."); return;
        }
        SendRecoveryAction(true);
    }

    void App::SendRecoveryAction(bool login)
    {
        const auto token = std::wstring(m_recoveryToken);
        const auto email = std::wstring(m_accountViewModel.ConfirmEmail());
        const auto channel = std::wstring(SelectedRecoveryChannel());
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountStatus(L"Sending recovery code…");
        std::thread([weak = get_weak(), dispatcher, token, email, channel, login]
                    {
                        int code = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        bool ok = false;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const WorkerApartment apartment;
                                const auto result = app->ResolveCaptcha(login ? app->m_account->SendRecoveryLoginCode(token, email) :
                                                                        app->m_account->SendPasswordResetCode(token, channel, email));
                                code = result.code;
                                ok = result.ok;
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, ok, code]
                                                              {
                                                                  if (auto app = weak.get()) app->m_accountViewModel.AccountStatus(ok ? L"Recovery code sent" :
                                                                                                                                   L"Could not send recovery code (" + std::to_wstring(code) + L")");
                                                              });
                    }).detach();
    }

    void App::ConfirmPasswordReset()
    {
        const auto token = std::wstring(m_recoveryToken);
        const auto email = std::wstring(m_accountViewModel.ConfirmEmail());
        const auto channel = std::wstring(SelectedRecoveryChannel());
        const std::wstring code(m_accountViewModel.RecoveryCode());
        const std::wstring password(m_accountViewModel.NewPassword());
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        std::thread([weak = get_weak(), dispatcher, token, email, channel, code, password]
                    {
                        int resultCode = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        bool ok = false;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const WorkerApartment apartment;
                                const auto result = app->ResolveCaptcha(app->m_account->ConfirmPasswordReset(token, channel, email, code, password));
                                resultCode = result.code;
                                ok = result.ok;
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, ok, resultCode]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      app->m_accountViewModel.AccountStatus(ok ? L"Password reset" :
                                                                                                            L"Password reset failed (" + std::to_wstring(resultCode) + L")");
                                                                      if (ok) app->m_accountViewModel.NewPassword(L"");
                                                                  }
                                                              });
                    }).detach();
    }

    void App::ConfirmRecoveryLogin()
    {
        const auto token = std::wstring(m_recoveryToken);
        const auto email = std::wstring(m_accountViewModel.ConfirmEmail());
        const std::wstring code(m_accountViewModel.RecoveryCode());
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        std::thread([weak = get_weak(), dispatcher, token, email, code]
                    {
                        bool ok = false;
                        int resultCode = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const WorkerApartment apartment;
                                const auto result = app->ResolveCaptcha(app->m_account->ConfirmRecoveryLogin(token, email, code), true);
                                ok = result.ok;
                                resultCode = result.code;
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, ok, resultCode]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      if (ok) app->OnAccountAuthenticated();
                                                                      app->m_accountViewModel.AccountStatus(ok ? L"Recovery login succeeded" : AccountError(resultCode, L"Recovery login failed with code "));
                                                                  }
                                                              });
                    }).detach();
    }

    void App::SendRegistrationCode()
    {
        try
        {
            InitializeAccount();
        }
        catch (winrt::hresult_error const& error)
        {
            m_accountViewModel.AccountStatus(error.message());
            return;
        }
        const std::wstring email(m_accountViewModel.AccountEmail());
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountStatus(L"Requesting verification code…");
        std::thread([weak = get_weak(), dispatcher, email]
                    {
                        int code = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        bool ok = false;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const WorkerApartment apartment;
                                const auto result = app->ResolveCaptcha(app->m_account->SendRegistrationCode(email));
                                ok = result.ok;
                                code = result.code;
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, ok, code]
                                                              {
                                                                  if (auto app = weak.get()) app->m_accountViewModel.AccountStatus(ok ?
                                                                                                                                   L"Verification code sent" : AccountError(code, L"Request failed with code "));
                                                              });
                    }).detach();
    }

    void App::CompleteRegistration()
    {
        try
        {
            InitializeAccount();
        }
        catch (winrt::hresult_error const& error)
        {
            m_accountViewModel.AccountStatus(error.message());
            return;
        }
        const std::wstring email(m_accountViewModel.AccountEmail());
        const std::wstring username(m_accountViewModel.RegistrationUsername());
        const std::wstring password(m_accountViewModel.AccountPassword());
        const std::wstring code(m_accountViewModel.RegistrationCode());
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountStatus(L"Creating account…");
        std::thread([weak = get_weak(), dispatcher, email, username, password, code]
                    {
                        int resultCode = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        bool ok = false;
                        std::wstring accountName;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const WorkerApartment apartment;
                                const auto result = app->ResolveCaptcha(app->m_account->ConfirmRegistration(email, username, password, code), true);
                                ok = result.ok;
                                resultCode = result.code;
                                if (ok) accountName = app->m_account->Username().empty()
                                    ? app->m_account->Email() : app->m_account->Username();
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, ok, resultCode, accountName = std::move(accountName)]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      app->m_accountViewModel.AccountStatus(ok ? L"Account created and signed in as " + accountName :
                                                                                                            AccountError(resultCode, L"Registration failed with code "));
                                                                      if (ok)
                                                                      {
                                                                          app->OnAccountAuthenticated();
                                                                          app->m_accountViewModel.AccountPassword(L"");
                                                                          app->m_accountViewModel.RegistrationCode(L"");
                                                                      }
                                                                  }
                                                              });
                    }).detach();
    }

    void App::VerifyTwoFa()
    {
        if (m_twoFaToken.empty())
        {
            m_accountViewModel.AccountStatus(L"Start sign-in first.");
            return;
        }
        const std::wstring token(m_twoFaToken);
        const std::wstring code(m_accountViewModel.TwoFaCode());
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountStatus(L"Verifying code…");
        std::thread([weak = get_weak(), dispatcher, token, code]
                    {
                        bool succeeded = false;
                        int resultCode = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        if (auto self = weak.get())
                        {
                            try
                            {
                                const WorkerApartment apartment;
                                const auto result = self->ResolveCaptcha(self->m_account->VerifyTwoFaLogin(token, code), true);
                                succeeded = result.ok;
                                resultCode = result.code;
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, succeeded, resultCode]
                                                              {
                                                                  if (auto self = weak.get())
                                                                  {
                                                                      if (succeeded || resultCode == ::Osmium::Core::OsmiumErrorCode::TwoFaExpired)
                                                                      {
                                                                          self->m_twoFaToken.clear();
                                                                          self->m_accountViewModel.TwoFaCodeVisibility(winrt::Microsoft::UI::Xaml::Visibility::Collapsed);
                                                                      }
                                                                      if (succeeded) self->OnAccountAuthenticated();
                                                                      self->m_accountViewModel.AccountStatus(succeeded ? L"Two-factor verification succeeded" :
                                                                                                             AccountError(resultCode, L"Verification failed with code "));
                                                                  }
                                                              });
                    }).detach();
    }

    void App::SignInWithKey()
    {
        try
        {
            InitializeAccount();
        }
        catch (winrt::hresult_error const& error)
        {
            m_accountViewModel.AccountStatus(error.message());
            return;
        }
        const std::wstring key(m_accountViewModel.LoginKey());
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountStatus(L"Signing in with login key…");
        std::thread([weak = get_weak(), dispatcher, key]
                    {
                        bool succeeded = false;
                        int code = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        std::wstring accountName;
                        std::wstring twoFaToken;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const WorkerApartment apartment;
                                const auto result = app->ResolveCaptcha(app->m_account->LoginWithKey(key), true);
                                succeeded = result.ok;
                                code = result.code;
                                twoFaToken = result.twoFaToken;
                                if (succeeded) accountName = app->m_account->Username().empty()
                                    ? app->m_account->Email() : app->m_account->Username();
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, succeeded, code, twoFaToken = std::move(twoFaToken), accountName = std::move(accountName)]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      if (code == ::Osmium::Core::OsmiumErrorCode::TwoFaRequired && !twoFaToken.empty())
                                                                      {
                                                                          app->m_twoFaToken = twoFaToken;
                                                                          app->m_accountViewModel.TwoFaCodeVisibility(winrt::Microsoft::UI::Xaml::Visibility::Visible);
                                                                          app->m_accountViewModel.AccountStatus(L"Enter the two-factor authentication code.");
                                                                          app->m_accountViewModel.LoginKey(L"");
                                                                          return;
                                                                      }
                                                                      app->m_accountViewModel.AccountStatus(succeeded ? L"Signed in as " + accountName :
                                                                                                            AccountError(code, L"Sign-in failed with code "));
                                                                      if (succeeded) app->OnAccountAuthenticated();
                                                                      if (succeeded) app->m_accountViewModel.LoginKey(L"");
                                                                  }
                                                              });
                    }).detach();
    }

    void App::SignInWithOAuth(std::wstring const& provider)
    {
        try
        {
            InitializeAccount();
        }
        catch (winrt::hresult_error const& error)
        {
            m_accountViewModel.AccountStatus(error.message());
            return;
        }
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountStatus(L"Waiting for " + provider + L" authorization in your browser…");
        std::thread([weak = get_weak(), dispatcher, provider]
                    {
                        bool succeeded = false;
                        bool requiresTwoFa = false;
                        int code = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        std::wstring token;
                        std::wstring accountName;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const auto result = app->m_account->CompleteOAuthLogin(provider);
                                succeeded = result.ok;
                                requiresTwoFa = result.code == ::Osmium::Core::OsmiumErrorCode::TwoFaRequired;
                                code = result.code;
                                token = result.twoFaToken;
                                if (succeeded) accountName = app->m_account->Username().empty()
                                    ? app->m_account->Email() : app->m_account->Username();
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, succeeded, requiresTwoFa, code,
                                                              token = std::move(token), accountName = std::move(accountName)]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      if (requiresTwoFa && !token.empty())
                                                                      {
                                                                          app->m_twoFaToken = token;
                                                                          app->m_accountViewModel.TwoFaCodeVisibility(winrt::Microsoft::UI::Xaml::Visibility::Visible);
                                                                          app->m_accountViewModel.AccountStatus(L"Enter the two-factor authentication code.");
                                                                      }
                                                                      else
                                                                      {
                                                                          if (succeeded) app->OnAccountAuthenticated();
                                                                          app->m_accountViewModel.AccountStatus(succeeded ? L"Signed in as " + accountName :
                                                                                                                L"OAuth sign-in failed (" + std::to_wstring(code) + L")");
                                                                      }
                                                                  }
                                                              });
                    }).detach();
    }

    std::wstring App::SelectedOAuthProvider() const
    {
        switch (m_accountViewModel.OauthProviderIndex())
        {
            case 1: return L"qq";
            case 2: return L"wechat";
            default: return L"google";
        }
    }

    void App::BindOAuthProvider()
    {
        const auto provider = SelectedOAuthProvider();
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountStatus(L"Complete provider authorization in your browser…");
        std::thread([weak = get_weak(), dispatcher, provider]
                    {
                        bool ok = false;
                        int code = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const auto result = app->m_account->CompleteOAuthBinding(provider);
                                ok = result.ok;
                                code = result.code;
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, ok, code]
                                                              {
                                                                  if (auto app = weak.get()) app->m_accountViewModel.AccountStatus(ok ? L"Provider linked" :
                                                                                                                                   L"Provider link failed (" + std::to_wstring(code) + L")");
                                                              });
                    }).detach();
    }

    void App::UnbindOAuthProvider()
    {
        const auto provider = SelectedOAuthProvider();
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        std::thread([weak = get_weak(), dispatcher, provider]
                    {
                        bool ok = false;
                        int code = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const auto result = app->m_account->UnbindOAuthProvider(provider);
                                ok = result.ok;
                                code = result.code;
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, ok, code]
                                                              {
                                                                  if (auto app = weak.get()) app->m_accountViewModel.AccountStatus(ok ? L"Provider unlinked" :
                                                                                                                                   L"Provider unlink failed (" + std::to_wstring(code) + L")");
                                                              });
                    }).detach();
    }

    void App::SignOut()
    {
        m_quickLaunchSigningOut = true;
        RefreshConnectCooldown();
        ++m_quickLaunchAppsRevision;
        m_quickLaunchAppsLoading = false;
        m_quickLaunchViewModel.ReplaceSavedApps(winrt::single_threaded_vector<winrt::Osmium::ViewModels::QuickLaunchEntry>().GetView());
        CancelQuickLaunch(L"");
        RefreshQuickLaunchPageState();
        ++m_deviceListRevision;
        ApplyAccountDeviceList({});
        if (m_quickLaunchHost) m_quickLaunchHost->UpdatePolicy({}, std::wstring(m_deviceId), false, false);
        RunAccountAction(L"Signing out…", L"Signed out",
                         [](::Osmium::Core::AccountService& account)
                         {
                             return account.LogoutRemote();
                         });
        m_accountViewModel.AccountStatus(L"Not signed in");
    }

    template<typename Operation>
    void App::RunAccountAction(std::wstring const& progress, std::wstring const& success, Operation&& operation)
    {
        try
        {
            InitializeAccount();
        }
        catch (winrt::hresult_error const& error)
        {
            m_accountViewModel.AccountSecurityStatus(error.message());
            return;
        }
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountSecurityStatus(progress);
        std::thread([weak = get_weak(), dispatcher, success, operation = std::forward<Operation>(operation)]() mutable
                    {
                        bool ok = false;
                        int code = ::Osmium::Core::OsmiumErrorCode::NetworkError;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const WorkerApartment apartment;
                                const auto result = app->ResolveCaptcha(operation(*app->m_account));
                                ok = result.ok;
                                code = result.code;
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, ok, code, success]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      if (success == L"Signed out")
                                                                      {
                                                                          app->m_quickLaunchSigningOut = false;
                                                                          app->m_accountViewModel.IsSignedIn(app->m_account->IsLoggedIn());
                                                                      }
                                                                      app->UpdateQuickLaunchPolicy();
                                                                      app->m_accountViewModel.AccountSecurityStatus(ok ? success :
                                                                                                                    AccountError(code, L"Request failed with code "));
                                                                      if (ok)
                                                                      {
                                                                          app->m_accountViewModel.AccountSecurityStatus(success + L" · email " +
                                                                                                                        (app->m_account->HasEmail() ? L"set" : L"missing") + L" · password " +
                                                                                                                        (app->m_account->HasPassword() ? L"set" : L"missing") + L" · 2FA " +
                                                                                                                        (app->m_account->TwoFaEnabled() ? L"enabled" : L"disabled") + L" · recovery " +
                                                                                                                        (app->m_account->RecoveryEmail().empty() ? L"not set" : L"set"));
                                                                      }
                                                                  }
                                                              });
                    }).detach();
    }

    void App::StartTwoFaSetup()
    {
        try
        {
            InitializeAccount();
        }
        catch (winrt::hresult_error const& error)
        {
            m_accountViewModel.AccountSecurityStatus(error.message()); return;
        }
        const auto password = std::wstring(m_accountViewModel.TwoFaPassword());
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountSecurityStatus(L"Starting two-factor setup…");
        std::thread([weak = get_weak(), dispatcher, password]
                    {
                        bool ok{};
                        int code{ ::Osmium::Core::OsmiumErrorCode::NetworkError };
                        std::wstring token, secret, uri;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const auto result = app->m_account->StartTwoFaSetup(password);
                                ok = result.ok;
                                code = result.code;
                                if (ok && result.data && result.data.ValueType() == winrt::Windows::Data::Json::JsonValueType::Object)
                                {
                                    const auto data = result.data.GetObject();
                                    token = std::wstring(data.GetNamedString(L"setup_token", L""));
                                    secret = std::wstring(data.GetNamedString(L"secret", L""));
                                    uri = std::wstring(data.GetNamedString(L"otpauth_uri", L""));
                                }
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, ok, code, token = std::move(token), secret = std::move(secret), uri = std::move(uri)]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      app->m_twoFaSetupToken = token;
                                                                      app->m_accountViewModel.TwoFaSetupInfo(ok ? L"Secret: " + secret + L"\n" + uri : L"2FA setup failed with code " + std::to_wstring(code));
                                                                      app->m_accountViewModel.AccountSecurityStatus(ok ? L"Scan the authenticator URI and enter its current code." : L"Two-factor setup failed.");
                                                                  }
                                                              });
                    }).detach();
    }

    void App::ConfirmTwoFaSetup()
    {
        const auto token = m_twoFaSetupToken;
        const auto code = std::wstring(m_accountViewModel.TwoFaSetupCode());
        if (token.empty())
        {
            m_accountViewModel.AccountSecurityStatus(L"Start 2FA setup first."); return;
        }
        RunAccountAction(L"Confirming two-factor authentication…", L"Two-factor authentication enabled",
                         [token, code](::Osmium::Core::AccountService& account)
                         {
                             return account.ConfirmTwoFaSetup(token, code);
                         });
    }

    void App::RemoveTwoFa()
    {
        const auto password = std::wstring(m_accountViewModel.TwoFaPassword());
        RunAccountAction(L"Removing two-factor authentication…", L"Two-factor authentication removed",
                         [password](::Osmium::Core::AccountService& account)
                         {
                             return account.RemoveTwoFa(password);
                         });
    }

    void App::SendLoginKeyCreationCode()
    {
        const auto email = std::wstring(m_accountViewModel.LoginKeyConfirmEmail());
        RunAccountAction(L"Sending login-key code…", L"Login-key verification code sent",
                         [email](::Osmium::Core::AccountService& account)
                         {
                             return account.StartCreateLoginKeySendCode(email);
                         });
    }

    void App::RefreshLoginKeys()
    {
        try
        {
            InitializeAccount();
        }
        catch (...)
        {
            m_accountViewModel.AccountSecurityStatus(L"Could not initialize the account service."); return;
        }
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        std::thread([weak = get_weak(), dispatcher]
                    {
                        int code{ ::Osmium::Core::OsmiumErrorCode::NetworkError };
                        std::vector<std::pair<std::wstring, std::wstring>> keys;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const auto result = app->m_account->GetLoginKeys();
                                code = result.code;
                                if (result.ok && result.data && result.data.ValueType() == winrt::Windows::Data::Json::JsonValueType::Object)
                                {
                                    const auto data = result.data.GetObject();
                                    if (data.HasKey(L"keys"))
                                        for (auto const& value : data.GetNamedArray(L"keys"))
                                        {
                                            if (value.ValueType() != winrt::Windows::Data::Json::JsonValueType::Object) continue;
                                            auto item = value.GetObject();
                                            std::wstring id(item.GetNamedString(L"id", L""));
                                            std::wstring name(item.GetNamedString(L"name", L""));
                                            name += L" · ";
                                            name += std::wstring(item.GetNamedString(L"key_prefix", L""));
                                            keys.emplace_back(std::move(id), std::move(name));
                                        }
                                }
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, keys = std::move(keys), code]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      app->m_accountViewModel.SelectedLoginKeys(nullptr);
                                                                      app->m_accountViewModel.LoginKeys().Clear();
                                                                      for (auto const& [id, name] : keys)
                                                                      {
                                                                          app->m_accountViewModel.LoginKeys().Append(winrt::Osmium::ViewModels::ListEntry{ winrt::hstring(id), winrt::hstring(name) });
                                                                      }
                                                                      if (keys.empty() && code != ::Osmium::Core::OsmiumErrorCode::Ok)
                                                                          app->m_accountViewModel.AccountSecurityStatus(L"Could not load login keys (" + std::to_wstring(code) + L")");
                                                                  }
                                                              });
                    }).detach();
    }

    void App::CreateLoginKey()
    {
        const auto code = std::wstring(m_accountViewModel.LoginKeyCreateCode());
        const auto name = std::wstring(m_accountViewModel.LoginKeyCreateName());
        try
        {
            InitializeAccount();
        }
        catch (...)
        {
            m_accountViewModel.AccountSecurityStatus(L"Could not initialize the account service."); return;
        }
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountSecurityStatus(L"Creating login key…");
        std::thread([weak = get_weak(), dispatcher, code, name]
                    {
                        bool ok{};
                        int error{ ::Osmium::Core::OsmiumErrorCode::NetworkError };
                        std::wstring key;
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const auto result = app->m_account->CreateLoginKey(code, name);
                                ok = result.ok;
                                error = result.code;
                                if (ok && result.data && result.data.ValueType() == winrt::Windows::Data::Json::JsonValueType::Object)
                                    key = std::wstring(result.data.GetObject().GetNamedString(L"login_key", L""));
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, ok, error, key = std::move(key)]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      app->m_accountViewModel.NewLoginKeyValue(ok ? L"Copy this key now: " + key : L"Login-key creation failed with code " + std::to_wstring(error));
                                                                      app->m_accountViewModel.AccountSecurityStatus(ok ? L"Login key created." : L"Login-key creation failed.");
                                                                      if (ok) app->RefreshLoginKeys();
                                                                  }
                                                              });
                    }).detach();
    }

    void App::DeleteLoginKey()
    {
        auto item = m_accountViewModel.SelectedLoginKeys();
        if (!item) return;
        const auto id = std::wstring(item.Id());
        try
        {
            InitializeAccount();
        }
        catch (...)
        {
            m_accountViewModel.AccountSecurityStatus(L"Could not initialize the account service."); return;
        }
        const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        m_accountViewModel.AccountSecurityStatus(L"Deleting login key…");
        std::thread([weak = get_weak(), dispatcher, id]
                    {
                        bool ok{};
                        int code{ ::Osmium::Core::OsmiumErrorCode::NetworkError };
                        if (auto app = weak.get())
                        {
                            try
                            {
                                const auto result = app->m_account->DeleteLoginKey(id);
                                ok = result.ok;
                                code = result.code;
                            }
                            catch (...)
                            {
                            }
                        }
                        if (dispatcher) dispatcher.TryEnqueue([weak, ok, code]
                                                              {
                                                                  if (auto app = weak.get())
                                                                  {
                                                                      app->m_accountViewModel.AccountSecurityStatus(ok ? L"Login key deleted" : L"Login-key deletion failed (" + std::to_wstring(code) + L")");
                                                                      if (ok) app->RefreshLoginKeys();
                                                                  }
                                                              });
                    }).detach();
    }

    void App::RefreshNativeAccountStatus()
    {
        RunAccountAction(L"Loading account profile…", L"Account profile refreshed",
                         [](::Osmium::Core::AccountService& account)
                         {
                             return account.RefreshAccountStatus();
                         });
    }

    void App::SendEmailChangeCode()
    {
        const std::wstring password(m_accountViewModel.CurrentAccountPassword());
        const std::wstring newEmail(m_accountViewModel.NewAccountEmail());
        RunAccountAction(L"Sending email verification code…", L"Email verification code sent",
                         [password, newEmail](::Osmium::Core::AccountService& account)
                         {
                             return account.SendEmailChangeCode(password, account.Email(), newEmail);
                         });
    }

    void App::ConfirmEmailChange()
    {
        const std::wstring password(m_accountViewModel.CurrentAccountPassword());
        const std::wstring newEmail(m_accountViewModel.NewAccountEmail());
        const std::wstring code(m_accountViewModel.EmailChangeCode());
        RunAccountAction(L"Updating account email…", L"Account email updated",
                         [password, newEmail, code](::Osmium::Core::AccountService& account)
                         {
                             return account.ConfirmEmailChange(password, newEmail, code);
                         });
    }

    void App::SendPasswordSetupCode()
    {
        const std::wstring email(m_accountViewModel.PasswordConfirmEmail());
        RunAccountAction(L"Sending password setup code…", L"Password setup code sent",
                         [email](::Osmium::Core::AccountService& account)
                         {
                             return account.SendSetPasswordCode(email);
                         });
    }

    void App::ConfirmPasswordSetup()
    {
        const std::wstring code(m_accountViewModel.PasswordSetCode());
        const std::wstring password(m_accountViewModel.NewAccountPassword());
        RunAccountAction(L"Setting account password…", L"Account password set",
                         [code, password](::Osmium::Core::AccountService& account)
                         {
                             return account.ConfirmSetPassword(code, password);
                         });
    }

    void App::SendRecoveryEmailCode()
    {
        const std::wstring password(m_accountViewModel.CurrentAccountPassword());
        const std::wstring email(m_accountViewModel.RecoveryEmail());
        RunAccountAction(L"Sending recovery email code…", L"Recovery email code sent",
                         [password, email](::Osmium::Core::AccountService& account)
                         {
                             return account.SendRecoveryEmailCode(password, account.Email(), email);
                         });
    }

    void App::ConfirmRecoveryEmail()
    {
        const std::wstring password(m_accountViewModel.CurrentAccountPassword());
        const std::wstring email(m_accountViewModel.RecoveryEmail());
        const std::wstring code(m_accountViewModel.RecoveryEmailCode());
        RunAccountAction(L"Saving recovery email…", L"Recovery email saved",
                         [password, email, code](::Osmium::Core::AccountService& account)
                         {
                             return account.ConfirmRecoveryEmail(password, email, code);
                         });
    }

    void App::RemoveRecoveryEmail()
    {
        const std::wstring password(m_accountViewModel.CurrentAccountPassword());
        const std::wstring code(m_accountViewModel.RecoveryEmailCode());
        RunAccountAction(L"Removing recovery email…", L"Recovery email removed",
                         [password, code](::Osmium::Core::AccountService& account)
                         {
                             return account.RemoveRecoveryEmail(password, code);
                         });
    }

    void App::SendAccountLockCode()
    {
        const std::wstring email(m_accountViewModel.ConfirmEmail());
        RunAccountAction(L"Sending account lock code…", L"Account lock code sent",
                         [email](::Osmium::Core::AccountService& account)
                         {
                             return account.SendLockCode(email);
                         });
    }

    void App::LockAccount()
    {
        const std::wstring code(m_accountViewModel.AccountLockCode());
        RunAccountAction(L"Locking account…", L"Account locked",
                         [code](::Osmium::Core::AccountService& account)
                         {
                             return account.ConfirmLock(code);
                         });
    }

    void App::UnlockAccount()
    {
        const std::wstring code(m_accountViewModel.AccountLockCode());
        RunAccountAction(L"Unlocking account…", L"Account unlocked",
                         [code](::Osmium::Core::AccountService& account)
                         {
                             return account.ConfirmUnlock(code, L"primary");
                         });
    }

    ::Osmium::Core::ShellCredentialStore App::CredentialStore() const
    {
        PWSTR localAppData = nullptr;
        winrt::check_hresult(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &localAppData));
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> folder(localAppData, CoTaskMemFree);
        return ::Osmium::Core::ShellCredentialStore(folder.get());
    }

    void App::RefreshShellCredentialList()
    {
        try
        {
            const auto store = CredentialStore();
            std::wstring list = L"Saved device IDs";
            for (const auto& id : store.ListDevices()) list += L"\n" + id;
            m_settingsViewModel.StoredCredentials(list);
        }
        catch (std::exception const& error)
        {
            m_settingsViewModel.StoredCredentials(winrt::to_hstring(error.what()));
        }
    }

    winrt::fire_and_forget App::ChoosePrivacyWallpaper()
    {
        auto self = get_strong();
        try
        {
            auto picker = winrt::Microsoft::Windows::Storage::Pickers::FileOpenPicker{ self->m_window.AppWindow().Id() };
            picker.FileTypeFilter().Append(L".jpg");
            picker.FileTypeFilter().Append(L".jpeg");
            picker.FileTypeFilter().Append(L".png");
            picker.FileTypeFilter().Append(L".bmp");
            const auto file = co_await picker.PickSingleFileAsync();
            if (!file) co_return;
            const auto jpeg = ::Osmium::Core::WindowsWallpaper::ReadPrivacyWallpaper(
                std::filesystem::path(file.Path().c_str()));
            if (jpeg.empty())
            {
                self->m_overviewViewModel.Status(L"The selected privacy wallpaper could not be decoded.");
                co_return;
            }
            const ::Osmium::Core::SettingsService settings(::Osmium::Core::ExecutableDirectory());
            const auto path = settings.DataDirectory() / std::wstring(::Osmium::Core::WindowsWallpaper::PrivacyWallpaperFileName);
            ::Osmium::Core::DpapiStorage::WriteBytesAtomic(path, std::as_bytes(std::span(jpeg)));
            ::Osmium::Core::SyncProfileFileToService(path, L"privacy-wallpaper.jpg");
            self->m_settingsModel.HostUsePrivacyWallpaper = true;
            settings.SaveSettings(self->m_settingsModel);
            self->m_settingsViewModel.HostUsePrivacyWallpaper(true);
            if (self->m_remoteSessions) self->m_remoteSessions->UpdateProfile(settings.ReadLocalProfile());
            self->m_overviewViewModel.Status(L"Privacy wallpaper saved.");
        }
        catch (winrt::hresult_error const& error)
        {
            self->m_overviewViewModel.Status(error.message());
        }
        catch (std::exception const& error)
        {
            self->m_overviewViewModel.Status(winrt::to_hstring(error.what()));
        }
    }

    void App::ResetPrivacyWallpaper()
    {
        try
        {
            const ::Osmium::Core::SettingsService settings(::Osmium::Core::ExecutableDirectory());
            const auto path = settings.DataDirectory() / std::wstring(::Osmium::Core::WindowsWallpaper::PrivacyWallpaperFileName);
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
            if (::Osmium::Core::IsServiceAutoStartEnabled())
            {
                const auto servicePath = ::Osmium::Core::GetServiceProfileDirectory() /
                    std::wstring(::Osmium::Core::WindowsWallpaper::PrivacyWallpaperFileName);
                std::filesystem::remove(servicePath, ignored);
            }
            m_settingsModel.HostUsePrivacyWallpaper = false;
            settings.SaveSettings(m_settingsModel);
            m_settingsViewModel.HostUsePrivacyWallpaper(false);
            if (m_remoteSessions) m_remoteSessions->UpdateProfile(settings.ReadLocalProfile());
            m_overviewViewModel.Status(L"Privacy wallpaper reset.");
        }
        catch (std::exception const& error)
        {
            m_overviewViewModel.Status(winrt::to_hstring(error.what()));
        }
    }

    void App::ShowCachedWallpaper()
    {
        try
        {
            EnsureWallpaperStore();
            const auto path = m_wallpapers->GetWallpaperPath(m_settingsViewModel.WallpaperDeviceId().c_str());
            m_settingsViewModel.WallpaperPath(path.empty() ? L"No cached wallpaper." : path.native());
        }
        catch (std::exception const& error)
        {
            m_settingsViewModel.WallpaperPath(winrt::to_hstring(error.what()));
        }
    }

    void App::DeleteCachedWallpaper()
    {
        try
        {
            EnsureWallpaperStore();
            m_wallpapers->RemoveWallpaper(m_settingsViewModel.WallpaperDeviceId().c_str());
            RefreshPeerDetails();
            ShowCachedWallpaper();
        }
        catch (std::exception const& error)
        {
            m_settingsViewModel.WallpaperPath(winrt::to_hstring(error.what()));
        }
    }

    void App::EnsureWallpaperStore()
    {
        if (m_wallpapers) return;
        const ::Osmium::Core::SettingsService settings(::Osmium::Core::ExecutableDirectory());
        m_wallpapers = std::make_unique<::Osmium::Core::DeviceWallpaperStore>(settings.DataDirectory(), m_logging.get());
    }

    void App::ClearLogs()
    {
        try
        {
            const ::Osmium::Core::SettingsService settings(::Osmium::Core::ExecutableDirectory());
            if (!m_logging) m_logging = std::make_unique<::Osmium::Core::LoggingService>(settings.DataDirectory());
            const auto result = m_logging->ClearLogs();
            m_settingsViewModel.LogStatus(L"Removed " + std::to_wstring(result.first) + L" files · " +
                                          std::to_wstring(result.second / 1024) + L" KB freed");
        }
        catch (std::exception const& error)
        {
            m_settingsViewModel.LogStatus(winrt::to_hstring(error.what()));
        }
    }

    void App::SaveShellCredential()
    {
        try
        {
            const auto store = CredentialStore();
            const auto id = ::Osmium::Core::ShellCredentialStore::DeviceId(m_settingsViewModel.CredentialDeviceId().c_str());
            const ::Osmium::Core::ShellCredential value{
                m_settingsViewModel.CredentialUsername().c_str(), m_settingsViewModel.CredentialSecret().c_str(),
                m_settingsViewModel.CredentialPrivateKey().c_str(), m_settingsViewModel.CredentialHostKey().c_str() };
            const auto encrypted = store.Encrypt(id, m_settingsViewModel.Passphrase().c_str(), value);
            store.Write(id, encrypted);
            m_settingsViewModel.Passphrase(L"");
            m_settingsViewModel.CredentialSecret(L"");
            RefreshShellCredentialList();
        }
        catch (std::exception const& error)
        {
            ShowErrorDialog(winrt::to_hstring(error.what()));
        }
        catch (winrt::hresult_error const& error)
        {
            ShowErrorDialog(error.message());
        }
    }

    void App::LoadShellCredential()
    {
        try
        {
            const auto id = ::Osmium::Core::ShellCredentialStore::DeviceId(m_settingsViewModel.CredentialDeviceId().c_str());
            const auto store = CredentialStore();
            const auto envelope = store.Read(id);
            if (envelope.empty()) throw std::runtime_error("No shell credential is saved for this device.");
            const auto value = store.Decrypt(id, m_settingsViewModel.Passphrase().c_str(), envelope);
            m_settingsViewModel.CredentialUsername(value.username);
            m_settingsViewModel.CredentialSecret(value.secret);
            m_settingsViewModel.CredentialPrivateKey(value.privateKey);
            m_settingsViewModel.CredentialHostKey(value.hostKey);
            RefreshShellCredentialList();
        }
        catch (std::exception const& error)
        {
            ShowErrorDialog(winrt::to_hstring(error.what()));
        }
        catch (winrt::hresult_error const& error)
        {
            ShowErrorDialog(error.message());
        }
    }

    void App::WakeDevice()
    {
        try
        {
            const auto result = ::Osmium::Core::SendMagicPackets(m_settingsViewModel.WakeMac(), m_settingsViewModel.WakeBroadcast());
            if (result.macsCount == 0)
            {
                m_settingsViewModel.WakeResult(L"Enter a valid unicast MAC address.");
                return;
            }
            m_settingsViewModel.WakeResult(L"Sent " + std::to_wstring(result.packetsSent) + L" magic packets.");
        }
        catch (winrt::hresult_error const& error)
        {
            m_settingsViewModel.WakeResult(error.message());
        }
    }

    void App::OnSettingsOpened()
    {
        RefreshShellCredentialList();
        m_settingsViewModel.WallpaperDeviceId(m_deviceId);
        if (m_logging)
        {
            const auto stats = m_logging->StorageStats();
            m_settingsViewModel.LogStatus(std::to_wstring(stats.first) + L" files · " +
                                          std::to_wstring(stats.second / 1024) + L" KB");
        }
    }

    void App::SavePreferences()
    {
        try
        {
            const auto languageIndex = m_settingsViewModel.LanguageIndex();
            const winrt::hstring language = languageIndex == 1 ? L"zh-CN" : languageIndex == 2 ? L"en-US" : L"auto";
            const ::Osmium::Core::SettingsService settings(::Osmium::Core::ExecutableDirectory());
            m_settingsModel = settings.ReadSettings();
            m_settingsModel.Language = std::wstring(language);
            RefreshLocalizedState();
            m_settingsModel.UiTheme = m_settingsViewModel.ThemeIndex() == 1 ? ::Osmium::Core::AppThemePreference::Dark :
                m_settingsViewModel.ThemeIndex() == 2 ? ::Osmium::Core::AppThemePreference::System : ::Osmium::Core::AppThemePreference::Light;
            m_settingsModel.UiDisplayMode = static_cast<::Osmium::Core::UiWindowDisplayMode>(
                std::clamp(m_settingsViewModel.UiDisplayModeIndex(), 0, 2));
            m_settingsModel.ConnectionMode = static_cast<::Osmium::Core::RemoteConnectionMode>(std::clamp(m_settingsViewModel.ConnectionModeIndex(), 0, 3));
            m_settingsModel.CloseToTray = m_settingsViewModel.CloseToTray();
            m_settingsModel.HideToTrayOnMinimize = m_settingsViewModel.HideToTrayOnMinimize();
            m_settingsModel.AllowRemoteControl = m_settingsViewModel.AllowRemoteControl();
            m_settingsModel.RequireApprovalDialog = m_settingsViewModel.RequireApproval();
            m_settingsModel.EnableEncryption = m_settingsViewModel.EnableEncryption();
            m_settingsModel.HostCaptureAudio = m_settingsViewModel.HostCaptureAudio();
            m_settingsModel.HostAllowInputControl = m_settingsViewModel.HostAllowInputControl();
            m_settingsModel.HostCaptureCursor = m_settingsViewModel.HostCaptureCursor();
            m_settingsModel.HostAllowRemoteDriverMgmt = m_settingsViewModel.HostAllowRemoteDriverMgmt();
            m_settingsModel.HostRequireDriverConfirm = m_settingsViewModel.HostRequireDriverConfirm();
            m_settingsModel.HostAllowRemotePower = m_settingsViewModel.HostAllowRemotePower();
            m_settingsModel.HostAllowQuickLaunch = m_settingsViewModel.HostAllowQuickLaunch();
            m_settingsModel.HostAllowFileTransfer = m_settingsViewModel.HostAllowFileTransfer();
            if (m_settingsViewModel.StandaloneFileTransferChanged())
            {
                const bool enabled = m_settingsViewModel.StandaloneFileTransferEnabled();
                m_settingsModel.StandaloneFileTransferEnabled = enabled;
                m_settingsModel.StandaloneFileTransferExplicitlyEnabled = enabled;
            }
            m_settingsModel.HostAllowVirtualKeyboard = m_settingsViewModel.HostAllowVirtualKeyboard();
            m_settingsModel.HostWakeDisplayOnConnect = m_settingsViewModel.HostWakeDisplayOnConnect();
            m_settingsModel.HostDisableEnergySaverDuringSession = m_settingsViewModel.HostDisableEnergySaver();
            m_settingsModel.KeepAwake = m_settingsViewModel.KeepAwake();
            m_settingsModel.HostNotifyOnConnect = m_settingsViewModel.HostNotifyOnConnect();
            m_settingsModel.HostFlashTaskbarOnConnect = m_settingsViewModel.HostFlashTaskbarOnConnect();
            m_settingsModel.HostLockWindowDuringRemote = m_settingsViewModel.HostLockWindowDuringRemote();
            m_settingsModel.HostLockScreenAfterSession = m_settingsViewModel.HostLockScreenAfterSession();
            m_settingsModel.HostPopupWindowOnConnect = m_settingsViewModel.HostPopupWindowOnConnect();
            m_settingsModel.HostPopupWindowOnlyNonSameAccount = m_settingsViewModel.HostPopupWindowOnlyNonSameAccount();
            m_settingsModel.HostUsePrivacyWallpaper = m_settingsViewModel.HostUsePrivacyWallpaper();
            m_settingsModel.EnableSharedClipboard = m_settingsViewModel.EnableSharedClipboard();
            m_settingsModel.SharedClipboardSyncImages = m_settingsViewModel.SharedClipboardImages();
            m_settingsModel.HostAllowPrivacyScreen = m_settingsViewModel.HostAllowPrivacyScreen();
            auto readNumber = [](winrt::hstring const& text, int fallback)
                {
                    try
                    {
                        return std::stoi(std::wstring(text));
                    }
                    catch (...)
                    {
                        return fallback;
                    }
                };
            m_settingsModel.HostMaxWidth = std::clamp(readNumber(m_settingsViewModel.HostMaxWidth(), m_settingsModel.HostMaxWidth), 0, 8192);
            m_settingsModel.HostMaxHeight = std::clamp(readNumber(m_settingsViewModel.HostMaxHeight(), m_settingsModel.HostMaxHeight), 0, 4320);
            m_settingsModel.HostDisplayBehaviorMode = static_cast<::Osmium::Core::HostDisplayBehavior>(
                std::clamp(m_settingsViewModel.HostDisplayBehaviorIndex(), 0, 3));
            m_settingsModel.AutomaticRelayFallback = m_settingsViewModel.AutomaticRelayFallback();
            m_settingsModel.ShowLaunchAnimation = m_settingsViewModel.ShowLaunchAnimation();
            m_settingsModel.HostFixedFrameRate = m_settingsViewModel.HostFixedFrameRate();
            m_settingsModel.HostMaxFps = std::clamp(readNumber(m_settingsViewModel.HostMaxFps(), m_settingsModel.HostMaxFps), 10, 460);
            m_settingsModel.HostMaxBitrateKbps = std::clamp(readNumber(m_settingsViewModel.HostMaxBitrate(), m_settingsModel.HostMaxBitrateKbps), 1000, 500000);
            settings.SaveSettings(m_settingsModel);
            m_settingsViewModel.LoadStandaloneFileTransfer(m_settingsModel.StandaloneFileTransferEnabled,
                                                           m_settingsModel.StandaloneFileTransferExplicitlyEnabled);
            if (m_sleepPrevention) m_sleepPrevention->SetEnabled(m_settingsModel.KeepAwake);
            ApplyUiDisplayMode();
            m_uiDisplayModeInitialized = true;
            UpdateQuickLaunchPolicy();
            if (m_remotePower) m_remotePower->UpdateSettings(m_settingsModel);
            const winrt::hstring policy = m_settingsViewModel.RefreshPolicyIndex() == 0 ? L"ManualOnly" :
                m_settingsViewModel.RefreshPolicyIndex() == 2 ? L"OnAppStartup" : L"AfterEachSession";
            settings.SaveAccessCodeSettings(m_settingsViewModel.FixedAccessCode(), m_settingsViewModel.UseFixedAccessCode(), policy);
            const auto localProfile = settings.ReadLocalProfile();
            UpdateLocalDeviceCard(localProfile);
            ::Osmium::Core::SetAutoStartEnabled(m_settingsViewModel.AutoStart());
            if (m_remoteSessions) m_remoteSessions->UpdateProfile(localProfile);
            if (m_lanRemote) m_lanRemote->UpdateLocalName(
                std::wstring(localProfile.deviceName.c_str(), localProfile.deviceName.size()));
            if (m_remoteSessions) m_remoteSessions->UpdateSettings(m_settingsModel);
            if (m_signaling)
            {
                const auto power = ::Osmium::Core::CollectLocalPowerProfile(localProfile.hostAllowRemotePower);
                m_signaling->UpdateStatus(localProfile.allowRemoteControl, m_settingsModel.AllowStandaloneFiles(localProfile.allowRemoteControl),
                                          power.allowRemotePower, localProfile.hostAllowQuickLaunch,
                                          localProfile.deviceName, power.macAddresses, power.broadcastAddresses, power.wolReady);
            }
            if (m_settingsViewModel.ServiceAutoStart() != ::Osmium::Core::IsServiceAutoStartEnabled())
                RequestServiceAutoStart(m_settingsViewModel.ServiceAutoStart(), settings);
            ApplyThemeToManagedWindows();
            if (!m_settingsViewModel.LanguageRestartRequired()) m_window.NavigateTo(L"Overview");
            m_overviewViewModel.Status(L"Settings saved");
        }
        catch (winrt::hresult_error const& error)
        {
            ShowErrorDialog(error.message());
        }
    }

    void App::SaveHostDisplayBehavior()
    {
        if (!m_identityInitialized || m_exiting) return;
        const auto previous = m_settingsModel.HostDisplayBehaviorMode;
        const auto mode = static_cast<::Osmium::Core::HostDisplayBehavior>(
            std::clamp(m_settingsViewModel.HostDisplayBehaviorIndex(), 0, 3));
        if (mode == previous) return;
        if ((m_remoteSessions && m_remoteSessions->IsHostStreaming()) || ::Osmium::Core::IsServiceHostStreaming())
        {
            m_settingsViewModel.HostDisplayBehaviorIndex(static_cast<std::int32_t>(previous));
            return;
        }

        try
        {
            const ::Osmium::Core::SettingsService service(::Osmium::Core::ExecutableDirectory());
            auto settings = service.ReadSettings();
            settings.HostDisplayBehaviorMode = mode;
            service.SaveSettings(settings);
            m_settingsModel.HostDisplayBehaviorMode = mode;
            if (m_remoteSessions)
            {
                try
                {
                    m_remoteSessions->UpdateSettings(settings);
                }
                catch (...)
                {
                    if (m_logging) m_logging->Warn("Could not update the remote session host display behavior");
                }
            }
        }
        catch (...)
        {
            m_settingsViewModel.HostDisplayBehaviorIndex(static_cast<std::int32_t>(previous));
            ShowErrorDialog(::Osmium::Core::LocalizationService::GetString(L"Settings_HostDisplayBehaviorSaveFailed"));
        }
    }

    void App::Refresh()
    {
        m_overviewViewModel.HasDeviceId(false);
        m_deviceId.clear();
        try
        {
            const ::Osmium::Core::SettingsService settings(::Osmium::Core::ExecutableDirectory());
            if (!m_identityInitialized)
            {
                settings.EnsureIdentity();
                m_identityInitialized = true;
            }
            if (!m_logging) m_logging = std::make_unique<::Osmium::Core::LoggingService>(settings.DataDirectory());
            const auto profile = settings.ReadLocalProfile();
            if (m_lanRemote) m_lanRemote->UpdateLocalName(std::wstring(profile.deviceName.c_str(), profile.deviceName.size()));
            m_settingsModel = settings.ReadSettings();
            if (!m_uiDisplayModeInitialized)
            {
                ApplyUiDisplayMode();
                m_uiDisplayModeInitialized = true;
            }
            if (!m_energySaverRestoreDone)
            {
                ::Osmium::Core::WindowsEnergySaverSession::RestorePending(settings.DataDirectory(), *m_logging);
                m_energySaverRestoreDone = true;
            }
            if (!m_sleepPrevention)
            {
                try
                {
                    m_sleepPrevention = std::make_unique<::Osmium::Core::WindowsSleepPrevention>(L"Osmium", *m_logging);
                    m_sleepPrevention->SetEnabled(m_settingsModel.KeepAwake);
                }
                catch (std::exception const& error)
                {
                    m_logging->Warn(std::format("Could not start sleep prevention: {}", error.what()));
                }
            }
            m_fileTransferViewModel.ParallelismIndex(std::clamp(m_settingsModel.ParallelFileTransfers, 1, ::Osmium::Core::FileWorkspaceQueue::MaxParallelFiles) - 1);
            RefreshRecentSessions();
            RefreshLocalizedState();
            InitializeAccount();
            RefreshOAuthProviders();
            StartLtokenRefresh();
            if (!m_signaling)
            {
                m_signaling = std::make_unique<::Osmium::Core::SignalingClient>(*m_logging);
                const auto dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
                m_account->SetLtokenChangedHandler([weak = get_weak(), dispatcher](std::wstring_view token)
                                                   {
                                                       if (!dispatcher) return;
                                                       std::wstring snapshot(token);
                                                       static_cast<void>(dispatcher.TryEnqueue([weak, token = std::move(snapshot)]
                                                                                               {
                                                                                                   if (auto app = weak.get(); app && !app->m_exiting && app->m_signaling)
                                                                                                       app->m_signaling->UpdateAuthToken(token);
                                                                                               }));
                                                   });
                m_signaling->SetMessageHandler([weak = get_weak(), dispatcher](
                    winrt::Windows::Data::Json::JsonObject const& message)
                    {
                        const auto type = message.GetNamedString(L"type", L"unknown");
                        if (auto app = weak.get()) app->HandleRemotePowerMessage(message);
                        if (!dispatcher) return;
                        dispatcher.TryEnqueue([weak, type, message]
                                              {
                                                  if (auto app = weak.get())
                                                  {
                                                      if (type == L"announcement_push") app->HandleAnnouncementMessage(message);
                                                      else if (type == L"quick_launch_browse_req" || type == L"quick_launch_validate_req" || type == L"quick_launch_start_req" || type == L"quick_launch_cancel") app->HandleQuickLaunchMessage(message);
                                                      else if (type == L"registered")
                                                      {
                                                          app->SyncSignalingDeviceIdentity();
                                                          app->m_accountViewModel.AccountStatus(L"Connected to signaling server");
                                                          if (app->m_signaling && app->m_signaling->IsAccountAuthenticated()) app->RefreshAccountDevices();
                                                          else app->RefreshSignalingAuthIfNeeded();
                                                      }
                                                      else if (type == L"auth_updated")
                                                      {
                                                          app->m_accountViewModel.AccountStatus(L"Account authentication updated");
                                                          if (app->m_signaling && app->m_signaling->IsAccountAuthenticated()) app->RefreshAccountDevices();
                                                          else app->RefreshSignalingAuthIfNeeded();
                                                      }
                                                      else if (type == L"account_revoked")
                                                      {
                                                          if (app->m_account)
                                                          {
                                                              try
                                                              {
                                                                  app->m_account->HandleRemoteRevoked();
                                                              }
                                                              catch (std::exception const& error)
                                                              {
                                                                  if (app->m_logging) app->m_logging->Warn(
                                                                      "Could not persist the revoked account session: " + std::string(error.what()));
                                                              }
                                                              catch (...)
                                                              {
                                                                  if (app->m_logging) app->m_logging->Warn("Could not persist the revoked account session");
                                                              }
                                                          }
                                                          app->OnAccountAuthenticated();
                                                          app->m_accountViewModel.AccountStatus(
                                                              ::Osmium::Core::LocalizationService::GetString(L"Acc_ErrAuthRequired"));
                                                          if (app->m_logging) app->m_logging->Warn("Signaling account was revoked by the server");
                                                      }
                                                      else if (type == L"connect_challenge") app->m_accountViewModel.AccountStatus(L"Incoming remote connection challenge");
                                                      else if (type == L"connect_reject") app->m_accountViewModel.AccountStatus(L"Remote connection rejected");
                                                      else if (type == L"bridge_ready") app->m_accountViewModel.AccountStatus(L"Remote transport bridge ready");
                                                      else if (type == L"quick_launch_start_res") app->HandleQuickLaunchStartResponse(message);
                                                      else if (type == L"quick_launch_apps_sync") app->RefreshQuickLaunchApps();
                                                      else if (type == L"account_devices_sync") app->HandleAccountDeviceSync(message);
                                                      else if (type == L"quick_launch_browse_res") app->HandleQuickLaunchBrowseResponse(message);
                                                      else if (type == L"quick_launch_validate_res") app->HandleQuickLaunchValidateResponse(message);
                                                  }
                                              });
                    });
                if (!m_engine) m_engine = std::make_unique<::Osmium::Core::Engine>(&LogNative);
                EnsureWallpaperStore();
                m_remoteSessions = std::make_unique<::Osmium::Core::RemoteSessionCoordinator>(
                    *m_engine, *m_signaling, *m_account, settings, *m_logging, *m_wallpapers);
                ConfigureHostDriverApproval();
                m_lanRemote = std::make_shared<::Osmium::Core::LanRemoteService>(
                    ::Osmium::Core::ExecutableDirectory(), settings.DataDirectory(), *m_remoteSessions, *m_logging,
                    std::wstring(profile.deviceName.c_str(), profile.deviceName.size()));
                winrt::get_self<winrt::Osmium::UI::Xaml::View::Windows::implementation::MainWindow>(m_window)->SetLanRemoteService(m_lanRemote);
                m_remoteSessions->SetLanAccessApprovalHandler([weak = get_weak(), dispatcher](
                    std::wstring const& peerName, std::wstring const& peerAddress,
                    ::Osmium::Core::LanDeadline deadline, std::stop_token cancellation)
                    {
                        if (cancellation.stop_requested() || !dispatcher) return false;
                        auto result = std::make_shared<std::promise<bool>>();
                        auto response = result->get_future();
                        std::stop_callback cancellationCallback(cancellation, [result]
                                                                {
                                                                    try
                                                                    {
                                                                        result->set_value(false);
                                                                    }
                                                                    catch (...)
                                                                    {
                                                                    }
                                                                });
                        if (!dispatcher.TryEnqueue([weak, peerName, peerAddress, deadline, cancellation, result]
                                                   {
                                                       if (auto app = weak.get()) app->ShowLanAccessApproval(peerName, peerAddress, deadline,
                                                                                                             cancellation, result);
                                                       else
                                                       {
                                                           try
                                                           {
                                                               result->set_value(false);
                                                           }
                                                           catch (...)
                                                           {
                                                           }
                                                       }
                                                   })) return false;
                        try
                        {
                            if (response.wait_until(deadline) != std::future_status::ready) return false;
                            return response.get();
                        }
                        catch (...)
                        {
                            return false;
                        }
                    });
                RefreshConnectCooldown();
                m_quickLaunchHost = std::make_unique<::Osmium::Core::QuickLaunchHostService>(*m_signaling, *m_remoteSessions, *m_logging);
                m_quickLaunchHost->UpdatePolicy(m_account->IsLoggedIn() && !m_account->IsLocked() ? m_account->UserId() : std::wstring{},
                                                std::wstring(profile.deviceId), profile.hostAllowQuickLaunch, profile.allowRemoteControl);
                m_fileWorkspaceQueue = std::make_unique<::Osmium::Core::FileWorkspaceQueue>(
                    [weak = get_weak()](::Osmium::Core::FileJobInput const& input,
                                        std::function<void(std::int64_t)> const& progress,
                                        std::function<void(std::wstring)> const& destination, std::stop_token cancellation)
                    {
                        auto app = weak.get();
                        if (!app || !app->m_remoteSessions) throw ::Osmium::Core::FileWorkspaceException("session");
                        if (input.Upload)
                        {
                            auto remotePath = app->m_remoteSessions->UploadWorkspaceFile(
                                input.SessionId, std::filesystem::path(input.Source), input.Target, input.Size, progress, cancellation);
                            destination(remotePath);
                            return remotePath;
                        }
                        auto target = std::filesystem::path(input.Target);
                        auto localPath = app->m_remoteSessions->DownloadWorkspaceFile(
                            input.SessionId, input.Source, target.parent_path(), input.Size, progress, cancellation,
                            target.filename().native());
                        destination(localPath.wstring());
                        return localPath.wstring();
                    }, std::clamp(m_settingsModel.ParallelFileTransfers, 1, ::Osmium::Core::FileWorkspaceQueue::MaxParallelFiles));

                const auto sessionDispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
                m_remoteSessions->SetClientWindowHandler([weak = get_weak(), dispatcher = sessionDispatcher](std::wstring const& id)
                                                         {
                                                             return dispatcher && dispatcher.TryEnqueue([weak, id]
                                                                                                        {
                                                                                                            auto session = ::Osmium::Core::EmbeddedClientSession::Find(id);
                                                                                                            if (!session || session->StopRequested()) return;
                                                                                                            auto app = weak.get();
                                                                                                            if (!app || app->m_exiting)
                                                                                                            {
                                                                                                                session->RequestStop();
                                                                                                                return;
                                                                                                            }
                                                                                                            const auto existing = app->m_clientSessionWindows.find(id);
                                                                                                            const bool usePendingWindow = !session->IsLan() &&
                                                                                                                app->m_remoteConnectionWindowPending && app->m_pendingRemoteConnectionWindow;
                                                                                                            winrt::Osmium::UI::Xaml::View::Windows::RemoteSessionWindow window{ nullptr };
                                                                                                            if (usePendingWindow) window = app->m_pendingRemoteConnectionWindow;
                                                                                                            else if (existing != app->m_clientSessionWindows.end()) window = existing->second;
                                                                                                            if (!window)
                                                                                                            {
                                                                                                                window = winrt::Osmium::UI::Xaml::View::Windows::RemoteSessionWindow{};
                                                                                                                app->PrepareRemoteSessionWindow(window);
                                                                                                            }
                                                                                                            try
                                                                                                            {
                                                                                                                if (!window.AttachSession(winrt::hstring(id)))
                                                                                                                {
                                                                                                                    session->RequestStop();
                                                                                                                    window.Close();
                                                                                                                    return;
                                                                                                                }
                                                                                                                const auto remoteWindow = winrt::Microsoft::UI::GetWindowFromWindowId(window.AppWindow().Id());
                                                                                                                if (app->m_remoteSessions)
                                                                                                                    app->m_remoteSessions->SetClientSessionWindowHandle(id,
                                                                                                                                                                        reinterpret_cast<std::uintptr_t>(remoteWindow));
                                                                                                                app->m_clientSessionWindows.insert_or_assign(id, window);
                                                                                                                if (usePendingWindow)
                                                                                                                {
                                                                                                                    app->m_pendingRemoteConnectionWindow = nullptr;
                                                                                                                    app->m_remoteConnectionWindowPending = false;
                                                                                                                    if (app->m_activeConnectSessionId == id) app->m_activeConnectSessionId.clear();
                                                                                                                    app->m_remoteConnectViewModel.IsConnecting(false);
                                                                                                                }
                                                                                                                const bool hasPrimaryWindow = app->m_remoteSessionWindow &&
                                                                                                                    std::ranges::any_of(app->m_clientSessionWindows, [&](auto const& entry)
                                                                                                                                        {
                                                                                                                                            return entry.second == app->m_remoteSessionWindow;
                                                                                                                                        });
                                                                                                                if (usePendingWindow || !hasPrimaryWindow) app->m_remoteSessionWindow = window;
                                                                                                                if (session->IsLan() && app->m_window)
                                                                                                                    winrt::get_self<winrt::Osmium::UI::Xaml::View::Windows::implementation::MainWindow>(app->m_window)
                                                                                                                    ->LanClientWindowOpened(session->DeviceId());
                                                                                                                if (app->m_bossKeyHidden)
                                                                                                                {
                                                                                                                    window.SetBossKeyHidden(true);
                                                                                                                    window.AppWindow().Hide();
                                                                                                                    app->m_bossKeyWindows.push_back(
                                                                                                                        winrt::Microsoft::UI::GetWindowFromWindowId(window.AppWindow().Id()));
                                                                                                                }
                                                                                                                window.Activated([weak, id](auto const&,
                                                                                                                                            winrt::Microsoft::UI::Xaml::WindowActivatedEventArgs const& args)
                                                                                                                                 {
                                                                                                                                     if (auto owner = weak.get())
                                                                                                                                     {
                                                                                                                                         if (args.WindowActivationState() == winrt::Microsoft::UI::Xaml::WindowActivationState::Deactivated)
                                                                                                                                         {
                                                                                                                                             if (owner->m_remoteSessions)
                                                                                                                                                 owner->m_remoteSessions->RememberClientClipboardDeactivation(id);
                                                                                                                                             if (owner->m_activeClipboardSessionId == id)
                                                                                                                                             {
                                                                                                                                                 owner->m_activeClipboardSessionId.clear();
                                                                                                                                                 owner->m_clipboardSyncSessionId.clear();
                                                                                                                                                 owner->m_lastClipboardSequence = 0;
                                                                                                                                                 owner->m_lastClipboardConfigSequence = 0;
                                                                                                                                             }
                                                                                                                                         }
                                                                                                                                         else owner->m_activeClipboardSessionId = id;
                                                                                                                                     }
                                                                                                                                 });
                                                                                                                window.Closed([weak, id](auto const& sender, auto const&)
                                                                                                                              {
                                                                                                                                  if (auto owner = weak.get())
                                                                                                                                  {
                                                                                                                                      owner->CloseRemoteTerminal(id);
                                                                                                                                      if (owner->m_activeClipboardSessionId == id)
                                                                                                                                      {
                                                                                                                                          owner->m_activeClipboardSessionId.clear();
                                                                                                                                          owner->m_clipboardSyncSessionId.clear();
                                                                                                                                      }
                                                                                                                                      const auto found = owner->m_clientSessionWindows.find(id);
                                                                                                                                      if (found != owner->m_clientSessionWindows.end() && found->second == sender)
                                                                                                                                          owner->m_clientSessionWindows.erase(found);
                                                                                                                                      if (owner->m_remoteSessionWindow == sender)
                                                                                                                                      {
                                                                                                                                          owner->m_remoteSessionWindow = nullptr;
                                                                                                                                          if (!owner->m_clientSessionWindows.empty())
                                                                                                                                              owner->m_remoteSessionWindow = owner->m_clientSessionWindows.begin()->second;
                                                                                                                                      }
                                                                                                                                      try
                                                                                                                                      {
                                                                                                                                          const auto preferences = ::Osmium::Core::SettingsService(::Osmium::Core::ExecutableDirectory()).ReadSettings();
                                                                                                                                          owner->m_settingsModel = preferences;
                                                                                                                                          if (owner->m_remoteSessions) owner->m_remoteSessions->UpdateSettings(preferences);
                                                                                                                                      }
                                                                                                                                      catch (...)
                                                                                                                                      {
                                                                                                                                      }
                                                                                                                                  }
                                                                                                                              });
                                                                                                                if (!app->m_bossKeyHidden) window.Activate();
                                                                                                                if (!session->IsLan()) app->RememberRemoteSession(session->DeviceId());
                                                                                                            }
                                                                                                            catch (...)
                                                                                                            {
                                                                                                                session->RequestStop();
                                                                                                                try
                                                                                                                {
                                                                                                                    window.Close();
                                                                                                                }
                                                                                                                catch (...)
                                                                                                                {
                                                                                                                }
                                                                                                            }
                                                                                                        });
                                                         });
                m_remoteSessions->SetClientFinishedHandler([weak = get_weak(), dispatcher](std::wstring const& id, std::wstring const& error)
                                                           {
                                                               if (dispatcher) dispatcher.TryEnqueue([weak, id, error]
                                                                                                     {
                                                                                                         if (auto app = weak.get(); app && !app->m_exiting)
                                                                                                         {
                                                                                                             app->CloseRemoteTerminal(id);
                                                                                                             if (app->m_activeClipboardSessionId == id)
                                                                                                             {
                                                                                                                 app->m_activeClipboardSessionId.clear();
                                                                                                                 app->m_clipboardSyncSessionId.clear();
                                                                                                             }
                                                                                                             if (app->m_activeConnectSessionId == id)
                                                                                                             {
                                                                                                                 app->m_activeConnectSessionId.clear();
                                                                                                                 app->m_remoteConnectViewModel.IsConnecting(false);
                                                                                                             }
                                                                                                             if (app->m_workspaceConnectionId == id)
                                                                                                             {
                                                                                                                 app->m_workspaceConnectionId.clear();
                                                                                                                 app->m_workspaceConnectionFailed = true;
                                                                                                                 app->m_workspaceConnectionError = error;
                                                                                                                 app->RefreshWorkspaceConnection();
                                                                                                             }
                                                                                                             app->RefreshPeerDetails();
                                                                                                         }
                                                                                                     });
                                                           });
                m_remoteSessions->SetStateHandler([weak = get_weak(), dispatcher](std::wstring const& state)
                                                  {
                                                      if (dispatcher) dispatcher.TryEnqueue([weak, state]
                                                                                            {
                                                                                                if (auto app = weak.get())
                                                                                                {
                                                                                                    app->m_remoteConnectViewModel.Status(state);
                                                                                                    if (app->m_remoteConnectionWindowPending && app->m_pendingRemoteConnectionWindow)
                                                                                                        app->m_pendingRemoteConnectionWindow.ReportConnectionStage(hstring(state));
                                                                                                    if (app->m_trayIcon) app->m_trayIcon.SetTooltip(L"Osmium · " + state);
                                                                                                    app->UpdateHostSessionUi();
                                                                                                    app->UpdateQuickLaunchAppPresentation();
                                                                                                }
                                                                                            });
                                                  });
                m_remoteSessions->SetTemporaryAccessCodeChangedHandler(
                    [weak = get_weak(), dispatcher](::Osmium::Core::LocalProfile profile)
                    {
                        // The coordinator refreshes its own profile on the signaling worker; only the
                        // overview view model crosses back to the UI dispatcher.
                        if (dispatcher) dispatcher.TryEnqueue([weak, profile = std::move(profile)]
                                                              {
                                                                  if (auto app = weak.get())
                                                                      app->UpdateLocalDeviceCard(profile);
                                                              });
                    });
                m_remoteSessions->SetApprovalHandler([weak = get_weak(), dispatcher](
                    std::wstring const& deviceName, std::wstring const& deviceId)
                    {
                        if (!dispatcher) return false;
                        auto result = std::make_shared<std::promise<bool>>();
                        auto future = result->get_future();
                        if (!dispatcher.TryEnqueue([weak, deviceName, deviceId, result]
                                                   {
                                                       if (auto app = weak.get()) app->ShowIncomingSessionApproval(deviceName, deviceId, result);
                                                       else try
                                                       {
                                                           result->set_value(false);
                                                       }
                                                       catch (...)
                                                       {
                                                       }
                                                   })) return false;
                        if (future.wait_for(std::chrono::seconds(60)) != std::future_status::ready) return false;
                        return future.get();
                    });
                m_remoteSessions->SetPortMappingApprovalHandler([weak = get_weak(), dispatcher](
                    std::wstring_view address, int port, std::stop_token cancellation)
                    {
                        if (!dispatcher || cancellation.stop_requested()) return false;
                        auto result = std::make_shared<std::promise<bool>>();
                        auto future = result->get_future();
                        const auto target = std::wstring(address);
                        if (!dispatcher.TryEnqueue([weak, target, port, result]
                                                   {
                                                       if (auto app = weak.get()) app->ShowPortMappingApproval(target, port, result);
                                                       else try
                                                       {
                                                           result->set_value(false);
                                                       }
                                                       catch (...)
                                                       {
                                                       }
                                                   })) return false;
                        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(55);
                        while (future.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready)
                            if (cancellation.stop_requested() || std::chrono::steady_clock::now() >= deadline) return false;
                        return future.get();
                    });
                m_remoteSessions->SetShellApprovalHandler([weak = get_weak(), dispatcher](
                    std::wstring const& peerName, bool direct, std::stop_token cancellation)
                    {
                        if (!dispatcher || cancellation.stop_requested()) return false;
                        std::stop_source approval;
                        std::stop_callback cancelRequest(cancellation, [&approval]
                                                         {
                                                             approval.request_stop();
                                                         });
                        auto result = std::make_shared<std::promise<bool>>();
                        auto future = result->get_future();
                        const auto approvalToken = approval.get_token();
                        if (!dispatcher.TryEnqueue([weak, peerName, direct, approvalToken, result]
                                                   {
                                                       if (auto app = weak.get())
                                                           app->ShowShellApproval(peerName, direct, approvalToken, result);
                                                       else try
                                                       {
                                                           result->set_value(false);
                                                       }
                                                       catch (...)
                                                       {
                                                       }
                                                   })) return false;
                        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(55);
                        while (future.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready)
                        {
                            if (cancellation.stop_requested() || std::chrono::steady_clock::now() >= deadline)
                            {
                                approval.request_stop();
                                return false;
                            }
                        }
                        return future.get() && !cancellation.stop_requested();
                    });
                m_remotePower = std::make_unique<::Osmium::Core::RemotePowerService>(m_settingsModel, *m_account, *m_logging,
                                                                                     [weak = get_weak()]
                                                                                     {
                                                                                         if (auto app = weak.get(); app && app->m_remoteSessions) app->m_remoteSessions->StopHostSessions();
                                                                                     });
                m_signaling->Start(settings, m_account->CurrentLtoken());
                RefreshSignalingAuthIfNeeded();
                FetchStartupAnnouncements();
            }
            else
            {
                const auto power = ::Osmium::Core::CollectLocalPowerProfile(profile.hostAllowRemotePower);
                m_signaling->UpdateStatus(profile.allowRemoteControl, m_settingsModel.AllowStandaloneFiles(profile.allowRemoteControl),
                                          power.allowRemotePower, profile.hostAllowQuickLaunch,
                                          profile.deviceName, power.macAddresses, power.broadcastAddresses, power.wolReady);
            }
            m_settingsModel = settings.ReadSettings();
            // Language and theme belong to settings.json; local device identity data must not be a second source
            // of truth for appearance preferences.
            // 语言和主题以 settings.json 为准，避免本机身份资料中的旧副本覆盖当前设置。
            m_settingsViewModel.LanguageIndex(m_settingsModel.Language == L"zh-CN" ? 1 : m_settingsModel.Language == L"en-US" ? 2 : 0);
            m_settingsViewModel.ThemeIndex(m_settingsModel.UiTheme == ::Osmium::Core::AppThemePreference::Dark ? 1 :
                                           m_settingsModel.UiTheme == ::Osmium::Core::AppThemePreference::System ? 2 : 0);
            m_settingsViewModel.UiDisplayModeIndex(static_cast<std::int32_t>(m_settingsModel.UiDisplayMode));
            m_appearancePreferencesInitialized = true;
            LoadAdvancedSettingsViewModel();
            ApplyThemeToManagedWindows();
            if (m_remotePower) m_remotePower->UpdateSettings(m_settingsModel);
            if (m_remoteSessions) m_remoteSessions->UpdateSettings(m_settingsModel);
            m_settingsViewModel.AutoStart(::Osmium::Core::IsAutoStartEnabled());
            m_settingsViewModel.ServiceAutoStart(::Osmium::Core::IsServiceAutoStartEnabled());
            m_settingsViewModel.CloseToTray(m_settingsModel.CloseToTray);
            m_settingsViewModel.HideToTrayOnMinimize(m_settingsModel.HideToTrayOnMinimize);
            m_settingsViewModel.ShowSameAccountDevicesInSidebar(m_settingsModel.ShowSameAccountDevicesInSidebar);
            m_settingsViewModel.ShowLocalDeviceInSidebar(m_settingsModel.ShowLocalDeviceInSidebar);
            m_settingsViewModel.ConnectionModeIndex(static_cast<int>(m_settingsModel.ConnectionMode));
            m_settingsViewModel.AutomaticRelayFallback(m_settingsModel.AutomaticRelayFallback);
            m_settingsViewModel.ShowLaunchAnimation(m_settingsModel.ShowLaunchAnimation);
            m_settingsViewModel.BossKeyText(hstring(::Osmium::Core::BossKeyController::Format(
                m_settingsModel.BossKeyModifiers, m_settingsModel.BossKeyVirtualKey)));
            m_settingsViewModel.AllowRemoteControl(m_settingsModel.AllowRemoteControl);
            m_settingsViewModel.RequireApproval(m_settingsModel.RequireApprovalDialog);
            m_settingsViewModel.EnableEncryption(m_settingsModel.EnableEncryption);
            m_settingsViewModel.HostCaptureAudio(m_settingsModel.HostCaptureAudio);
            m_settingsViewModel.HostAllowInputControl(m_settingsModel.HostAllowInputControl);
            m_settingsViewModel.HostCaptureCursor(m_settingsModel.HostCaptureCursor);
            m_settingsViewModel.HostAllowRemoteDriverMgmt(m_settingsModel.HostAllowRemoteDriverMgmt);
            m_settingsViewModel.HostRequireDriverConfirm(m_settingsModel.HostRequireDriverConfirm);
            m_settingsViewModel.HostAllowRemotePower(m_settingsModel.HostAllowRemotePower);
            m_settingsViewModel.HostAllowQuickLaunch(m_settingsModel.HostAllowQuickLaunch);
            m_settingsViewModel.HostAllowFileTransfer(m_settingsModel.HostAllowFileTransfer);
            m_settingsViewModel.LoadStandaloneFileTransfer(m_settingsModel.StandaloneFileTransferEnabled,
                                                           m_settingsModel.StandaloneFileTransferExplicitlyEnabled);
            m_settingsViewModel.HostAllowVirtualKeyboard(m_settingsModel.HostAllowVirtualKeyboard);
            m_settingsViewModel.HostWakeDisplayOnConnect(m_settingsModel.HostWakeDisplayOnConnect);
            m_settingsViewModel.HostDisableEnergySaver(m_settingsModel.HostDisableEnergySaverDuringSession);
            m_settingsViewModel.KeepAwake(m_settingsModel.KeepAwake);
            m_settingsViewModel.HostNotifyOnConnect(m_settingsModel.HostNotifyOnConnect);
            m_settingsViewModel.HostFlashTaskbarOnConnect(m_settingsModel.HostFlashTaskbarOnConnect);
            m_settingsViewModel.HostLockWindowDuringRemote(m_settingsModel.HostLockWindowDuringRemote);
            m_settingsViewModel.HostLockScreenAfterSession(m_settingsModel.HostLockScreenAfterSession);
            m_settingsViewModel.HostPopupWindowOnConnect(m_settingsModel.HostPopupWindowOnConnect);
            m_settingsViewModel.HostPopupWindowOnlyNonSameAccount(
                m_settingsModel.HostPopupWindowOnConnect && m_settingsModel.HostPopupWindowOnlyNonSameAccount);
            m_settingsViewModel.HostUsePrivacyWallpaper(m_settingsModel.HostUsePrivacyWallpaper);
            m_settingsViewModel.EnableSharedClipboard(m_settingsModel.EnableSharedClipboard);
            m_settingsViewModel.SharedClipboardImages(m_settingsModel.SharedClipboardSyncImages);
            m_settingsViewModel.HostAllowPrivacyScreen(m_settingsModel.HostAllowPrivacyScreen);
            m_settingsViewModel.HostMaxWidth(std::to_wstring(m_settingsModel.HostMaxWidth));
            m_settingsViewModel.HostMaxHeight(std::to_wstring(m_settingsModel.HostMaxHeight));
            m_settingsViewModel.HostMaxFps(std::to_wstring(m_settingsModel.HostMaxFps));
            m_settingsViewModel.HostFixedFrameRate(m_settingsModel.HostFixedFrameRate);
            m_settingsViewModel.HostDisplayBehaviorIndex(static_cast<std::int32_t>(m_settingsModel.HostDisplayBehaviorMode));
            m_settingsViewModel.HostMaxBitrate(std::to_wstring(m_settingsModel.HostMaxBitrateKbps));
            m_settingsViewModel.FixedAccessCode(profile.fixedAccessCode);
            m_settingsViewModel.UseFixedAccessCode(profile.useFixedAccessCode);
            m_settingsViewModel.RefreshPolicyIndex(profile.refreshPolicy == L"ManualOnly" ? 0 :
                                                   profile.refreshPolicy == L"OnAppStartup" ? 2 : 1);
            std::wstring info = L"Version " + ::Osmium::Core::AppVersionInfo::Current();
            info += L" · " + ::Osmium::Core::AppVersionInfo::BuildIdentifier();
            m_overviewViewModel.DeviceName(profile.deviceName);
            if (!profile.deviceId.empty())
            {
                m_deviceId = profile.deviceId;
                m_overviewViewModel.HasDeviceId(true);
            }
            RefreshQuickLaunchEligibleHosts();
            RefreshSidebarNavigation();
            UpdateLocalDeviceCard(profile);
            m_accountViewModel.AccountEmail(m_account->Email());
            m_accountViewModel.AccountUsername(m_account->Username());
            m_accountViewModel.IsSignedIn(m_account->IsLoggedIn());
            m_accountViewModel.AccountStatus(m_account->IsLoggedIn()
                                             ? L"Signed in as " + (m_account->Username().empty() ? m_account->Email() : m_account->Username())
                                             : L"Not signed in");
            m_overviewViewModel.ProfileText(winrt::hstring(info));
        }
        catch (winrt::hresult_error const& error)
        {
            m_overviewViewModel.ProfileText(L"Could not read the local profile. " + error.message());
        }
        catch (std::filesystem::filesystem_error const&)
        {
            m_overviewViewModel.ProfileText(L"Could not read the local profile.");
        }

        try
        {
            if (!m_engine) m_engine = std::make_unique<::Osmium::Core::Engine>(&LogNative);
            m_overviewViewModel.Status(m_engine->DeviceSummary());
            m_settingsViewModel.SystemServiceStatus(m_engine->IsSystemServiceRunning()
                                                    ? L"Windows service is installed and running" : L"Windows service is not running");
        }
        catch (winrt::hresult_error const& error)
        {
            m_overviewViewModel.Status(L"Could not read local devices. " + error.message());
        }
    }

    void App::StartLtokenRefresh()
    {
        if (m_ltokenRefreshStarted || !m_window) return;
        m_ltokenRefreshStarted = true;
        const auto dispatcher = m_window.DispatcherQueue();
        if (!dispatcher)
        {
            m_ltokenRefreshStarted = false;
            return;
        }
        // Recheck the account token periodically, matching EngineService's six-minute refresh cadence.
        // 定时刷新避免登录令牌过期后信令连接仍在线但失去同账户认证。
        m_ltokenRefreshTimer = dispatcher.CreateTimer();
        m_ltokenRefreshTimer.Interval(std::chrono::minutes(6));
        m_ltokenRefreshTimer.IsRepeating(true);
        m_ltokenRefreshTimer.Tick([weak = get_weak()](auto const&, auto const&)
                                  {
                                      if (auto self = weak.get()) self->RefreshSignalingAuthIfNeeded();
                                  });
        m_ltokenRefreshTimer.Start();
    }

    void App::RefreshSignalingAuthIfNeeded()
    {
        if (m_exiting || m_ltokenRefreshInProgress || !m_account || !m_signaling ||
            !m_account->IsLoggedIn() || m_account->IsLocked()) return;
        if (m_signaling->IsAccountDeviceIdentityRejected()) return;

        const bool signalingUnauthenticated = m_signaling->IsConnected() && !m_signaling->IsAccountAuthenticated();
        if (signalingUnauthenticated && m_signaling->IsAccountAuthUpdatePending()) return;
        if (!m_account->IsLtokenExpiringSoon() && !signalingUnauthenticated) return;

        const auto now = GetTickCount64();
        if (signalingUnauthenticated && m_lastWsAuthRotateTickMs && now - m_lastWsAuthRotateTickMs < 15000) return;
        m_lastWsAuthRotateTickMs = now;
        m_ltokenRefreshInProgress = true;
        const auto dispatcher = m_window.DispatcherQueue();
        if (!dispatcher)
        {
            m_ltokenRefreshInProgress = false;
            return;
        }

        // AccountApiClient performs synchronous I/O; rotate off the UI thread, then update SignalingClient on the UI dispatcher.
        // ltoken（登录令牌）过期或 WebSocket 认证失效时都要刷新，恢复设备在线推送和同账户认证。
        std::thread([weak = get_weak(), dispatcher]
                    {
                        bool refreshed{};
                        if (auto self = weak.get())
                        {
                            try
                            {
                                const WorkerApartment apartment;
                                const auto result = self->m_account->RefreshLtoken();
                                refreshed = result.ok && self->m_account->IsLoggedIn();
                            }
                            catch (std::exception const& error)
                            {
                                if (self->m_logging) self->m_logging->Warn(std::string("Signaling auth refresh failed: ") + error.what());
                            }
                            catch (...)
                            {
                                if (self->m_logging) self->m_logging->Warn("Signaling auth refresh failed with an unknown error");
                            }
                        }

                        static_cast<void>(dispatcher.TryEnqueue([weak, refreshed]
                                                                {
                                                                    if (auto app = weak.get())
                                                                    {
                                                                        app->m_ltokenRefreshInProgress = false;
                                                                        if (app->m_exiting) return;
                                                                        if (!app->m_account || !app->m_account->IsLoggedIn())
                                                                        {
                                                                            app->OnAccountAuthenticated();
                                                                            return;
                                                                        }
                                                                        if (!refreshed || app->m_account->CurrentLtoken().empty()) return;
                                                                        app->RefreshAccountDevices();
                                                                    }
                                                                }));
                    }).detach();
    }
}
