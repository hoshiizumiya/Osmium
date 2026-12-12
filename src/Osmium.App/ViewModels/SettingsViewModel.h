#pragma once

import winrt_base;
import winrt.Windows.Foundation;
import winrt.Microsoft.UI.Xaml;
import winrt.Microsoft.UI.Xaml.Data;
#include "ViewModels/SettingsViewModel.g.h"

namespace winrt::Osmium::ViewModels::implementation
{
    struct SettingsViewModel : SettingsViewModelT<SettingsViewModel>
    {
        SettingsViewModel() = default;
        hstring SystemServiceStatus() const { return m_systemServiceStatus; }
        void SystemServiceStatus(hstring const& value);
        int32_t LanguageIndex() const { return m_languageIndex; }
        void LanguageIndex(int32_t value);
        bool LanguageRestartRequired() const noexcept { return m_languageRestartRequired; }
        void LanguageRestartRequired(bool value);
        int32_t ThemeIndex() const { return m_themeIndex; }
        void ThemeIndex(int32_t value);
        int32_t ConnectionModeIndex() const { return m_connectionModeIndex; }
        int32_t UiDisplayModeIndex() const { return m_uiDisplayModeIndex; }
        void UiDisplayModeIndex(int32_t value);
        int32_t HostDisplayBehaviorIndex() const { return m_hostDisplayBehaviorIndex; }
        void HostDisplayBehaviorIndex(int32_t value);
        bool HostDisplayBehaviorEnabled() const noexcept { return m_hostDisplayBehaviorEnabled; }
        void HostDisplayBehaviorEnabled(bool value);
        bool AdvancedSettingsUnlocked() const noexcept { return m_advancedSettingsUnlocked; }
        void AdvancedSettingsUnlocked(bool value);
        double AdvancedSettingsControlOpacity() const noexcept { return m_advancedSettingsUnlocked ? 1.0 : 0.52; }
        bool AdvancedSettingsControlHitTestVisible() const noexcept { return m_advancedSettingsUnlocked; }
        bool KcpTuningEnabled() const noexcept { return m_advancedSettingsUnlocked && m_advKcpModeIndex != 1; }
        bool RelayUpgradeTuningEnabled() const noexcept { return m_advancedSettingsUnlocked && m_advRelayAutoUpgradeP2p; }
        double AdvStunProbeTimeoutMs() const noexcept { return m_advStunProbeTimeoutMs; }
        void AdvStunProbeTimeoutMs(double value);
        double AdvP2pPunchTimeoutMs() const noexcept { return m_advP2pPunchTimeoutMs; }
        void AdvP2pPunchTimeoutMs(double value);
        double AdvP2pMaxAttempts() const noexcept { return m_advP2pMaxAttempts; }
        void AdvP2pMaxAttempts(double value);
        int32_t AdvKcpModeIndex() const noexcept { return m_advKcpModeIndex; }
        void AdvKcpModeIndex(int32_t value);
        double AdvKcpIntervalMs() const noexcept { return m_advKcpIntervalMs; }
        void AdvKcpIntervalMs(double value);
        double AdvKcpMinRtoMs() const noexcept { return m_advKcpMinRtoMs; }
        void AdvKcpMinRtoMs(double value);
        double AdvKcpWndSize() const noexcept { return m_advKcpWndSize; }
        void AdvKcpWndSize(double value);
        bool AdvRelayAutoUpgradeP2p() const noexcept { return m_advRelayAutoUpgradeP2p; }
        void AdvRelayAutoUpgradeP2p(bool value);
        double AdvRelayUpgradeInitialDelaySec() const noexcept { return m_advRelayUpgradeInitialDelaySec; }
        void AdvRelayUpgradeInitialDelaySec(double value);
        double AdvRelayUpgradeIntervalSec() const noexcept { return m_advRelayUpgradeIntervalSec; }
        void AdvRelayUpgradeIntervalSec(double value);
        double AdvRelayMaxVideoQueueKb() const noexcept { return m_advRelayMaxVideoQueueKb; }
        void AdvRelayMaxVideoQueueKb(double value);
        double AdvRelaySendWindowMaxKb() const noexcept { return m_advRelaySendWindowMaxKb; }
        void AdvRelaySendWindowMaxKb(double value);
        double AdvRelayConnectTimeoutMs() const noexcept { return m_advRelayConnectTimeoutMs; }
        void AdvRelayConnectTimeoutMs(double value);
        double AdvRelaySilenceTimeoutMs() const noexcept { return m_advRelaySilenceTimeoutMs; }
        void AdvRelaySilenceTimeoutMs(double value);
        double AdvRelayMaxBitrateKbps() const noexcept { return m_advRelayMaxBitrateKbps; }
        void AdvRelayMaxBitrateKbps(double value);
        int32_t AdvSwapChainBufferCountIndex() const noexcept { return m_advSwapChainBufferCountIndex; }
        void AdvSwapChainBufferCountIndex(int32_t value);
        int32_t AdvPresentSyncModeIndex() const noexcept { return m_advPresentSyncModeIndex; }
        void AdvPresentSyncModeIndex(int32_t value);
        double AdvSwDecodeThreads() const noexcept { return m_advSwDecodeThreads; }
        void AdvSwDecodeThreads(double value);
        bool AdvHostGpuZeroCopyEncode() const noexcept { return m_advHostGpuZeroCopyEncode; }
        void AdvHostGpuZeroCopyEncode(bool value);
        int32_t AdvHostFecModeIndex() const noexcept { return m_advHostFecModeIndex; }
        void AdvHostFecModeIndex(int32_t value);
        int32_t AdvHostCaptureModeIndex() const noexcept { return m_advHostCaptureModeIndex; }
        void AdvHostCaptureModeIndex(int32_t value);
        bool AutomaticRelayFallback() const noexcept { return m_automaticRelayFallback; }
        void AutomaticRelayFallback(bool value);
        bool ShowLaunchAnimation() const noexcept { return m_showLaunchAnimation; }
        void ShowLaunchAnimation(bool value);
        hstring BossKeyText() const { return m_bossKeyText; }
        void BossKeyText(hstring const& value);
        void ConnectionModeIndex(int32_t value);
        bool AllowRemoteControl() const { return m_allowRemoteControl; }
        void AllowRemoteControl(bool value);
        bool CloseToTray() const { return m_closeToTray; }
        void CloseToTray(bool value);
        bool HideToTrayOnMinimize() const { return m_hideToTrayOnMinimize; }
        void HideToTrayOnMinimize(bool value);
        bool KeepAwake() const { return m_keepAwake; }
        void KeepAwake(bool value);
        bool ShowSameAccountDevicesInSidebar() const { return m_showSameAccountDevicesInSidebar; }
        void ShowSameAccountDevicesInSidebar(bool value);
        bool ShowLocalDeviceInSidebar() const { return m_showLocalDeviceInSidebar; }
        void ShowLocalDeviceInSidebar(bool value);
        hstring ShowSameAccountDevicesLabel() const { return m_showSameAccountDevicesLabel; }
        void ShowSameAccountDevicesLabel(hstring const& value);
        hstring ShowLocalDeviceLabel() const { return m_showLocalDeviceLabel; }
        void ShowLocalDeviceLabel(hstring const& value);
        bool AutoStart() const { return m_autoStart; }
        void AutoStart(bool value);
        bool ServiceAutoStart() const { return m_serviceAutoStart; }
        void ServiceAutoStart(bool value);
        bool RequireApproval() const { return m_requireApproval; }
        void RequireApproval(bool value);
        bool EnableEncryption() const { return m_enableEncryption; }
        void EnableEncryption(bool value);
        bool HostCaptureAudio() const { return m_hostCaptureAudio; }
        void HostCaptureAudio(bool value);
        bool HostAllowInputControl() const { return m_hostAllowInputControl; }
        void HostAllowInputControl(bool value);
        bool HostCaptureCursor() const { return m_hostCaptureCursor; }
        void HostCaptureCursor(bool value);
        bool HostAllowRemoteDriverMgmt() const { return m_hostAllowRemoteDriverMgmt; }
        void HostAllowRemoteDriverMgmt(bool value);
        bool HostRequireDriverConfirm() const { return m_hostRequireDriverConfirm; }
        void HostRequireDriverConfirm(bool value);
        bool HostAllowRemotePower() const { return m_hostAllowRemotePower; }
        void HostAllowRemotePower(bool value);
        bool HostAllowQuickLaunch() const { return m_hostAllowQuickLaunch; }
        void HostAllowQuickLaunch(bool value);
        bool HostAllowFileTransfer() const { return m_hostAllowFileTransfer; }
        void HostAllowFileTransfer(bool value);
        bool StandaloneFileTransferEnabled() const
        {
            return m_standaloneFileTransferEnabled && (m_allowRemoteControl || m_standaloneFileTransferExplicitlyEnabled);
        }
        bool StandaloneFileTransferChanged() const { return m_standaloneFileTransferChanged; }
        void LoadStandaloneFileTransfer(bool enabled, bool explicitlyEnabled);
        void StandaloneFileTransferEnabled(bool value);
        bool HostAllowVirtualKeyboard() const { return m_hostAllowVirtualKeyboard; }
        void HostAllowVirtualKeyboard(bool value);
        bool HostWakeDisplayOnConnect() const { return m_hostWakeDisplayOnConnect; }
        void HostWakeDisplayOnConnect(bool value);
        bool HostDisableEnergySaver() const { return m_hostDisableEnergySaver; }
        void HostDisableEnergySaver(bool value);
        bool HostNotifyOnConnect() const { return m_hostNotifyOnConnect; }
        void HostNotifyOnConnect(bool value);
        bool HostFlashTaskbarOnConnect() const { return m_hostFlashTaskbarOnConnect; }
        void HostFlashTaskbarOnConnect(bool value);
        bool HostLockWindowDuringRemote() const { return m_hostLockWindowDuringRemote; }
        void HostLockWindowDuringRemote(bool value);
        bool HostLockScreenAfterSession() const { return m_hostLockScreenAfterSession; }
        void HostLockScreenAfterSession(bool value);
        bool HostPopupWindowOnConnect() const { return m_hostPopupWindowOnConnect; }
        void HostPopupWindowOnConnect(bool value);
        bool HostPopupWindowOnlyNonSameAccount() const { return m_hostPopupWindowOnlyNonSameAccount; }
        void HostPopupWindowOnlyNonSameAccount(bool value);
        bool HostUsePrivacyWallpaper() const { return m_hostUsePrivacyWallpaper; }
        void HostUsePrivacyWallpaper(bool value);
        bool EnableSharedClipboard() const { return m_enableSharedClipboard; }
        void EnableSharedClipboard(bool value);
        bool SharedClipboardImages() const { return m_sharedClipboardImages; }
        void SharedClipboardImages(bool value);
        bool HostAllowPrivacyScreen() const { return m_hostAllowPrivacyScreen; }
        void HostAllowPrivacyScreen(bool value);
        hstring HostMaxWidth() const { return m_hostMaxWidth; }
        void HostMaxWidth(hstring const& value);
        hstring HostMaxHeight() const { return m_hostMaxHeight; }
        void HostMaxHeight(hstring const& value);
        hstring HostMaxFps() const { return m_hostMaxFps; }
        void HostMaxFps(hstring const& value);
        bool HostFixedFrameRate() const { return m_hostFixedFrameRate; }
        void HostFixedFrameRate(bool value);
        hstring HostMaxBitrate() const { return m_hostMaxBitrate; }
        void HostMaxBitrate(hstring const& value);
        hstring FixedAccessCode() const { return m_fixedAccessCode; }
        void FixedAccessCode(hstring const& value);
        bool UseFixedAccessCode() const { return m_useFixedAccessCode; }
        void UseFixedAccessCode(bool value);
        int32_t RefreshPolicyIndex() const { return m_refreshPolicyIndex; }
        void RefreshPolicyIndex(int32_t value);
        hstring CredentialDeviceId() const { return m_credentialDeviceId; }
        void CredentialDeviceId(hstring const& value);
        hstring Passphrase() const { return m_passphrase; }
        void Passphrase(hstring const& value);
        hstring CredentialUsername() const { return m_credentialUsername; }
        void CredentialUsername(hstring const& value);
        hstring CredentialSecret() const { return m_credentialSecret; }
        void CredentialSecret(hstring const& value);
        hstring CredentialPrivateKey() const { return m_credentialPrivateKey; }
        void CredentialPrivateKey(hstring const& value);
        hstring CredentialHostKey() const { return m_credentialHostKey; }
        void CredentialHostKey(hstring const& value);
        hstring StoredCredentials() const { return m_storedCredentials; }
        void StoredCredentials(hstring const& value);
        hstring WallpaperDeviceId() const { return m_wallpaperDeviceId; }
        void WallpaperDeviceId(hstring const& value);
        hstring WallpaperPath() const { return m_wallpaperPath; }
        void WallpaperPath(hstring const& value);
        hstring LogStatus() const { return m_logStatus; }
        void LogStatus(hstring const& value);
        hstring WakeMac() const { return m_wakeMac; }
        void WakeMac(hstring const& value);
        hstring WakeBroadcast() const { return m_wakeBroadcast; }
        void WakeBroadcast(hstring const& value);
        hstring WakeResult() const { return m_wakeResult; }
        void WakeResult(hstring const& value);
        hstring UpdateStatus() const { return m_updateStatus; }
        void UpdateStatus(hstring const& value);
        Microsoft::UI::Xaml::Visibility UpdateInstallerLinkVisibility() const { return m_updateInstallerLinkVisibility; }
        void UpdateInstallerLinkVisibility(Microsoft::UI::Xaml::Visibility value);
        Microsoft::UI::Xaml::Visibility UpdatePortableLinkVisibility() const { return m_updatePortableLinkVisibility; }
        void UpdatePortableLinkVisibility(Microsoft::UI::Xaml::Visibility value);
        Windows::Foundation::Uri UpdatePortableLinkUri() const { return m_updatePortableLinkUri; }
        void UpdatePortableLinkUri(Windows::Foundation::Uri const& value);
        void RequestAction(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const& args)
        {
            m_actions.RequestAction(sender, args);
        }
        void RequestNamedAction(hstring const& action) { m_actions.RequestNamedAction(action); }
        event_token ActionRequested(Windows::Foundation::EventHandler<Windows::Foundation::IInspectable> const& handler)
        {
            return m_actions.ActionRequested(handler);
        }
        void ActionRequested(event_token const& token) noexcept { m_actions.ActionRequested(token); }
        event_token PropertyChanged(Microsoft::UI::Xaml::Data::PropertyChangedEventHandler const& handler) { return m_propertyChanged.add(handler); }
        void PropertyChanged(event_token const& token) noexcept { m_propertyChanged.remove(token); }

    private:
        void Notify(wchar_t const* propertyName);
        template <typename T>
        void SetAdvancedProperty(T& field, T value, wchar_t const* propertyName)
        {
            if (field == value) return;
            field = value;
            Notify(propertyName);
        }
        hstring m_systemServiceStatus{};
        int32_t m_languageIndex{};
        bool m_languageRestartRequired{};
        int32_t m_themeIndex{};
        int32_t m_connectionModeIndex{};
        int32_t m_uiDisplayModeIndex{};
        int32_t m_hostDisplayBehaviorIndex{};
        bool m_hostDisplayBehaviorEnabled{};
        bool m_advancedSettingsUnlocked{};
        double m_advStunProbeTimeoutMs{3500.0};
        double m_advP2pPunchTimeoutMs{1800.0};
        double m_advP2pMaxAttempts{2.0};
        int32_t m_advKcpModeIndex{};
        double m_advKcpIntervalMs{10.0};
        double m_advKcpMinRtoMs{20.0};
        double m_advKcpWndSize{128.0};
        bool m_advRelayAutoUpgradeP2p{true};
        double m_advRelayUpgradeInitialDelaySec{1.0};
        double m_advRelayUpgradeIntervalSec{15.0};
        double m_advRelayMaxVideoQueueKb{512.0};
        double m_advRelaySendWindowMaxKb{1024.0};
        double m_advRelayConnectTimeoutMs{12000.0};
        double m_advRelaySilenceTimeoutMs{4000.0};
        double m_advRelayMaxBitrateKbps{16000.0};
        int32_t m_advSwapChainBufferCountIndex{};
        int32_t m_advPresentSyncModeIndex{};
        double m_advSwDecodeThreads{4.0};
        bool m_advHostGpuZeroCopyEncode{true};
        int32_t m_advHostFecModeIndex{};
        int32_t m_advHostCaptureModeIndex{};
        bool m_automaticRelayFallback{true};
        bool m_showLaunchAnimation{true};
        hstring m_bossKeyText;
        bool m_allowRemoteControl{};
        bool m_closeToTray{};
        bool m_hideToTrayOnMinimize{};
        bool m_keepAwake{true};
        bool m_showSameAccountDevicesInSidebar{true};
        bool m_showLocalDeviceInSidebar{true};
        hstring m_showSameAccountDevicesLabel{L"Show same-account devices in sidebar"};
        hstring m_showLocalDeviceLabel{L"Show this device in sidebar"};
        bool m_autoStart{};
        bool m_serviceAutoStart{};
        bool m_requireApproval{};
        bool m_enableEncryption{};
        bool m_hostCaptureAudio{true};
        bool m_hostAllowInputControl{true};
        bool m_hostCaptureCursor{true};
        bool m_hostAllowRemoteDriverMgmt{true};
        bool m_hostRequireDriverConfirm{};
        bool m_hostAllowRemotePower{};
        bool m_hostAllowQuickLaunch{};
        bool m_hostAllowFileTransfer{};
        bool m_standaloneFileTransferEnabled{true};
        bool m_standaloneFileTransferExplicitlyEnabled{};
        bool m_standaloneFileTransferChanged{};
        bool m_hostAllowVirtualKeyboard{};
        bool m_hostWakeDisplayOnConnect{true};
        bool m_hostDisableEnergySaver{true};
        bool m_hostNotifyOnConnect{true};
        bool m_hostFlashTaskbarOnConnect{true};
        bool m_hostLockWindowDuringRemote{};
        bool m_hostLockScreenAfterSession{};
        bool m_hostPopupWindowOnConnect{};
        bool m_hostPopupWindowOnlyNonSameAccount{};
        bool m_hostUsePrivacyWallpaper{};
        bool m_enableSharedClipboard{};
        bool m_sharedClipboardImages{};
        bool m_hostAllowPrivacyScreen{};
        hstring m_hostMaxWidth{};
        hstring m_hostMaxHeight{};
        hstring m_hostMaxFps{};
        bool m_hostFixedFrameRate{};
        hstring m_hostMaxBitrate{};
        hstring m_fixedAccessCode{};
        bool m_useFixedAccessCode{};
        int32_t m_refreshPolicyIndex{1};
        hstring m_credentialDeviceId{};
        hstring m_passphrase{};
        hstring m_credentialUsername{};
        hstring m_credentialSecret{};
        hstring m_credentialPrivateKey{};
        hstring m_credentialHostKey{};
        hstring m_storedCredentials{};
        hstring m_wallpaperDeviceId{};
        hstring m_wallpaperPath{};
        hstring m_logStatus{};
        hstring m_wakeMac{};
        hstring m_wakeBroadcast{};
        hstring m_wakeResult{};
        hstring m_updateStatus{};
        Microsoft::UI::Xaml::Visibility m_updateInstallerLinkVisibility{Microsoft::UI::Xaml::Visibility::Collapsed};
        Microsoft::UI::Xaml::Visibility m_updatePortableLinkVisibility{Microsoft::UI::Xaml::Visibility::Collapsed};
        Windows::Foundation::Uri m_updatePortableLinkUri{nullptr};
        winrt::Osmium::ViewModels::PageActionViewModel m_actions;
        event<Microsoft::UI::Xaml::Data::PropertyChangedEventHandler> m_propertyChanged;
    };
}

namespace winrt::Osmium::ViewModels::factory_implementation
{
    struct SettingsViewModel : SettingsViewModelT<SettingsViewModel, implementation::SettingsViewModel> {};
}
