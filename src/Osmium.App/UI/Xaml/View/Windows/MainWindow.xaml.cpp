#include "XamlWorkaround.h"
#include "UI/Xaml/View/Windows/MainWindow.xaml.h"
#include "ViewModels/LanDevicesViewModel.h"
#include "Generated Files/UI/Xaml/View/Windows/MainWindow.xaml.g.hpp"
#if __has_include("UI/Xaml/View/Windows/MainWindow.g.cpp")
#include "UI/Xaml/View/Windows/MainWindow.g.cpp"
#endif

import std;
import winrt_base;
import Osmium.Helpers.WindowExBase;
import winrt.Microsoft.UI.Dispatching;
import winrt.Microsoft.UI.Xaml;
import winrt.Microsoft.UI.Xaml.Media;
import winrt.Microsoft.UI.Xaml.Media.Imaging;
import winrt.Osmium.UI.Xaml.Control;
import winrt.Microsoft.UI.Xaml.Automation;
import winrt.Windows.UI;
import winrt.Windows.Foundation;
import winrt.Microsoft.UI.Windowing;
import winrt.Microsoft.UI;
import winrtplus.Microsoft.UI.Interop;
import Osmium.Core.ImmersiveWindowService;
import Osmium.Core.LocalizationService;
import Osmium.UI.Shell.PopupCornerHelper;

namespace winrt::Osmium::UI::Xaml::View::Windows::implementation
{
    using ::Osmium::Core::LocalizationService;
    using namespace winrt;
    using namespace Microsoft::UI::Xaml;
    using namespace Microsoft::UI::Xaml::Controls;
    using namespace Microsoft::UI::Xaml::Data;
    using winrt::Windows::Foundation::EventHandler;
    using winrt::Windows::Foundation::IInspectable;

    namespace
    {
        void ApplySidebarLabel(NavigationViewItem const& item, hstring const& name, hstring const& glyph,
                               std::optional<bool> online = {}, bool isLocal = false)
        {
            using winrt::Osmium::UI::Xaml::Control::SidebarDeviceLabel;
            auto label = item.Content().try_as<SidebarDeviceLabel>();
            if (!label)
            {
                label = SidebarDeviceLabel{};
                item.Icon(nullptr);
                item.Content(label);
            }
            label.Update(name, glyph, online.has_value(), online.value_or(false), isLocal);
            if (online)
            {
                const auto description = name + hstring(L" - ") +
                    hstring(LocalizationService::GetString(*online ? L"Status_Online" : L"Status_Offline"));
                ToolTipService::SetToolTip(item, box_value(description));
                Automation::AutomationProperties::SetName(item, description);
            }
            else
            {
                Automation::AutomationProperties::SetName(item, name);
            }
        }
    }

    void MainWindow::InitializeComponent()
    {
        MainWindowT::InitializeComponent();
        InitializeWindowExBase();
        AppWindow().Closing([weak = get_weak()](auto const&, auto const& args)
                            {
                                if (auto self = weak.get(); self && self->m_hostWindowLocked) args.Cancel(true);
                            });
        LaunchSplashAtlasImage().ImageFailed([weak = get_weak()](auto const&, auto const&)
                                             {
                                                 if (auto self = weak.get()) self->DismissLaunchAnimation();
                                             });
        try
        {
            SystemBackdrop(Media::MicaBackdrop{});
        }
        catch (...)
        {
            Root().Background(Application::Current().Resources().Lookup(box_value(L"ApplicationPageBackgroundThemeBrush")).as<Media::Brush>());
        }
        ExtendsContentIntoTitleBar(true);
        SetTitleBar(AppTitleBar());

        for (auto const& entry : NavigationRoot().MenuItems())
        {
            const auto item = entry.try_as<NavigationViewItem>();
            if (!item) continue;
            const auto tag = unbox_value_or<hstring>(item.Tag(), L"");
            if (tag != L"RemoteConnect" && tag != L"QuickLaunch" && tag != L"PortMapping" && tag != L"Gamepad") continue;
            if (const auto icon = item.Icon().try_as<FontIcon>())
                ApplySidebarLabel(item, unbox_value_or<hstring>(item.Content(), L""), icon.Glyph());
        }
        m_initialized = true;
        NavigateTo(L"Overview");
    }

    void MainWindow::SetLanRemoteService(std::shared_ptr<::Osmium::Core::LanRemoteService> service)
    {
        const auto viewModel = LanDevicesPage().ViewModel();
        winrt::get_self<winrt::Osmium::ViewModels::implementation::LanDevicesViewModel>(viewModel)->SetService(std::move(service));
        if (m_selectedSection == L"Lan") static_cast<void>(viewModel.RefreshAsync());
    }

    void MainWindow::LanClientWindowOpened(std::wstring_view deviceId)
    {
        const auto viewModel = LanDevicesPage().ViewModel();
        winrt::get_self<winrt::Osmium::ViewModels::implementation::LanDevicesViewModel>(viewModel)
            ->ConnectionWindowOpened(deviceId);
    }

    winrt::Windows::Foundation::IAsyncOperation<ContentDialog> MainWindow::PrepareDialogAsync(hstring key, hstring message)
    {
        auto root = Root();
        auto xamlRoot = root.XamlRoot();
        const winrt::apartment_context uiThread;
        for (int attempt = 0; !xamlRoot && attempt < 15; ++attempt)
        {
            co_await winrt::resume_after(std::chrono::milliseconds(30));
            co_await uiThread;
            xamlRoot = root.XamlRoot();
        }
        if (!xamlRoot) co_return nullptr;

        auto dialog = root.Resources().Lookup(box_value(key)).as<ContentDialog>();
        dialog.Content().as<TextBlock>().Text(message);
        dialog.XamlRoot(xamlRoot);
        co_return dialog;
    }

    winrt::Windows::Foundation::IAsyncOperation<bool> MainWindow::ConfirmRemoteSessionAsync(hstring const& message)
    {
        auto lifetime = get_strong();
        AppWindow().Show();
        Activate();
        auto dialog = co_await PrepareDialogAsync(L"approvalDialog", message);
        if (!dialog) co_return false;
        co_return co_await dialog.ShowAsync() == ContentDialogResult::Primary;
    }

    winrt::Windows::Foundation::IAsyncOperation<bool> MainWindow::ConfirmLocalQuickLaunchAsync(
        hstring const& appName, hstring const& message)
    {
        auto lifetime = get_strong();
        AppWindow().Show();
        Activate();

        const auto xamlRoot = Root().XamlRoot();
        if (!xamlRoot) co_return false;
        ContentDialog dialog;
        dialog.XamlRoot(xamlRoot);
        dialog.RequestedTheme(Root().ActualTheme());
        dialog.Title(box_value(appName));
        dialog.Content(box_value(message));
        dialog.ContentTemplate(Application::Current().Resources().Lookup(
            box_value(L"OsmiumDialogQuickLaunchConfirmationTemplate")).as<DataTemplate>());
        dialog.PrimaryButtonText(hstring(LocalizationService::GetString(L"QL_MenuLaunchLocal")));
        dialog.CloseButtonText(hstring(LocalizationService::GetString(L"Dialog_Cancel")));
        dialog.DefaultButton(ContentDialogButton::Primary);
        co_return co_await dialog.ShowAsync() == ContentDialogResult::Primary;
    }

    winrt::Windows::Foundation::IAsyncOperation<bool> MainWindow::ConfirmLanPairingAsync(hstring const& message)
    {
        co_return co_await ConfirmLanPairingAsync(message, {}, std::chrono::steady_clock::time_point::max());
    }

    winrt::Windows::Foundation::IAsyncOperation<bool> MainWindow::ConfirmLanPairingAsync(
        hstring const& message, std::stop_token cancellation, std::chrono::steady_clock::time_point deadline)
    {
        auto lifetime = get_strong();
        if (cancellation.stop_requested() || std::chrono::steady_clock::now() >= deadline) co_return false;
        AppWindow().Show();
        Activate();
        auto dialog = co_await PrepareDialogAsync(L"lanPairingDialog", message);
        if (!dialog || cancellation.stop_requested() || std::chrono::steady_clock::now() >= deadline) co_return false;
        dialog.Title(box_value(hstring(LocalizationService::GetString(L"Lan_PairTitle"))));
        dialog.PrimaryButtonText(hstring(LocalizationService::GetString(L"Lan_MatchingCodes")));
        dialog.CloseButtonText(hstring(LocalizationService::GetString(L"Dialog_Cancel")));
        dialog.DefaultButton(ContentDialogButton::Close);

        auto dispatcher = DispatcherQueue();
        if (!dispatcher) co_return false;
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer timeout{ nullptr };
        if (deadline != std::chrono::steady_clock::time_point::max())
        {
            const auto interval = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now());
            if (interval <= std::chrono::milliseconds::zero()) co_return false;
            timeout = dispatcher.CreateTimer();
            timeout.Interval(interval);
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
        }

        auto operation = dialog.ShowAsync();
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
        if (cancellation.stop_requested())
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

        winrt::Microsoft::UI::Xaml::Controls::ContentDialogResult result{};
        try
        {
            result = co_await operation;
        }
        catch (...)
        {
            if (timeout) timeout.Stop();
            co_return false;
        }
        if (timeout) timeout.Stop();
        co_return result == ContentDialogResult::Primary && !cancellation.stop_requested() &&
            std::chrono::steady_clock::now() < deadline;
    }

    winrt::Windows::Foundation::IAsyncOperation<bool> MainWindow::ConfirmLanAccessAsync(hstring const& message,
                                                                                        std::stop_token cancellation, std::chrono::steady_clock::time_point deadline)
    {
        auto lifetime = get_strong();
        if (cancellation.stop_requested() || std::chrono::steady_clock::now() >= deadline) co_return false;
        AppWindow().Show();
        Activate();
        auto dialog = co_await PrepareDialogAsync(L"approvalDialog", message);
        if (!dialog || cancellation.stop_requested() || std::chrono::steady_clock::now() >= deadline) co_return false;

        auto dispatcher = DispatcherQueue();
        if (!dispatcher) co_return false;
        auto timeout = dispatcher.CreateTimer();
        auto interval = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (interval <= std::chrono::milliseconds::zero()) co_return false;
        timeout.Interval(interval);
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

        auto operation = dialog.ShowAsync();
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
        if (cancellation.stop_requested())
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

        winrt::Microsoft::UI::Xaml::Controls::ContentDialogResult result{};
        try
        {
            result = co_await operation;
        }
        catch (...)
        {
            timeout.Stop();
            co_return false;
        }
        timeout.Stop();
        co_return result == ContentDialogResult::Primary && !cancellation.stop_requested() &&
            std::chrono::steady_clock::now() < deadline;
    }

    winrt::Windows::Foundation::IAsyncOperation<bool> MainWindow::ConfirmPortMappingAsync(hstring const& message)
    {
        auto lifetime = get_strong();
        AppWindow().Show();
        Activate();
        auto dialog = co_await PrepareDialogAsync(L"portMappingApprovalDialog", message);
        if (!dialog) co_return false;
        co_return co_await dialog.ShowAsync() == ContentDialogResult::Primary;
    }

    winrt::Windows::Foundation::IAsyncOperation<bool> MainWindow::ConfirmDriverActionAsync(
        hstring const& title, hstring const& message, std::stop_token cancellation,
        std::chrono::steady_clock::time_point deadline)
    {
        auto lifetime = get_strong();
        if (cancellation.stop_requested() || std::chrono::steady_clock::now() >= deadline) co_return false;
        AppWindow().Show();
        Activate();
        auto dialog = co_await PrepareDialogAsync(L"approvalDialog", message);
        if (!dialog || cancellation.stop_requested() || std::chrono::steady_clock::now() >= deadline) co_return false;

        dialog.Title(box_value(title));
        dialog.PrimaryButtonText(winrt::hstring(LocalizationService::GetString(L"Dialog_Allow")));
        dialog.CloseButtonText(winrt::hstring(LocalizationService::GetString(L"Dialog_Deny")));
        dialog.DefaultButton(ContentDialogButton::Close);

        auto dispatcher = DispatcherQueue();
        if (!dispatcher) co_return false;
        auto timeout = dispatcher.CreateTimer();
        auto interval = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (interval <= std::chrono::milliseconds::zero()) co_return false;
        timeout.Interval(interval);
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

        auto operation = dialog.ShowAsync();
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
        if (cancellation.stop_requested())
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

        winrt::Microsoft::UI::Xaml::Controls::ContentDialogResult result{};
        try
        {
            result = co_await operation;
        }
        catch (...)
        {
            timeout.Stop();
            co_return false;
        }
        timeout.Stop();
        co_return result == ContentDialogResult::Primary && !cancellation.stop_requested() &&
            std::chrono::steady_clock::now() < deadline;
    }

    winrt::Windows::Foundation::IAsyncAction MainWindow::ShowErrorAsync(hstring const& message)
    {
        auto lifetime = get_strong();
        auto dialog = co_await PrepareDialogAsync(L"errorDialog", message);
        if (dialog) co_await dialog.ShowAsync();
    }

    void MainWindow::ApplyTheme(ElementTheme theme)
    {
        Root().RequestedTheme(theme);
    }

    void MainWindow::StartLaunchAnimation()
    {
        try
        {
            LaunchSplashAtlasImage().Source(Media::Imaging::BitmapImage{
                winrt::Windows::Foundation::Uri{ L"ms-appx:///Assets/launch/osmium-launch-atlas.png" } });
            LaunchSplashHost().Opacity(1);
            LaunchSplashHost().Visibility(Visibility::Visible);
            LaunchSplashOffset().X(0);
            LaunchSplashOffset().Y(0);
            m_launchSplashFrame = -1;
            m_launchSplashStarted = std::chrono::steady_clock::now();
            if (!m_launchSplashTimer)
            {
                m_launchSplashTimer = DispatcherQueue().CreateTimer();
                m_launchSplashTimer.Interval(std::chrono::milliseconds(8));
                m_launchSplashTimer.Tick([weak = get_weak()](auto const&, auto const&)
                                         {
                                             if (auto self = weak.get())
                                             {
                                                 try
                                                 {
                                                     self->AdvanceLaunchAnimation();
                                                 }
                                                 catch (...)
                                                 {
                                                     self->DismissLaunchAnimation();
                                                 }
                                             }
                                         });
            }
            m_launchSplashTimer.Start();
            AdvanceLaunchAnimation();
        }
        catch (...)
        {
            DismissLaunchAnimation();
        }
    }

    void MainWindow::AdvanceLaunchAnimation()
    {
        if (!m_launchSplashTimer || LaunchSplashHost().Visibility() != Visibility::Visible) return;
        const auto elapsed = std::chrono::steady_clock::now() - m_launchSplashStarted;
        constexpr auto playback = std::chrono::seconds(2);
        constexpr auto fade = std::chrono::milliseconds(260);
        if (elapsed < playback)
        {
            const int frame = std::min(239, static_cast<int>(
                std::chrono::duration<double>(elapsed).count() * 120.0));
            if (frame != m_launchSplashFrame)
            {
                m_launchSplashFrame = frame;
                LaunchSplashOffset().X(-static_cast<double>(frame % 16) * 192);
                LaunchSplashOffset().Y(-static_cast<double>(frame / 16) * 192);
            }
            return;
        }
        const auto fadeElapsed = elapsed - playback;
        const double opacity = std::clamp(1.0 -
                                          std::chrono::duration<double>(fadeElapsed).count() / std::chrono::duration<double>(fade).count(), 0.0, 1.0);
        LaunchSplashHost().Opacity(opacity);
        if (fadeElapsed >= fade) DismissLaunchAnimation();
    }

    void MainWindow::DismissLaunchAnimation() noexcept
    {
        if (m_launchSplashTimer) m_launchSplashTimer.Stop();
        try
        {
            if (LaunchSplashHost())
            {
                LaunchSplashHost().Visibility(Visibility::Collapsed);
                LaunchSplashHost().Opacity(0);
            }
            LaunchSplashAtlasImage().Source(nullptr);
        }
        catch (...)
        {
        }
    }

    void MainWindow::InitializeChrome()
    {
        if (m_chromeInitialized) return;
        m_chromeInitialized = true;
        UpdateChrome();
        // ::Osmium::UI::Shell::AttachPopupCornerBehavior(*this);
        Root().ActualThemeChanged([weak = get_weak()](auto const&, auto const&)
                                  {
                                      if (auto self = weak.get()) self->UpdateChrome();
                                  });
    }

    void MainWindow::UpdateChrome()
    {
        const auto handle = winrt::Microsoft::UI::GetWindowFromWindowId(AppWindow().Id());
        const auto dark = Root().ActualTheme() == ElementTheme::Dark;
        ::Osmium::Core::InstallImmersiveWindowMessageBridge(reinterpret_cast<void*>(handle), dark);
        ::Osmium::Core::ApplyImmersiveWindowFrame(reinterpret_cast<void*>(handle), dark);
        ::Osmium::Core::SyncContentBridges(reinterpret_cast<void*>(handle));
    }

    void MainWindow::Root_PointerPressed(IInspectable const&, Input::PointerRoutedEventArgs const&)
    {
        m_userInteraction(*this, nullptr);
    }

    event_token MainWindow::UserInteraction(EventHandler<IInspectable> const& handler)
    {
        return m_userInteraction.add(handler);
    }
    void MainWindow::UserInteraction(event_token const& token) noexcept
    {
        m_userInteraction.remove(token);
    }

    Visibility MainWindow::SectionVisibility(hstring const& section, hstring const& selectedSection) const noexcept
    {
        return section == selectedSection ? Visibility::Visible : Visibility::Collapsed;
    }

    winrt::Osmium::ViewModels::RemoteHomeViewModel MainWindow::OverviewViewModel()
    {
        return OverviewPage().ViewModel();
    }

    winrt::Osmium::ViewModels::RemoteConnectViewModel MainWindow::RemoteConnectViewModel()
    {
        return RemoteConnectPage().ViewModel();
    }
    winrt::Osmium::ViewModels::QuickLaunchViewModel MainWindow::QuickLaunchViewModel()
    {
        return QuickLaunchPage().ViewModel();
    }
    winrt::Osmium::ViewModels::AccountViewModel MainWindow::AccountViewModel()
    {
        return AccountPage().ViewModel();
    }
    winrt::Osmium::ViewModels::SettingsViewModel MainWindow::SettingsViewModel()
    {
        return SettingsPage().ViewModel();
    }
    winrt::Osmium::ViewModels::FileTransferViewModel MainWindow::FileTransferViewModel()
    {
        return FileTransferPage().ViewModel();
    }
    winrt::Osmium::ViewModels::TouchLayoutsViewModel MainWindow::TouchLayoutsViewModel()
    {
        return TouchLayoutsPage().ViewModel();
    }
    winrt::Osmium::ViewModels::PortMappingViewModel MainWindow::PortMappingViewModel()
    {
        return PortMappingPage().ViewModel();
    }

    event_token MainWindow::PropertyChanged(PropertyChangedEventHandler const& handler)
    {
        return m_propertyChanged.add(handler);
    }
    void MainWindow::PropertyChanged(event_token const& token) noexcept
    {
        m_propertyChanged.remove(token);
    }
    event_token MainWindow::GamepadSettingsChanged(EventHandler<IInspectable> const& handler)
    {
        return m_gamepadSettingsChanged.add(handler);
    }
    void MainWindow::GamepadSettingsChanged(event_token const& token) noexcept
    {
        m_gamepadSettingsChanged.remove(token);
    }
    event_token MainWindow::SettingsOpened(EventHandler<IInspectable> const& handler)
    {
        return m_settingsOpened.add(handler);
    }
    void MainWindow::SettingsOpened(event_token const& token) noexcept
    {
        m_settingsOpened.remove(token);
    }

    void MainWindow::NavigateTo(hstring const& section)
    {
        for (auto const& items : { NavigationRoot().MenuItems(), NavigationRoot().FooterMenuItems() })
        {
            for (auto const& entry : items)
            {
                if (auto item = entry.try_as<NavigationViewItem>(); item && unbox_value_or<hstring>(item.Tag(), L"") == section)
                {
                    if (item.Visibility() == Visibility::Visible)
                    {
                        NavigationRoot().SelectedItem(item);
                    }
                    else
                    {
                        NavigationRoot().SelectedItem(nullptr);
                        ApplySelection(section);
                    }
                    return;
                }
            }
        }
    }

    void MainWindow::ApplySidebarVisibility(bool showLocalDevice, winrt::Windows::Foundation::Collections::IVectorView<hstring> const& visibleDeviceIds)
    {
        const std::set<hstring> visible(visibleDeviceIds.begin(), visibleDeviceIds.end());
        for (auto const& [id, item] : m_peerItems)
            item.Visibility(visible.contains(id) ? Visibility::Visible : Visibility::Collapsed);

        const bool showLocal = showLocalDevice || visible.empty();
        NavHeaderThisDevice().Content(box_value(hstring(LocalizationService::GetString(
            showLocal ? L"Nav_SectionThisDevice" : L"Nav_SectionMyDevices"))));
        for (auto const& entry : NavigationRoot().MenuItems())
        {
            if (auto item = entry.try_as<NavigationViewItem>(); item && unbox_value_or<hstring>(item.Tag(), L"") == L"Overview")
            {
                item.Visibility(showLocal ? Visibility::Visible : Visibility::Collapsed);
                break;
            }
        }
        if (auto selected = NavigationRoot().SelectedItem().try_as<NavigationViewItem>(); selected && selected.Visibility() == Visibility::Collapsed)
            NavigationRoot().SelectedItem(nullptr);
    }

    winrt::Osmium::UI::Xaml::View::Pages::PeerDevicePage MainWindow::PeerDetails()
    {
        return PeerDetailsPage();
    }

    event_token MainWindow::PeerDeviceSelected(EventHandler<IInspectable> const& handler)
    {
        return m_peerDeviceSelected.add(handler);
    }

    void MainWindow::PeerDeviceSelected(event_token const& token) noexcept
    {
        m_peerDeviceSelected.remove(token);
    }

    void MainWindow::UpdateLocalDevicePresence(hstring const& name, bool online)
    {
        if (m_sidebarLocalName == name && m_sidebarLocalOnline == online) return;
        m_sidebarLocalName = name;
        m_sidebarLocalOnline = online;
        ApplySidebarLabel(LocalDeviceNavItem(), name, L"", online, true);
    }

    void MainWindow::UpdatePeerNavigation(winrt::Windows::Foundation::Collections::IVectorView<winrt::Osmium::ViewModels::RemoteDeviceEntry> const& devices, hstring const& localDeviceId)
    {
        auto items = NavigationRoot().MenuItems();
        std::set<hstring> ids;
        for (auto const& device : devices)
        {
            if (!device || device.DeviceId().empty() || device.DeviceId() == localDeviceId) continue;
            const auto id = device.DeviceId();
            if (!ids.insert(id).second) continue;
            auto it = m_peerItems.find(id);
            if (it == m_peerItems.end())
            {
                NavigationViewItem item;
                item.Tag(box_value(hstring(L"PeerDevice:") + id));
                ApplySidebarLabel(item, device.Name(), L"", device.Online());
                uint32_t remoteHeaderIndex{};
                if (items.IndexOf(NavHeaderRemote(), remoteHeaderIndex)) items.InsertAt(remoteHeaderIndex, item);
                else items.Append(item);
                m_peerItems.emplace(id, item);
            }
            else
            {
                ApplySidebarLabel(it->second, device.Name(), L"", device.Online());
            }
        }
        for (auto it = m_peerItems.begin(); it != m_peerItems.end();)
        {
            if (ids.contains(it->first))
            {
                ++it; continue;
            }
            if (m_selectedPeerDeviceId == it->first) NavigateTo(L"Overview");
            uint32_t index{};
            if (items.IndexOf(it->second, index)) items.RemoveAt(index);
            it = m_peerItems.erase(it);
        }
    }

    void MainWindow::Navigation_SelectionChanged(NavigationView const&, NavigationViewSelectionChangedEventArgs const& args)
    {
        if (!m_initialized) return;
        auto item = args.SelectedItem().try_as<NavigationViewItem>();
        if (!item) return;
        ApplySelection(unbox_value_or<hstring>(item.Tag(), L""));
    }

    void MainWindow::ApplySelection(hstring const& tag)
    {
        auto section = tag;
        if (section.empty()) return;
        constexpr std::wstring_view peerPrefix = L"PeerDevice:";
        const bool peer = std::wstring_view(section).starts_with(peerPrefix);
        const auto peerId = peer ? hstring(std::wstring_view(section).substr(peerPrefix.size())) : hstring{};
        if (peer) section = L"PeerDevice";
        if (section == m_selectedSection && peerId == m_selectedPeerDeviceId) return;
        m_selectedPeerDeviceId = peerId;

        if (section == L"Gamepad")
        {
            if (!m_gamepadPage)
            {
                m_gamepadPage = winrt::Osmium::UI::Xaml::View::Pages::GamepadMapperPage{};
                m_gamepadPage.ViewModel().BehaviorChanged([weak = get_weak()](auto const&, auto const&)
                                                          {
                                                              if (auto self = weak.get()) self->m_gamepadSettingsChanged(*self, nullptr);
                                                          });
            }
            PageFrame().Content(m_gamepadPage);
        }
        else
        {
            PageFrame().Content(nullptr);
        }

        m_selectedSection = section;
        m_propertyChanged(*this, PropertyChangedEventArgs{ L"SelectedSection" });
        if (section == L"Lan") static_cast<void>(LanDevicesPage().ViewModel().RefreshAsync());
        else
        {
            const auto lanViewModel = LanDevicesPage().ViewModel();
            lanViewModel.CancelRefresh();
            winrt::get_self<winrt::Osmium::ViewModels::implementation::LanDevicesViewModel>(lanViewModel)->LeavePeerDetails();
        }
        if (peer) m_peerDeviceSelected(*this, box_value(peerId));
        if (section == L"Settings") m_settingsOpened(*this, nullptr);
    }
}
