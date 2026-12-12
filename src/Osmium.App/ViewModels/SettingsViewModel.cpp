#include "XamlWorkaround.h"
#include "ViewModels/SettingsViewModel.h"
#if __has_include("ViewModels/SettingsViewModel.g.cpp")
#include "ViewModels/SettingsViewModel.g.cpp"
#endif

import std;

namespace winrt::Osmium::ViewModels::implementation
{
    namespace
    {
        double ClampAdvancedNumber(double value, double fallback, double minimum, double maximum) noexcept
        {
            if (!std::isfinite(value)) value = fallback;
            return std::clamp(std::round(value), minimum, maximum);
        }
    }

    void SettingsViewModel::Notify(wchar_t const* propertyName)
    {
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{propertyName});
    }

    void SettingsViewModel::SystemServiceStatus(hstring const& value)
    {
        if (m_systemServiceStatus == value) return;
        m_systemServiceStatus = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"SystemServiceStatus"});
    }

    void SettingsViewModel::LanguageIndex(int32_t value)
    {
        if (m_languageIndex == value) return;
        m_languageIndex = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"LanguageIndex"});
    }

    void SettingsViewModel::LanguageRestartRequired(bool value)
    {
        if (m_languageRestartRequired == value) return;
        m_languageRestartRequired = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{ L"LanguageRestartRequired" });
    }

    void SettingsViewModel::ThemeIndex(int32_t value)
    {
        if (m_themeIndex == value) return;
        m_themeIndex = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"ThemeIndex"});
    }

    void SettingsViewModel::ConnectionModeIndex(int32_t value)
    {
        if (m_connectionModeIndex == value) return;
        m_connectionModeIndex = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"ConnectionModeIndex"});
    }

    void SettingsViewModel::UiDisplayModeIndex(int32_t value)
    {
        value = std::clamp(value, 0, 2);
        if (m_uiDisplayModeIndex == value) return;
        m_uiDisplayModeIndex = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"UiDisplayModeIndex"});
    }

    void SettingsViewModel::HostDisplayBehaviorIndex(int32_t value)
    {
        value = std::clamp(value, 0, 3);
        if (m_hostDisplayBehaviorIndex == value) return;
        m_hostDisplayBehaviorIndex = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostDisplayBehaviorIndex"});
    }

    void SettingsViewModel::HostDisplayBehaviorEnabled(bool value)
    {
        if (m_hostDisplayBehaviorEnabled == value) return;
        m_hostDisplayBehaviorEnabled = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostDisplayBehaviorEnabled"});
    }

    void SettingsViewModel::AdvancedSettingsUnlocked(bool value)
    {
        if (m_advancedSettingsUnlocked == value) return;
        m_advancedSettingsUnlocked = value;
        Notify(L"AdvancedSettingsUnlocked");
        Notify(L"AdvancedSettingsControlOpacity");
        Notify(L"AdvancedSettingsControlHitTestVisible");
        Notify(L"KcpTuningEnabled");
        Notify(L"RelayUpgradeTuningEnabled");
    }

    void SettingsViewModel::AdvStunProbeTimeoutMs(double value)
    {
        SetAdvancedProperty(m_advStunProbeTimeoutMs, ClampAdvancedNumber(value, 3500, 1000, 10000), L"AdvStunProbeTimeoutMs");
    }

    void SettingsViewModel::AdvP2pPunchTimeoutMs(double value)
    {
        SetAdvancedProperty(m_advP2pPunchTimeoutMs, ClampAdvancedNumber(value, 1800, 600, 6000), L"AdvP2pPunchTimeoutMs");
    }

    void SettingsViewModel::AdvP2pMaxAttempts(double value)
    {
        SetAdvancedProperty(m_advP2pMaxAttempts, ClampAdvancedNumber(value, 2, 1, 5), L"AdvP2pMaxAttempts");
    }

    void SettingsViewModel::AdvKcpModeIndex(int32_t value)
    {
        value = std::clamp(value, 0, 1);
        if (m_advKcpModeIndex == value) return;
        m_advKcpModeIndex = value;
        Notify(L"AdvKcpModeIndex");
        Notify(L"KcpTuningEnabled");
    }

    void SettingsViewModel::AdvKcpIntervalMs(double value)
    {
        SetAdvancedProperty(m_advKcpIntervalMs, ClampAdvancedNumber(value, 10, 5, 40), L"AdvKcpIntervalMs");
    }

    void SettingsViewModel::AdvKcpMinRtoMs(double value)
    {
        SetAdvancedProperty(m_advKcpMinRtoMs, ClampAdvancedNumber(value, 20, 10, 100), L"AdvKcpMinRtoMs");
    }

    void SettingsViewModel::AdvKcpWndSize(double value)
    {
        SetAdvancedProperty(m_advKcpWndSize, ClampAdvancedNumber(value, 128, 32, 512), L"AdvKcpWndSize");
    }

    void SettingsViewModel::AdvRelayAutoUpgradeP2p(bool value)
    {
        if (m_advRelayAutoUpgradeP2p == value) return;
        m_advRelayAutoUpgradeP2p = value;
        Notify(L"AdvRelayAutoUpgradeP2p");
        Notify(L"RelayUpgradeTuningEnabled");
    }

    void SettingsViewModel::AdvRelayUpgradeInitialDelaySec(double value)
    {
        SetAdvancedProperty(m_advRelayUpgradeInitialDelaySec, ClampAdvancedNumber(value, 1, 1, 120), L"AdvRelayUpgradeInitialDelaySec");
    }

    void SettingsViewModel::AdvRelayUpgradeIntervalSec(double value)
    {
        SetAdvancedProperty(m_advRelayUpgradeIntervalSec, ClampAdvancedNumber(value, 15, 10, 180), L"AdvRelayUpgradeIntervalSec");
    }

    void SettingsViewModel::AdvRelayMaxVideoQueueKb(double value)
    {
        SetAdvancedProperty(m_advRelayMaxVideoQueueKb, ClampAdvancedNumber(value, 512, 128, 2048), L"AdvRelayMaxVideoQueueKb");
    }

    void SettingsViewModel::AdvRelaySendWindowMaxKb(double value)
    {
        SetAdvancedProperty(m_advRelaySendWindowMaxKb, ClampAdvancedNumber(value, 1024, 256, 4096), L"AdvRelaySendWindowMaxKb");
    }

    void SettingsViewModel::AdvRelayConnectTimeoutMs(double value)
    {
        SetAdvancedProperty(m_advRelayConnectTimeoutMs, ClampAdvancedNumber(value, 12000, 4000, 30000), L"AdvRelayConnectTimeoutMs");
    }

    void SettingsViewModel::AdvRelaySilenceTimeoutMs(double value)
    {
        SetAdvancedProperty(m_advRelaySilenceTimeoutMs, ClampAdvancedNumber(value, 4000, 2000, 15000), L"AdvRelaySilenceTimeoutMs");
    }

    void SettingsViewModel::AdvRelayMaxBitrateKbps(double value)
    {
        SetAdvancedProperty(m_advRelayMaxBitrateKbps, ClampAdvancedNumber(value, 16000, 2000, 60000), L"AdvRelayMaxBitrateKbps");
    }

    void SettingsViewModel::AdvSwapChainBufferCountIndex(int32_t value)
    {
        SetAdvancedProperty(m_advSwapChainBufferCountIndex, std::clamp(value, 0, 1), L"AdvSwapChainBufferCountIndex");
    }

    void SettingsViewModel::AdvPresentSyncModeIndex(int32_t value)
    {
        SetAdvancedProperty(m_advPresentSyncModeIndex, std::clamp(value, 0, 2), L"AdvPresentSyncModeIndex");
    }

    void SettingsViewModel::AdvSwDecodeThreads(double value)
    {
        SetAdvancedProperty(m_advSwDecodeThreads, ClampAdvancedNumber(value, 4, 0, 16), L"AdvSwDecodeThreads");
    }

    void SettingsViewModel::AdvHostGpuZeroCopyEncode(bool value)
    {
        SetAdvancedProperty(m_advHostGpuZeroCopyEncode, value, L"AdvHostGpuZeroCopyEncode");
    }

    void SettingsViewModel::AdvHostFecModeIndex(int32_t value)
    {
        SetAdvancedProperty(m_advHostFecModeIndex, std::clamp(value, 0, 1), L"AdvHostFecModeIndex");
    }

    void SettingsViewModel::AdvHostCaptureModeIndex(int32_t value)
    {
        SetAdvancedProperty(m_advHostCaptureModeIndex, std::clamp(value, 0, 1), L"AdvHostCaptureModeIndex");
    }

    void SettingsViewModel::AutomaticRelayFallback(bool value)
    {
        if (m_automaticRelayFallback == value) return;
        m_automaticRelayFallback = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"AutomaticRelayFallback"});
    }

    void SettingsViewModel::ShowLaunchAnimation(bool value)
    {
        if (m_showLaunchAnimation == value) return;
        m_showLaunchAnimation = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"ShowLaunchAnimation"});
    }

    void SettingsViewModel::BossKeyText(hstring const& value)
    {
        if (m_bossKeyText == value) return;
        m_bossKeyText = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"BossKeyText"});
    }

    void SettingsViewModel::AllowRemoteControl(bool value)
    {
        if (m_allowRemoteControl == value) return;
        m_allowRemoteControl = value;
        Notify(L"StandaloneFileTransferEnabled");
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"AllowRemoteControl"});
    }

    void SettingsViewModel::CloseToTray(bool value)
    {
        if (m_closeToTray == value) return;
        m_closeToTray = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"CloseToTray"});
    }

    void SettingsViewModel::HideToTrayOnMinimize(bool value)
    {
        if (m_hideToTrayOnMinimize == value) return;
        m_hideToTrayOnMinimize = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HideToTrayOnMinimize"});
    }

    void SettingsViewModel::KeepAwake(bool value)
    {
        if (m_keepAwake == value) return;
        m_keepAwake = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"KeepAwake"});
    }

    void SettingsViewModel::ShowSameAccountDevicesInSidebar(bool value)
    {
        if (m_showSameAccountDevicesInSidebar == value) return;
        m_showSameAccountDevicesInSidebar = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"ShowSameAccountDevicesInSidebar"});
    }

    void SettingsViewModel::ShowLocalDeviceInSidebar(bool value)
    {
        if (m_showLocalDeviceInSidebar == value) return;
        m_showLocalDeviceInSidebar = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"ShowLocalDeviceInSidebar"});
    }

    void SettingsViewModel::ShowSameAccountDevicesLabel(hstring const& value)
    {
        if (m_showSameAccountDevicesLabel == value) return;
        m_showSameAccountDevicesLabel = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"ShowSameAccountDevicesLabel"});
    }

    void SettingsViewModel::ShowLocalDeviceLabel(hstring const& value)
    {
        if (m_showLocalDeviceLabel == value) return;
        m_showLocalDeviceLabel = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"ShowLocalDeviceLabel"});
    }

    void SettingsViewModel::AutoStart(bool value)
    {
        if (m_autoStart == value) return;
        m_autoStart = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"AutoStart"});
    }

    void SettingsViewModel::ServiceAutoStart(bool value)
    {
        if (m_serviceAutoStart == value) return;
        m_serviceAutoStart = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"ServiceAutoStart"});
    }

    void SettingsViewModel::RequireApproval(bool value)
    {
        if (m_requireApproval == value) return;
        m_requireApproval = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"RequireApproval"});
    }

    void SettingsViewModel::EnableEncryption(bool value)
    {
        if (m_enableEncryption == value) return;
        m_enableEncryption = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"EnableEncryption"});
    }

    void SettingsViewModel::HostCaptureAudio(bool value)
    {
        if (m_hostCaptureAudio == value) return;
        m_hostCaptureAudio = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostCaptureAudio"});
    }

    void SettingsViewModel::HostAllowInputControl(bool value)
    {
        if (m_hostAllowInputControl == value) return;
        m_hostAllowInputControl = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostAllowInputControl"});
    }

    void SettingsViewModel::HostCaptureCursor(bool value)
    {
        if (m_hostCaptureCursor == value) return;
        m_hostCaptureCursor = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostCaptureCursor"});
    }

    void SettingsViewModel::HostAllowRemoteDriverMgmt(bool value)
    {
        if (m_hostAllowRemoteDriverMgmt == value) return;
        m_hostAllowRemoteDriverMgmt = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostAllowRemoteDriverMgmt"});
    }

    void SettingsViewModel::HostRequireDriverConfirm(bool value)
    {
        if (m_hostRequireDriverConfirm == value) return;
        m_hostRequireDriverConfirm = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostRequireDriverConfirm"});
    }

    void SettingsViewModel::HostAllowRemotePower(bool value)
    {
        if (m_hostAllowRemotePower == value) return;
        m_hostAllowRemotePower = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostAllowRemotePower"});
    }

    void SettingsViewModel::HostAllowQuickLaunch(bool value)
    {
        if (m_hostAllowQuickLaunch == value) return;
        m_hostAllowQuickLaunch = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostAllowQuickLaunch"});
    }

    void SettingsViewModel::HostAllowFileTransfer(bool value)
    {
        if (m_hostAllowFileTransfer == value) return;
        m_hostAllowFileTransfer = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostAllowFileTransfer"});
    }

    void SettingsViewModel::LoadStandaloneFileTransfer(bool enabled, bool explicitlyEnabled)
    {
        m_standaloneFileTransferEnabled = enabled;
        m_standaloneFileTransferExplicitlyEnabled = explicitlyEnabled;
        m_standaloneFileTransferChanged = false;
        Notify(L"StandaloneFileTransferEnabled");
    }

    void SettingsViewModel::StandaloneFileTransferEnabled(bool value)
    {
        if (StandaloneFileTransferEnabled() == value) return;
        m_standaloneFileTransferEnabled = value;
        m_standaloneFileTransferExplicitlyEnabled = value;
        m_standaloneFileTransferChanged = true;
        Notify(L"StandaloneFileTransferEnabled");
    }

    void SettingsViewModel::HostAllowVirtualKeyboard(bool value)
    {
        if (m_hostAllowVirtualKeyboard == value) return;
        m_hostAllowVirtualKeyboard = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostAllowVirtualKeyboard"});
    }

    void SettingsViewModel::HostWakeDisplayOnConnect(bool value)
    {
        if (m_hostWakeDisplayOnConnect == value) return;
        m_hostWakeDisplayOnConnect = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostWakeDisplayOnConnect"});
    }

    void SettingsViewModel::HostDisableEnergySaver(bool value)
    {
        if (m_hostDisableEnergySaver == value) return;
        m_hostDisableEnergySaver = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostDisableEnergySaver"});
    }

    void SettingsViewModel::HostNotifyOnConnect(bool value)
    {
        if (m_hostNotifyOnConnect == value) return;
        m_hostNotifyOnConnect = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostNotifyOnConnect"});
    }

    void SettingsViewModel::HostFlashTaskbarOnConnect(bool value)
    {
        if (m_hostFlashTaskbarOnConnect == value) return;
        m_hostFlashTaskbarOnConnect = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostFlashTaskbarOnConnect"});
    }

    void SettingsViewModel::HostLockWindowDuringRemote(bool value)
    {
        if (m_hostLockWindowDuringRemote == value) return;
        m_hostLockWindowDuringRemote = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostLockWindowDuringRemote"});
    }

    void SettingsViewModel::HostLockScreenAfterSession(bool value)
    {
        if (m_hostLockScreenAfterSession == value) return;
        m_hostLockScreenAfterSession = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostLockScreenAfterSession"});
    }

    void SettingsViewModel::HostPopupWindowOnConnect(bool value)
    {
        if (m_hostPopupWindowOnConnect == value) return;
        m_hostPopupWindowOnConnect = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostPopupWindowOnConnect"});
        if (!value && m_hostPopupWindowOnlyNonSameAccount)
        {
            m_hostPopupWindowOnlyNonSameAccount = false;
            m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostPopupWindowOnlyNonSameAccount"});
        }
    }

    void SettingsViewModel::HostPopupWindowOnlyNonSameAccount(bool value)
    {
        if (m_hostPopupWindowOnlyNonSameAccount == value) return;
        m_hostPopupWindowOnlyNonSameAccount = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostPopupWindowOnlyNonSameAccount"});
        if (value && !m_hostPopupWindowOnConnect)
        {
            m_hostPopupWindowOnConnect = true;
            m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostPopupWindowOnConnect"});
        }
    }

    void SettingsViewModel::HostUsePrivacyWallpaper(bool value)
    {
        if (m_hostUsePrivacyWallpaper == value) return;
        m_hostUsePrivacyWallpaper = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostUsePrivacyWallpaper"});
    }

    void SettingsViewModel::EnableSharedClipboard(bool value)
    {
        if (m_enableSharedClipboard == value) return;
        m_enableSharedClipboard = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"EnableSharedClipboard"});
    }

    void SettingsViewModel::SharedClipboardImages(bool value)
    {
        if (m_sharedClipboardImages == value) return;
        m_sharedClipboardImages = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"SharedClipboardImages"});
    }

    void SettingsViewModel::HostAllowPrivacyScreen(bool value)
    {
        if (m_hostAllowPrivacyScreen == value) return;
        m_hostAllowPrivacyScreen = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostAllowPrivacyScreen"});
    }

    void SettingsViewModel::HostMaxWidth(hstring const& value)
    {
        if (m_hostMaxWidth == value) return;
        m_hostMaxWidth = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostMaxWidth"});
    }

    void SettingsViewModel::HostMaxHeight(hstring const& value)
    {
        if (m_hostMaxHeight == value) return;
        m_hostMaxHeight = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostMaxHeight"});
    }

    void SettingsViewModel::HostMaxFps(hstring const& value)
    {
        if (m_hostMaxFps == value) return;
        m_hostMaxFps = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostMaxFps"});
    }

    void SettingsViewModel::HostFixedFrameRate(bool value)
    {
        if (m_hostFixedFrameRate == value) return;
        m_hostFixedFrameRate = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostFixedFrameRate"});
    }

    void SettingsViewModel::HostMaxBitrate(hstring const& value)
    {
        if (m_hostMaxBitrate == value) return;
        m_hostMaxBitrate = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"HostMaxBitrate"});
    }

    void SettingsViewModel::FixedAccessCode(hstring const& value)
    {
        if (m_fixedAccessCode == value) return;
        m_fixedAccessCode = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"FixedAccessCode"});
    }

    void SettingsViewModel::UseFixedAccessCode(bool value)
    {
        if (m_useFixedAccessCode == value) return;
        m_useFixedAccessCode = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"UseFixedAccessCode"});
    }

    void SettingsViewModel::RefreshPolicyIndex(int32_t value)
    {
        if (m_refreshPolicyIndex == value) return;
        m_refreshPolicyIndex = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"RefreshPolicyIndex"});
    }

    void SettingsViewModel::CredentialDeviceId(hstring const& value)
    {
        if (m_credentialDeviceId == value) return;
        m_credentialDeviceId = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"CredentialDeviceId"});
    }

    void SettingsViewModel::Passphrase(hstring const& value)
    {
        if (m_passphrase == value) return;
        m_passphrase = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"Passphrase"});
    }

    void SettingsViewModel::CredentialUsername(hstring const& value)
    {
        if (m_credentialUsername == value) return;
        m_credentialUsername = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"CredentialUsername"});
    }

    void SettingsViewModel::CredentialSecret(hstring const& value)
    {
        if (m_credentialSecret == value) return;
        m_credentialSecret = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"CredentialSecret"});
    }

    void SettingsViewModel::CredentialPrivateKey(hstring const& value)
    {
        if (m_credentialPrivateKey == value) return;
        m_credentialPrivateKey = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"CredentialPrivateKey"});
    }

    void SettingsViewModel::CredentialHostKey(hstring const& value)
    {
        if (m_credentialHostKey == value) return;
        m_credentialHostKey = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"CredentialHostKey"});
    }

    void SettingsViewModel::StoredCredentials(hstring const& value)
    {
        if (m_storedCredentials == value) return;
        m_storedCredentials = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"StoredCredentials"});
    }

    void SettingsViewModel::WallpaperDeviceId(hstring const& value)
    {
        if (m_wallpaperDeviceId == value) return;
        m_wallpaperDeviceId = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"WallpaperDeviceId"});
    }

    void SettingsViewModel::WallpaperPath(hstring const& value)
    {
        if (m_wallpaperPath == value) return;
        m_wallpaperPath = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"WallpaperPath"});
    }

    void SettingsViewModel::LogStatus(hstring const& value)
    {
        if (m_logStatus == value) return;
        m_logStatus = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"LogStatus"});
    }

    void SettingsViewModel::WakeMac(hstring const& value)
    {
        if (m_wakeMac == value) return;
        m_wakeMac = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"WakeMac"});
    }

    void SettingsViewModel::WakeBroadcast(hstring const& value)
    {
        if (m_wakeBroadcast == value) return;
        m_wakeBroadcast = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"WakeBroadcast"});
    }

    void SettingsViewModel::WakeResult(hstring const& value)
    {
        if (m_wakeResult == value) return;
        m_wakeResult = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"WakeResult"});
    }

    void SettingsViewModel::UpdateStatus(hstring const& value)
    {
        if (m_updateStatus == value) return;
        m_updateStatus = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"UpdateStatus"});
    }

    void SettingsViewModel::UpdateInstallerLinkVisibility(Microsoft::UI::Xaml::Visibility value)
    {
        if (m_updateInstallerLinkVisibility == value) return;
        m_updateInstallerLinkVisibility = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"UpdateInstallerLinkVisibility"});
    }

    void SettingsViewModel::UpdatePortableLinkVisibility(Microsoft::UI::Xaml::Visibility value)
    {
        if (m_updatePortableLinkVisibility == value) return;
        m_updatePortableLinkVisibility = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"UpdatePortableLinkVisibility"});
    }

    void SettingsViewModel::UpdatePortableLinkUri(Windows::Foundation::Uri const& value)
    {
        if (m_updatePortableLinkUri == value) return;
        m_updatePortableLinkUri = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"UpdatePortableLinkUri"});
    }
}
