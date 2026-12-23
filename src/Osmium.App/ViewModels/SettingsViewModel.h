#pragma once

import std;
import winrt_base;
import winrt.Windows.Foundation;
import winrt.Windows.Foundation.Collections;
import winrt.Osmium.ViewModels;
import winrt.Microsoft.UI.Xaml;
import winrt.Microsoft.UI.Xaml.Data;
#include "ViewModels/SettingsViewModel.g.h"

namespace winrt::Osmium::ViewModels::implementation
{
    struct SettingsViewModel : SettingsViewModelT<SettingsViewModel>
    {
        SettingsViewModel() = default;
        ::winrt::Osmium::ViewModels::AccountViewModel ManagedAccount() const { return m_managedAccount; }
        void ManagedAccount(::winrt::Osmium::ViewModels::AccountViewModel const& account);
        void RequestDeviceSidebarVisibility(::winrt::Osmium::ViewModels::RemoteDeviceEntry const& device, bool visible);
        event_token DeviceSidebarVisibilityRequested(
            ::winrt::Windows::Foundation::TypedEventHandler<::winrt::Osmium::ViewModels::RemoteDeviceEntry, bool> const& handler)
        { return m_deviceSidebarVisibilityRequested.add(handler); }
        void DeviceSidebarVisibilityRequested(event_token const& token) noexcept { m_deviceSidebarVisibilityRequested.remove(token); }
        hstring ApplicationVersion() const;
        hstring ApplicationBuild() const;
        void RefreshAboutLocalization();
        hstring SystemServiceStatus() const { return m_systemServiceStatus; }
        void SystemServiceStatus(hstring const& value);
        int32_t LanguageIndex() const { return m_languageIndex; }
        void LanguageIndex(int32_t value);
        bool LanguageRestartRequired() const noexcept { return m_languageRestartRequired; }
        void LanguageRestartRequired(bool value);
        int32_t ThemeIndex() const { return m_themeIndex; }
        WindowBackgroundState BackgroundState() const noexcept { return m_backgroundState; }
        void SetWindowBackgroundState(WindowBackgroundState state, bool hasAccent, bool hasManualAccent);
        ::winrt::Microsoft::UI::Xaml::Visibility BackgroundAccentVisibility() const noexcept;
        ::winrt::Microsoft::UI::Xaml::Visibility BackgroundRemoveVisibility() const noexcept;
        ::winrt::Microsoft::UI::Xaml::Visibility BackgroundBusyVisibility() const noexcept;
        hstring BackgroundFileActionKey() const;
        hstring WindowBackgroundDescription() const;
        hstring WindowBackgroundUrl() const { return m_backgroundUrl; }
        void WindowBackgroundUrl(hstring const& value);
        bool CanImportWindowBackgroundUrl() const;
        hstring BackgroundAccentDescription() const;
        hstring WindowBackgroundErrorText() const;
        bool WindowBackgroundErrorOpen() const noexcept { return !m_backgroundErrorKey.empty(); }
        void WindowBackgroundErrorOpen(bool value);
        void SetWindowBackgroundError(hstring const& key);
        void RefreshBackgroundLocalization();
        bool WindowBackgroundBusy() const noexcept { return m_windowBackgroundBusy; }
        void WindowBackgroundBusy(bool value);
        bool CanChooseWindowBackground() const noexcept { return !m_windowBackgroundBusy; }
        bool CanRemoveWindowBackground() const noexcept { return m_backgroundState != WindowBackgroundState::Missing && !m_windowBackgroundBusy; }
        bool UseBackgroundAccent() const noexcept { return m_useBackgroundAccent; }
        void UseBackgroundAccent(bool value);
        bool CanUseBackgroundAccent() const noexcept { return m_backgroundState == WindowBackgroundState::Ready && !m_windowBackgroundBusy; }
        uint32_t WindowAccentArgb() const noexcept { return m_windowAccentArgb; }
        void WindowAccentArgb(uint32_t value) noexcept { m_windowAccentArgb = value; }
        bool CanChooseAccent() const noexcept { return !m_windowBackgroundBusy; }
        bool CanResetAccent() const noexcept { return !m_windowBackgroundBusy && (m_hasManualAccent ||
            (m_backgroundState != WindowBackgroundState::Missing && m_useBackgroundAccent)); }
        void ThemeIndex(int32_t value);
        int32_t ConnectionModeIndex() const { return m_connectionModeIndex; }
        int32_t UiDisplayModeIndex() const { return m_uiDisplayModeIndex; }
        void UiDisplayModeIndex(int32_t value);
        hstring LocalDeviceAlias() const { return m_localDeviceAlias; }
        void LocalDeviceAlias(hstring const& value);
        int32_t HostCodecIndex() const noexcept { return m_hostCodecIndex; }
        void HostCodecIndex(int32_t value);
        int32_t HostEncoderIndex() const noexcept { return m_hostEncoderIndex; }
        void HostEncoderIndex(int32_t value);
        int32_t HostDisplayBehaviorIndex() const { return m_hostDisplayBehaviorIndex; }
        void HostDisplayBehaviorIndex(int32_t value);
        hstring HostDisplayBehaviorDescription() const;
        bool HostSettingsEnabled() const noexcept { return m_hostSettingsEnabled; }
        void HostSettingsEnabled(bool value);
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
        ::winrt::Windows::Foundation::Collections::IObservableVector<::winrt::Osmium::ViewModels::ListEntry>
            EncoderGpuOptions() const { return m_encoderGpuOptions; }
        ::winrt::Windows::Foundation::Collections::IObservableVector<::winrt::Osmium::ViewModels::ListEntry>
            DecoderGpuOptions() const { return m_decoderGpuOptions; }
        int32_t EncoderGpuIndex() const noexcept { return m_encoderGpuIndex; }
        void EncoderGpuIndex(int32_t value);
        int32_t DecoderGpuIndex() const noexcept { return m_decoderGpuIndex; }
        void DecoderGpuIndex(int32_t value);
        int32_t VideoCodecIndex() const noexcept { return m_videoCodecIndex; }
        void VideoCodecIndex(int32_t value);
        int32_t VideoDecoderIndex() const noexcept { return m_videoDecoderIndex; }
        void VideoDecoderIndex(int32_t value);
        int32_t AudioChannelsIndex() const noexcept { return m_audioChannelsIndex; }
        void AudioChannelsIndex(int32_t value);
        double VideoBitrate() const noexcept { return m_videoBitrate; }
        void VideoBitrate(double value);
        double VideoBitrateMaximum() const noexcept { return m_unlockBitrate ? 500000 : 150000; }
        bool AutoAdjustBitrate() const noexcept { return m_autoAdjustBitrate; }
        void AutoAdjustBitrate(bool value);
        bool UnlockBitrate() const noexcept { return m_unlockBitrate; }
        void UnlockBitrate(bool value);
        hstring VideoBitrateLabel() const;
        hstring RecommendedBitrateLabel() const;
        ::winrt::Microsoft::UI::Xaml::Visibility BitrateResetVisibility() const noexcept;
        void SetVideoBitrate(int32_t value, bool automatic, bool unlocked);
        void ResetVideoBitrate();
        double CustomVideoWidth() const noexcept { return m_customVideoWidth; }
        void CustomVideoWidth(double value);
        double CustomVideoHeight() const noexcept { return m_customVideoHeight; }
        void CustomVideoHeight(double value);
        double CustomVideoFrameRate() const noexcept { return m_customVideoFrameRate; }
        void CustomVideoFrameRate(double value);
        int32_t VideoResolutionIndex() const noexcept;
        void VideoResolutionIndex(int32_t value);
        int32_t VideoFrameRateIndex() const noexcept;
        void VideoFrameRateIndex(int32_t value);
        int32_t VideoWidth() const noexcept { return m_videoWidth; }
        int32_t VideoHeight() const noexcept { return m_videoHeight; }
        int32_t VideoFrameRate() const noexcept { return m_videoFrameRate; }
        ::winrt::Windows::Foundation::Collections::IObservableVector<::winrt::Osmium::ViewModels::ListEntry>
            VideoResolutionOptions() const { return m_videoResolutionOptions; }
        ::winrt::Windows::Foundation::Collections::IObservableVector<::winrt::Osmium::ViewModels::ListEntry>
            VideoFrameRateOptions() const { return m_videoFrameRateOptions; }
        struct NativeDisplayMode { int index, width, height, refreshRate; };
        void SetNativeDisplayModes(std::span<const NativeDisplayMode> modes);
        void SetVideoResolution(int32_t width, int32_t height);
        void SetVideoFrameRate(int32_t value);
        void RefreshVideoLocalization();
        int32_t StreamWindowModeIndex() const noexcept { return m_streamWindowModeIndex; }
        void StreamWindowModeIndex(int32_t value);
        int32_t RemoteDisplayModeIndex() const noexcept { return m_remoteDisplayModeIndex; }
        void RemoteDisplayModeIndex(int32_t value);
        bool EnableVsync() const noexcept { return m_enableVsync; }
        void EnableVsync(bool value);
        bool EnableFramePacing() const noexcept { return m_enableFramePacing; }
        void EnableFramePacing(bool value);
        bool EnableHdr() const noexcept { return m_enableHdr; }
        void EnableHdr(bool value);
        bool EnableYuv444() const noexcept { return m_enableYuv444; }
        void EnableYuv444(bool value);
        bool ShowConnectionWarnings() const noexcept { return m_showConnectionWarnings; }
        void ShowConnectionWarnings(bool value);
        bool ShowConfigurationWarnings() const noexcept { return m_showConfigurationWarnings; }
        void ShowConfigurationWarnings(bool value);
        bool OsdPositionLocked() const noexcept { return m_osdPositionLocked; }
        void OsdPositionLocked(bool value);
        bool ShowPerformanceOverlay() const noexcept { return m_showPerformanceOverlay; }
        void ShowPerformanceOverlay(bool value);
        bool MuteHostSpeakers() const noexcept { return m_muteHostSpeakers; }
        void MuteHostSpeakers(bool value);
        bool AbsoluteMouseMode() const noexcept { return m_absoluteMouseMode; }
        void AbsoluteMouseMode(bool value);
        bool AbsoluteTouchMode() const noexcept { return m_absoluteTouchMode; }
        void AbsoluteTouchMode(bool value);
        bool SwapMouseButtons() const noexcept { return m_swapMouseButtons; }
        void SwapMouseButtons(bool value);
        bool ReverseScrollDirection() const noexcept { return m_reverseScrollDirection; }
        void ReverseScrollDirection(bool value);
        bool MultiController() const noexcept { return m_multiController; }
        void MultiController(bool value);
        bool SwapFaceButtons() const noexcept { return m_swapFaceButtons; }
        void SwapFaceButtons(bool value);
        bool GamepadMouse() const noexcept { return m_gamepadMouse; }
        void GamepadMouse(bool value);
        bool BackgroundGamepad() const noexcept { return m_backgroundGamepad; }
        void BackgroundGamepad(bool value);
        bool MuteOnFocusLoss() const noexcept { return m_muteOnFocusLoss; }
        void MuteOnFocusLoss(bool value);
        hstring BossKeyText() const { return m_bossKeyText; }
        void BossKeyText(hstring const& value);
        void ConnectionModeIndex(int32_t value);
        bool AllowRemoteControl() const { return m_allowRemoteControl; }
        void AllowRemoteControl(bool value);
        bool CloseToTray() const { return m_closeToTray; }
        void CloseToTray(bool value);
        bool HideToTrayOnMinimize() const { return m_hideToTrayOnMinimize; }
        void HideToTrayOnMinimize(bool value);
        bool ConfirmRemoteWindowClose() const noexcept { return m_confirmRemoteWindowClose; }
        void ConfirmRemoteWindowClose(bool value);
        bool KeepAwake() const { return m_keepAwake; }
        void KeepAwake(bool value);
        bool ShowSameAccountDevicesInSidebar() const { return m_showSameAccountDevicesInSidebar; }
        void ShowSameAccountDevicesInSidebar(bool value);
        bool ShowLocalDeviceInSidebar() const { return m_showLocalDeviceInSidebar; }
        void ShowLocalDeviceInSidebar(bool value);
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
            return m_standaloneFileTransferEnabled &&
                ((m_allowRemoteControl && m_hostAllowInputControl) || m_standaloneFileTransferExplicitlyEnabled);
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
        double SharedClipboardMaxSizeMb() const noexcept { return m_sharedClipboardMaxSizeMb; }
        void SharedClipboardMaxSizeMb(double value);
        bool HostAllowPrivacyScreen() const { return m_hostAllowPrivacyScreen; }
        void HostAllowPrivacyScreen(bool value);
        int32_t HostMaxWidth() const noexcept { return m_hostMaxWidth; }
        int32_t HostMaxHeight() const noexcept { return m_hostMaxHeight; }
        int32_t HostResolutionIndex() const noexcept;
        void HostResolutionIndex(int32_t value);
        hstring CustomHostResolutionLabel() const;
        ::winrt::Microsoft::UI::Xaml::Visibility CustomHostResolutionVisibility() const noexcept;
        int32_t HostMaxFps() const noexcept { return m_hostMaxFps; }
        void HostMaxFps(int32_t value);
        int32_t HostFrameRateIndex() const noexcept;
        void HostFrameRateIndex(int32_t value);
        hstring CustomHostFrameRateLabel() const;
        ::winrt::Microsoft::UI::Xaml::Visibility CustomHostFrameRateVisibility() const noexcept;
        void SetHostResolution(int32_t width, int32_t height);
        bool HostLimitVideoRates() const { return m_hostLimitVideoRates; }
        void HostLimitVideoRates(bool value);
        Microsoft::UI::Xaml::Visibility HostVideoRateLimitsVisibility() const noexcept
        {
            return m_hostLimitVideoRates ? Microsoft::UI::Xaml::Visibility::Visible : Microsoft::UI::Xaml::Visibility::Collapsed;
        }
        bool HostFixedFrameRate() const { return m_hostFixedFrameRate; }
        void HostFixedFrameRate(bool value);
        double HostMaxBitrate() const noexcept { return m_hostMaxBitrate; }
        void HostMaxBitrate(double value);
        hstring HostBitrateLabel() const;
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
        hstring LogSizeText() const { return m_logSizeText; }
        void LogSizeText(hstring const& value);
        hstring LogDescription() const { return m_logDescription; }
        void LogDescription(hstring const& value);
        ::winrt::Microsoft::UI::Xaml::Visibility LogStatusVisibility() const noexcept
        { return m_logStatus.empty() ? ::winrt::Microsoft::UI::Xaml::Visibility::Collapsed : ::winrt::Microsoft::UI::Xaml::Visibility::Visible; }
        hstring LogStatus() const { return m_logStatus; }
        void LogStatus(hstring const& value);
        hstring WakeMac() const { return m_wakeMac; }
        void WakeMac(hstring const& value);
        hstring WakeBroadcast() const { return m_wakeBroadcast; }
        void WakeBroadcast(hstring const& value);
        hstring WakeResult() const { return m_wakeResult; }
        void WakeResult(hstring const& value);
        bool GpuOptionsLoading() const noexcept { return m_gpuOptionsLoading; }
        void GpuOptionsLoading(bool value);
        bool CanSelectGpu() const noexcept { return !m_gpuOptionsLoading; }
        bool LocalLogBusy() const noexcept { return m_localLogBusy; }
        void LocalLogBusy(bool value);
        bool CanClearLocalLogs() const noexcept { return !m_localLogBusy; }
        hstring UpdateStatus() const { return m_updateStatus; }
        bool CanCheckForUpdates() const noexcept { return m_canCheckForUpdates; }
        void CanCheckForUpdates(bool value);
        void UpdateStatus(hstring const& value);
        Microsoft::UI::Xaml::Visibility UpdateArchiveLinkVisibility() const { return m_updateArchiveLinkVisibility; }
        void UpdateArchiveLinkVisibility(Microsoft::UI::Xaml::Visibility value);
        Windows::Foundation::Uri UpdateArchiveLinkUri() const { return m_updateArchiveLinkUri; }
        void UpdateArchiveLinkUri(Windows::Foundation::Uri const& value);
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
        WindowBackgroundState m_backgroundState{WindowBackgroundState::Missing};
        uint32_t m_windowAccentArgb{};
        bool m_backgroundHasAccent{}, m_hasManualAccent{}, m_windowBackgroundBusy{};
        hstring m_backgroundErrorKey{};
        bool m_localLogBusy{};
        bool m_gpuOptionsLoading{};
        hstring m_backgroundUrl{};
        bool m_useBackgroundAccent{true};
        int32_t m_languageIndex{};
        bool m_languageRestartRequired{};
        int32_t m_themeIndex{};
        int32_t m_connectionModeIndex{};
        int32_t m_uiDisplayModeIndex{};
        hstring m_localDeviceAlias;
        int32_t m_hostCodecIndex{}, m_hostEncoderIndex{};
        int32_t m_hostDisplayBehaviorIndex{};
        bool m_hostDisplayBehaviorEnabled{};
        bool m_hostSettingsEnabled{};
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
        int32_t m_videoCodecIndex{};
        int32_t m_videoDecoderIndex{};
        int32_t m_audioChannelsIndex{};
        void RebuildVideoOptions();
        void UpdateCustomVideoOptions(bool rebuild = false);
        std::vector<NativeDisplayMode> m_nativeDisplayModes;
        std::vector<std::pair<int32_t, int32_t>> m_resolutionModes;
        std::vector<int32_t> m_frameRateModes;
        std::size_t m_baseResolutionCount{}, m_baseFrameRateCount{};
        bool m_updatingVideoOptions{};
        ::winrt::Windows::Foundation::Collections::IObservableVector<::winrt::Osmium::ViewModels::ListEntry>
            m_videoResolutionOptions{single_threaded_observable_vector<::winrt::Osmium::ViewModels::ListEntry>()};
        ::winrt::Windows::Foundation::Collections::IObservableVector<::winrt::Osmium::ViewModels::ListEntry>
            m_videoFrameRateOptions{single_threaded_observable_vector<::winrt::Osmium::ViewModels::ListEntry>()};
        int32_t RecommendedVideoBitrate() const noexcept;
        void UpdateVideoBitrate(int32_t value);
        void RefreshVideoBitrate();
        ::winrt::Windows::Foundation::Collections::IObservableVector<::winrt::Osmium::ViewModels::ListEntry>
            m_encoderGpuOptions{single_threaded_observable_vector<::winrt::Osmium::ViewModels::ListEntry>()};
        ::winrt::Windows::Foundation::Collections::IObservableVector<::winrt::Osmium::ViewModels::ListEntry>
            m_decoderGpuOptions{single_threaded_observable_vector<::winrt::Osmium::ViewModels::ListEntry>()};
        int32_t m_encoderGpuIndex{}, m_decoderGpuIndex{};
        int32_t m_videoBitrate{20000};
        bool m_autoAdjustBitrate{}, m_unlockBitrate{};
        int32_t m_videoWidth{}, m_videoHeight{}, m_videoFrameRate{60};
        double m_customVideoWidth{}, m_customVideoHeight{}, m_customVideoFrameRate{};
        int32_t m_streamWindowModeIndex{};
        int32_t m_remoteDisplayModeIndex{};
        bool m_enableVsync{};
        bool m_enableFramePacing{};
        bool m_enableHdr{};
        bool m_enableYuv444{};
        bool m_showConnectionWarnings{};
        bool m_showConfigurationWarnings{};
        bool m_osdPositionLocked{};
        bool m_showPerformanceOverlay{};
        bool m_muteHostSpeakers{};
        bool m_absoluteMouseMode{};
        bool m_absoluteTouchMode{};
        bool m_swapMouseButtons{};
        bool m_reverseScrollDirection{};
        bool m_multiController{};
        bool m_swapFaceButtons{};
        bool m_gamepadMouse{};
        bool m_backgroundGamepad{};
        bool m_muteOnFocusLoss{};
        hstring m_bossKeyText;
        bool m_allowRemoteControl{};
        bool m_closeToTray{};
        bool m_hideToTrayOnMinimize{};
        bool m_confirmRemoteWindowClose{true};
        bool m_keepAwake{true};
        bool m_showSameAccountDevicesInSidebar{true};
        bool m_showLocalDeviceInSidebar{true};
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
        double m_sharedClipboardMaxSizeMb{8};
        bool m_hostAllowPrivacyScreen{};
        int32_t m_hostMaxWidth{0};
        int32_t m_hostMaxHeight{0};
        int32_t m_hostMaxFps{120};
        bool m_hostLimitVideoRates{};
        bool m_hostFixedFrameRate{};
        int32_t m_hostMaxBitrate{60000};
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
        hstring m_logSizeText{};
        hstring m_logDescription{};
        hstring m_wakeMac{};
        hstring m_wakeBroadcast{};
        hstring m_wakeResult{};
        hstring m_updateStatus{};
        ::winrt::Osmium::ViewModels::AccountViewModel m_managedAccount{nullptr};
        event<::winrt::Windows::Foundation::TypedEventHandler<::winrt::Osmium::ViewModels::RemoteDeviceEntry, bool>>
            m_deviceSidebarVisibilityRequested;
        bool m_canCheckForUpdates{true};
        Microsoft::UI::Xaml::Visibility m_updateArchiveLinkVisibility{Microsoft::UI::Xaml::Visibility::Collapsed};
        Windows::Foundation::Uri m_updateArchiveLinkUri{nullptr};
        winrt::Osmium::ViewModels::PageActionViewModel m_actions;
        event<Microsoft::UI::Xaml::Data::PropertyChangedEventHandler> m_propertyChanged;
    };
}

namespace winrt::Osmium::ViewModels::factory_implementation
{
    struct SettingsViewModel : SettingsViewModelT<SettingsViewModel, implementation::SettingsViewModel> {};
}
