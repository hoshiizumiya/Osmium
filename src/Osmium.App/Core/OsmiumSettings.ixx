export module Osmium.Core.OsmiumSettings;

import std;
import winrt.Windows.Foundation;
import Osmium.Core.DeviceIdentity;
import Osmium.Core.PortMappingTypes;

export namespace Osmium::Core
{
    enum class VideoCodecPreference { Auto = 0, H264 = 1, Hevc = 2, Av1 = 3 };
    enum class HardwarePreference { Auto = 0, ForceHardware = 1, ForceSoftware = 2 };
    enum class StreamWindowMode { Fullscreen = 0, BorderlessWindowed = 1, Windowed = 2 };
    enum class CaptureSysKeysMode { Off = 0, FullscreenOnly = 1, Always = 2 };
    enum class RemoteKeyboardMapping { Physical = 0, Layout = 1 };
    enum class AudioChannelConfig { Stereo = 0, Surround51 = 1, Surround71 = 2 };
    enum class RemoteConnectionMode { Auto = 0, PunchOnly = 1, DirectOnly = 2, RelayOnly = 3 };
    enum class UiWindowDisplayMode { Windowed = 0, Maximized = 1, Fullscreen = 2 };
    enum class RemoteDisplayMode { Fit = 0, Stretch = 1, Original = 2, Fill = 3, Expand = 4, Tile = 5 };
    enum class AppThemePreference { Light = 0, Dark = 1, System = 2 };
    enum class UiBackgroundType : std::int32_t { None = 0, NativeMica = 1, CustomMica = 2, NativeAcrylic = 3, CustomAcrylic = 4 };
    enum class UiMicaKind : std::int32_t { Base = 0, BaseAlt = 1 };
    enum class UiAcrylicKind : std::int32_t { Default = 0, Base = 1, Thin = 2 };
    enum class NetworkOsdSize { Small, Medium, Large };
    enum class OsdDetailLevel { Compact = 0, Standard = 1, Detailed = 2 };
    enum class RemoteMouseMode { ControllerMouse = 0, VirtualMouse = 1, SmartMode = 2 };
    enum class FileTransferDirection { Bidirectional = 0, ControllerToHostOnly = 1, HostToControllerOnly = 2 };
    enum class HostDisplayBehavior { Unchanged = 0, Extend = 1, Primary = 2, Only = 3, Mirrored = 4 };

    // Mirrored is retained for legacy settings but is not supported by the current engine.
    constexpr bool RequiresHostVirtualDisplay(HostDisplayBehavior behavior) noexcept
    {
        return behavior == HostDisplayBehavior::Extend || behavior == HostDisplayBehavior::Primary ||
            behavior == HostDisplayBehavior::Only;
    }

    struct RecentSessionRecord final
    {
        std::wstring DeviceId;
        std::wstring Alias;
        std::optional<std::wstring> Remark;
        winrt::Windows::Foundation::DateTime LastConnectedAt{ winrt::clock::now() };
        std::wstring FormattedId() const { return DeviceIdentity::FormatDeviceId(DeviceId); }
        std::wstring DisplayName() const;
    };

    struct RemoteSessionProfile final
    {
        int TargetWidth{};
        int TargetHeight{};
        int ScalePercent{ 100 };
        int Fps{};
        bool AutoAdjustBitrate{};
        int BitrateKbps{};
        bool EnableHdr{};
        bool EnableYuv444{};
        bool EnableVsync{};
        std::optional<RemoteMouseMode> MouseMode;
        RemoteKeyboardMapping KeyboardMapping{ RemoteKeyboardMapping::Physical };
        bool PreferVirtualKeyboard{};
        bool VirtualSpeaker{};
        bool VirtualMic{};
        std::wstring LocalMicDeviceId;
        bool SharedClipboard{};
        bool FileTransfer{};
        int DisplayIndex{ -1 };
        bool PrivacyScreen{};
        bool IsMaximized{ true };
    };

    struct RemoteOsdPosition final
    {
        double X{1}, Y{1};
        bool operator==(RemoteOsdPosition const&) const = default;
    };

    struct RemoteOsdLayout final
    {
        std::optional<RemoteOsdPosition> Performance, Network;
        bool operator==(RemoteOsdLayout const&) const = default;
    };

    struct RemoteSessionWindowSize final
    {
        int Width{};
        int Height{};
        bool IsMaximized{ true };
    };

    class OsmiumSettings final
    {
    public:
        static constexpr std::size_t RecentSessionLimit = 12;
        static constexpr int DefaultLanPort = 47642;
        static constexpr std::wstring_view FixedSignalingServerUrl = L"wss://api.osmiumremote.org";
        static constexpr int MinStreamFps = 10;
        static constexpr int MaxStreamWidth = 8192;
        static constexpr int MaxStreamHeight = 4320;
        static constexpr int MaxStreamFps = 460;
        static constexpr int FollowHostFps = -1;
        static constexpr int LocalDisplayFps = -2;
        static constexpr std::array<int, 10> StreamFpsPresets{ 30, 60, 90, 120, 144, 165, 180, 240, 360, MaxStreamFps };

        std::vector<PortMappingRule> PortMappingRules;
        int ParallelFileTransfers{ 3 };
        std::wstring SignalingServerOverride;
        std::optional<std::wstring> LastAnnouncedUpdateVersion;
        std::vector<std::wstring> DismissedAnnouncementIds;
        int StunPortOverride{};
        RemoteConnectionMode ConnectionMode{ RemoteConnectionMode::Auto };
        bool AutomaticRelayFallback{true};
        std::uint32_t BossKeyModifiers{7};
        std::uint32_t BossKeyVirtualKey{0x42};
        bool ShowLaunchAnimation{true};
        bool ConservativeNatPunch{};
        bool BypassLocalProxy{ true };
        bool EnableEncryption{ true };
        bool AllowRemoteControl{ true };
        bool AllowLanRemoteControl{};
        int LanListenPort{ DefaultLanPort };
        bool RequireApprovalDialog{};
        RemoteDisplayMode DisplayMode{ RemoteDisplayMode::Fit };
        bool FullscreenBarOnLeft{};
        int ClientOutputVolume{ 100 };
        int HostDisplayIndex{};
        int HostMaxWidth{};
        int HostMaxHeight{};
        HostDisplayBehavior HostDisplayBehaviorMode{ HostDisplayBehavior::Unchanged };
        bool HostLimitVideoRates{};
        bool HostFixedFrameRate{};
        bool HostWakeDisplayOnConnect{true};
        int HostMaxFps{ 120 };
        int HostMaxBitrateKbps{ 60000 };
        VideoCodecPreference HostCodec{ VideoCodecPreference::Auto };
        HardwarePreference HostEncoderMode{ HardwarePreference::Auto };
        bool HostCaptureAudio{ true };
        bool HostAllowInputControl{ true };
        bool HostCaptureCursor{ true };
        bool HostAllowPrivacyScreen{ true };
        bool HostDisableEnergySaverDuringSession{ true };
        bool HostUsePrivacyWallpaper{};
        bool HostAllowRemoteDriverMgmt{ true };
        bool HostRequireDriverConfirm{};
        int SettingsSchemaVersion{};
        int TargetWidth{};
        int TargetHeight{};
        int Fps{ 60 };
        int BitrateKbps{ 20000 };
        bool UnlockBitrate{};
        bool AutoAdjustBitrate{ true };
        int PacketSize{ 1240 };
        StreamWindowMode WindowMode{ StreamWindowMode::Windowed };
        VideoCodecPreference VideoCodec{ VideoCodecPreference::Auto };
        HardwarePreference VideoDecoderMode{ HardwarePreference::Auto };
        std::wstring PreferredEncoderGpuId;
        std::wstring PreferredEncoderGpuName;
        std::wstring PreferredDecoderGpuId;
        std::wstring PreferredDecoderGpuName;
        bool EnableVsync{ true };
        bool EnableFramePacing{};
        bool EnableHdr{};
        bool EnableYuv444{};
        bool ShowPerformanceOverlay{};
        bool ShowNetworkOsd{};
        bool OsdPositionLocked{};
        NetworkOsdSize NetworkOverlaySize{NetworkOsdSize::Medium};
        OsdDetailLevel OsdDetailLevel{ OsdDetailLevel::Standard };
        int ClientScalePercent{ 100 };
        bool ShowConnectionWarnings{ true };
        bool ShowConfigurationWarnings{ true };
        AudioChannelConfig AudioChannels{ AudioChannelConfig::Stereo };
        bool MuteHostSpeakers{};
        bool MuteOnFocusLoss{};
        std::wstring PreferredLocalMicDeviceId;
        bool AbsoluteMouseMode{ true };
        RemoteMouseMode PreferredMouseMode{ RemoteMouseMode::SmartMode };
        bool AbsoluteTouchMode{ true };
        bool SwapMouseButtons{};
        bool ReverseScrollDirection{};
        CaptureSysKeysMode CaptureSysKeys{ CaptureSysKeysMode::FullscreenOnly };
        bool MultiController{ true };
        bool SwapFaceButtons{};
        bool GamepadMouse{ true };
        bool BackgroundGamepad{};
        UiWindowDisplayMode UiDisplayMode{ UiWindowDisplayMode::Windowed };
        AppThemePreference UiTheme{ AppThemePreference::Light };
        std::optional<std::uint32_t> ThemeAccentArgb;
        bool UseBackgroundAccent{ true };
        // Appearance preferences are stored in settings.json with the rest of Osmium's UI settings.
        UiBackgroundType BackgroundType{ UiBackgroundType::NativeMica };
        UiMicaKind MicaType{ UiMicaKind::BaseAlt };
        UiAcrylicKind AcrylicType{ UiAcrylicKind::Default };
        bool BackdropUseFallback{ true };
        std::uint32_t BackdropFallbackColor{ 0xFF202020u };
        std::uint32_t BackdropTintColor{ 0xFF202020u };
        double BackdropLuminosityOpacity{ 0.8 };
        double BackdropTintOpacity{ 0.8 };
        bool BackdropEnableWhenInactive{ true };
        bool ApplyBackgroundToSecondaryWindows{ true };
        bool KeepAwake{ true };
        bool CloseToTray{};
        bool HideToTrayOnMinimize{};
        bool ConfirmRemoteWindowClose{true};
        bool HostNotifyOnConnect{ true };
        bool HostFlashTaskbarOnConnect{ true };
        bool HostLockWindowDuringRemote{};
        bool HostLockScreenAfterSession{};
        bool HostPopupWindowOnConnect{};
        bool HostPopupWindowOnlyNonSameAccount{};
        bool HostAllowFileTransfer{ true };
        bool HostAllowRemotePower{};
        bool HostAllowQuickLaunch{};
        bool EnableSharedClipboard{};
        bool SharedClipboardSyncImages{ true };
        // Older builds persisted true even when the user never touched the file switch.
        bool StandaloneFileTransferEnabled{true};
        bool StandaloneFileTransferExplicitlyEnabled{};
        bool AllowStandaloneFiles(bool remoteAllowed, bool inputAllowed) const noexcept
        {
            return StandaloneFileTransferEnabled && ((remoteAllowed && inputAllowed) || StandaloneFileTransferExplicitlyEnabled);
        }
        int SharedClipboardMaxSizeMb{ 8 };
        bool EnableFileTransfer{};
        FileTransferDirection FileTransferDirection{ FileTransferDirection::Bidirectional };
        int FileTransferMaxSizeMb{ 256 };
        bool AdvancedSettingsUnlocked{};
        int AdvStunProbeTimeoutMs{ 3500 };
        int AdvP2pPunchTimeoutMs{ 1800 };
        int AdvP2pMaxAttempts{ 2 };
        int AdvKcpMode{};
        int AdvKcpIntervalMs{ 10 };
        int AdvKcpMinRtoMs{ 20 };
        int AdvKcpWndSize{ 128 };
        bool AdvRelayAutoUpgradeP2p{ true };
        int AdvRelayUpgradeInitialDelaySec{ 1 };
        int AdvRelayUpgradeIntervalSec{ 15 };
        int AdvRelayMaxVideoQueueKb{ 512 };
        int AdvRelaySendWindowMaxKb{ 1024 };
        int AdvRelayConnectTimeoutMs{ 12000 };
        int AdvRelaySilenceTimeoutMs{ 4000 };
        int AdvRelayMaxBitrateKbps{ 16000 };
        int AdvSwapChainBufferCount{ 2 };
        int AdvPresentSyncMode{};
        int AdvSwDecodeThreads{ 4 };
        bool AdvHostGpuZeroCopyEncode{ true };
        int AdvHostFecMode{};
        int AdvHostCaptureMode{};
        bool HostAllowVirtualKeyboard{};
        bool ShowSameAccountDevicesInSidebar{ true };
        bool ShowLocalDeviceInSidebar{ true };
        std::set<std::wstring, std::less<>> HiddenSidebarDeviceIds;
        std::wstring Language{ L"auto" };
        std::vector<RecentSessionRecord> RecentSessions;
        std::map<std::wstring, RemoteSessionProfile, std::less<>> RemoteSessionProfiles;
        std::map<std::wstring, RemoteSessionWindowSize, std::less<>> RemoteSessionWindowSizes;
        std::map<std::wstring, RemoteOsdLayout, std::less<>> RemoteSessionOsdLayouts;

        bool RecordRecentSession(std::wstring_view deviceId, std::wstring_view alias);
        bool SetRecentSessionRemark(std::wstring_view deviceId, std::wstring_view remark);
        bool RemoveRecentSession(std::wstring_view deviceId);
        bool RelayOnly() const noexcept { return ConnectionMode == RemoteConnectionMode::RelayOnly; }
        void RelayOnly(bool value) noexcept;
        std::wstring SignalingServerUrl() const;
        static int ResolveStreamFps(int preference, int localHz = 0, int hostHz = 0) noexcept;
        static int GetDefaultBitrateKbps(int width, int height, int fps, bool yuv444 = false) noexcept;
        void ResetAdvancedSettingsToDefaults() noexcept;
        int EffectiveStunProbeTimeoutMs() const noexcept;
        int EffectiveP2pPunchTimeoutMs() const noexcept;
        int EffectiveP2pMaxAttempts() const noexcept;
        bool EffectiveKcpAllowed() const noexcept;
        bool EffectiveRelayAutoUpgrade(bool relayOnly) const noexcept;
        int EffectiveRelayUpgradeInitialDelayMs() const noexcept;
        int EffectiveRelayUpgradeIntervalMs() const noexcept;
        int EffectiveRelayConnectTimeoutMs() const noexcept;
        int EffectiveRelaySilenceTimeoutMs() const noexcept;
        int EffectiveRelayMaxVideoQueueKb() const noexcept;
        int EffectiveRelaySendWindowMaxKb() const noexcept;
        int EffectiveRelayMaxBitrateKbps() const noexcept;
    };
}
