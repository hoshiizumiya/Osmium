#pragma once

import std;
import Osmium.Core.LanRemoteService;
import Osmium.Helpers.WindowExBase;
import winrt_base;
import winrt.Microsoft.UI.Dispatching;
import winrt.Windows.Foundation;
import winrt.Windows.Foundation.Collections;
import winrt.Microsoft.UI.Xaml;
import winrt.Microsoft.UI.Xaml.Controls;
import winrt.Microsoft.UI.Xaml.Data;
import winrt.Microsoft.UI.Xaml.Input;
import winrt.Osmium.ViewModels;
import winrt.Osmium.UI.Xaml.View.Pages;
#include "UI/Xaml/View/Windows/MainWindow.g.h"

namespace winrt::Osmium::UI::Xaml::View::Windows::implementation
{
    struct MainWindow : MainWindowT<MainWindow>, WindowExBase<MainWindow>
    {
        void InitializeComponent();
        hstring SelectedSection() const
        {
            return m_selectedSection;
        }
        Microsoft::UI::Xaml::Visibility SectionVisibility(hstring const& section, hstring const& selectedSection) const noexcept;
        void NavigateTo(hstring const& section);
        void SetLanRemoteService(std::shared_ptr<::Osmium::Core::LanRemoteService> service);
        void LanClientWindowOpened(std::wstring_view deviceId);
        void ApplySidebarVisibility(bool showLocalDevice, winrt::Windows::Foundation::Collections::IVectorView<hstring> const& visibleDeviceIds);
        void UpdateLocalDevicePresence(hstring const& name, bool online);
        void UpdatePeerNavigation(winrt::Windows::Foundation::Collections::IVectorView<winrt::Osmium::ViewModels::RemoteDeviceEntry> const& devices, hstring const& localDeviceId);
        hstring SelectedPeerDeviceId() const
        {
            return m_selectedPeerDeviceId;
        }
        winrt::Osmium::UI::Xaml::View::Pages::PeerDevicePage PeerDetails();
        event_token PeerDeviceSelected(winrt::Windows::Foundation::EventHandler<winrt::Windows::Foundation::IInspectable> const& handler);
        void PeerDeviceSelected(event_token const& token) noexcept;
        winrt::Windows::Foundation::IAsyncOperation<bool> ConfirmRemoteSessionAsync(hstring const& message);
        winrt::Windows::Foundation::IAsyncOperation<bool> ConfirmLocalQuickLaunchAsync(hstring const& appName, hstring const& message);
        winrt::Windows::Foundation::IAsyncOperation<bool> ConfirmLanPairingAsync(hstring const& message);
        winrt::Windows::Foundation::IAsyncOperation<bool> ConfirmLanPairingAsync(hstring const& message, std::stop_token cancellation, std::chrono::steady_clock::time_point deadline);
        winrt::Windows::Foundation::IAsyncOperation<bool> ConfirmLanAccessAsync(hstring const& message, std::stop_token cancellation, std::chrono::steady_clock::time_point deadline);
        winrt::Windows::Foundation::IAsyncOperation<bool> ConfirmPortMappingAsync(hstring const& message);
        winrt::Windows::Foundation::IAsyncOperation<bool> ConfirmDriverActionAsync(hstring const& title, hstring const& message, std::stop_token cancellation, std::chrono::steady_clock::time_point deadline);
        winrt::Windows::Foundation::IAsyncAction ShowErrorAsync(hstring const& message);
        void ApplyTheme(Microsoft::UI::Xaml::ElementTheme theme);
        void EnterHostRemoteLock(std::wstring sessionId, std::wstring controllerName, bool viewOnly, std::chrono::steady_clock::time_point startedAt);
        void ExitHostRemoteLock() noexcept;
        void InitializeChrome();
        void StartLaunchAnimation();
        void Root_PointerPressed(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        event_token UserInteraction(winrt::Windows::Foundation::EventHandler<winrt::Windows::Foundation::IInspectable> const& handler);
        void UserInteraction(event_token const& token) noexcept;
        winrt::Osmium::ViewModels::RemoteHomeViewModel OverviewViewModel();
        winrt::Osmium::ViewModels::RemoteConnectViewModel RemoteConnectViewModel();
        winrt::Osmium::ViewModels::QuickLaunchViewModel QuickLaunchViewModel();
        winrt::Osmium::ViewModels::AccountViewModel AccountViewModel();
        winrt::Osmium::ViewModels::SettingsViewModel SettingsViewModel();
        winrt::Osmium::ViewModels::FileTransferViewModel FileTransferViewModel();
        winrt::Osmium::ViewModels::TouchLayoutsViewModel TouchLayoutsViewModel();
        winrt::Osmium::ViewModels::PortMappingViewModel PortMappingViewModel();
        void Navigation_SelectionChanged(Microsoft::UI::Xaml::Controls::NavigationView const&, Microsoft::UI::Xaml::Controls::NavigationViewSelectionChangedEventArgs const&);
        void HostLockDisconnect_Click(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        event_token HostLockDisconnectRequested(winrt::Windows::Foundation::EventHandler<winrt::Windows::Foundation::IInspectable> const& handler);
        void HostLockDisconnectRequested(event_token const& token) noexcept;
        event_token PropertyChanged(Microsoft::UI::Xaml::Data::PropertyChangedEventHandler const& handler);
        void PropertyChanged(event_token const& token) noexcept;
        event_token GamepadSettingsChanged(winrt::Windows::Foundation::EventHandler<winrt::Windows::Foundation::IInspectable> const& handler);
        void GamepadSettingsChanged(event_token const& token) noexcept;
        event_token SettingsOpened(winrt::Windows::Foundation::EventHandler<winrt::Windows::Foundation::IInspectable> const& handler);
        void SettingsOpened(event_token const& token) noexcept;

    private:
        winrt::Windows::Foundation::IAsyncOperation<Microsoft::UI::Xaml::Controls::ContentDialog> PrepareDialogAsync(hstring key, hstring message);
        void UpdateChrome();
        void AdvanceLaunchAnimation();
        void DismissLaunchAnimation() noexcept;
        void ApplySelection(hstring const& tag);
        void UpdateHostLockDisplay();
        bool m_chromeInitialized{};
        winrt::event<winrt::Windows::Foundation::EventHandler<winrt::Windows::Foundation::IInspectable>> m_userInteraction;
        hstring m_selectedSection{ L"Overview" };
        hstring m_selectedPeerDeviceId;
        std::map<hstring, Microsoft::UI::Xaml::Controls::NavigationViewItem> m_peerItems;
        hstring m_sidebarLocalName;
        std::optional<bool> m_sidebarLocalOnline;
        winrt::event<winrt::Windows::Foundation::EventHandler<winrt::Windows::Foundation::IInspectable>> m_peerDeviceSelected;
        bool m_initialized{};
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_launchSplashTimer{ nullptr };
        std::chrono::steady_clock::time_point m_launchSplashStarted{};
        int m_launchSplashFrame{ -1 };
        winrt::Osmium::UI::Xaml::View::Pages::GamepadMapperPage m_gamepadPage{ nullptr };
        std::wstring m_hostLockSessionId, m_hostLockControllerName;
        std::chrono::steady_clock::time_point m_hostLockStartedAt{};
        bool m_hostWindowLocked{}, m_hostLockDisconnecting{}, m_hostLockViewOnly{};
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_hostLockTimer{ nullptr };
        winrt::event<winrt::Windows::Foundation::EventHandler<winrt::Windows::Foundation::IInspectable>> m_hostLockDisconnectRequested;
        winrt::event<Microsoft::UI::Xaml::Data::PropertyChangedEventHandler> m_propertyChanged;
        winrt::event<winrt::Windows::Foundation::EventHandler<winrt::Windows::Foundation::IInspectable>> m_gamepadSettingsChanged;
        winrt::event<winrt::Windows::Foundation::EventHandler<winrt::Windows::Foundation::IInspectable>> m_settingsOpened;
    };
}

namespace winrt::Osmium::UI::Xaml::View::Windows::factory_implementation
{
    struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow>
    {
    };
}
