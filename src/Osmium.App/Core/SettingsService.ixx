export module Osmium.Core.SettingsService;

import std;
import winrt_base;
import Osmium.Core.OsmiumSettings;
import Osmium.Core.NativeEngineApi;

export namespace Osmium::Core
{
    enum class HostAccessMode { Temporary, Approval, Fixed };

    struct LocalProfile
    {
        winrt::hstring deviceName;
        winrt::hstring deviceId;
        winrt::hstring deviceSecret;
        winrt::hstring temporaryAccessCode;
        winrt::hstring language;
        winrt::hstring theme;
        winrt::hstring fixedAccessCode;
        winrt::hstring refreshPolicy;
        winrt::hstring signalingServerOverride;
        bool useFixedAccessCode{};
        bool bypassLocalProxy{true};
        bool allowRemoteControl{true};
        bool hostAllowRemotePower{};
        bool hostAllowQuickLaunch{};
        bool requireApprovalDialog{};
        bool enableEncryption{true};
        int hostDisplayIndex{};
        int hostMaxWidth{1920};
        int hostMaxHeight{1080};
        int hostMaxFps{120};
        int hostMaxBitrateKbps{60000};
        bool hostLimitVideoRates{};
        bool hostCaptureAudio{true};
        bool hostAllowInputControl{true};
        bool hostCaptureCursor{true};
        bool hostAllowPrivacyScreen{true};
        bool hostUsePrivacyWallpaper{};
        bool hostAllowVirtualKeyboard{};
        bool hostAllowRemoteDriverMgmt{};
        bool hostRequireDriverConfirm{true};

        HostAccessMode AccessMode() const noexcept
        {
            if (useFixedAccessCode && !fixedAccessCode.empty()) return HostAccessMode::Fixed;
            return requireApprovalDialog ? HostAccessMode::Approval : HostAccessMode::Temporary;
        }
    };

    class SettingsService final
    {
    public:
        explicit SettingsService(std::filesystem::path const& executableDirectory);
        SettingsService(std::filesystem::path const& executableDirectory,
            std::filesystem::path const& dataDirectoryOverride, bool serviceHostMode);
        void EnsureIdentity() const;
        bool HasStoredIdentity() const;
        std::filesystem::path const& DataDirectory() const noexcept { return dataDirectory_; }
        bool IsServiceHostMode() const noexcept { return serviceHostMode_; }
        bool IsInteractiveUserSession() const noexcept;
        std::filesystem::path IdentityFilePath() const;
        void StageServiceIdentityForElevation() const;
        OsmiumSettings ReadSettings() const;
        void SaveSettings(OsmiumSettings const& settings) const;
        void SaveNetworkOsd(bool enabled, NetworkOsdSize size) const;
        void SaveOsdDetailLevel(OsdDetailLevel level) const;
        void SaveOsdPositionLocked(bool locked) const;
        void SaveSessionOsdLayout(std::wstring_view deviceId, RemoteOsdLayout const& layout) const;
        void SavePerformanceOverlay(bool enabled) const;
        void SaveDismissedAnnouncements(std::span<const std::wstring> ids) const;
        void SaveLastAnnouncedUpdateVersion(std::wstring_view version) const;
        LocalProfile ReadLocalProfile() const;
        std::optional<OsmiumVirtualDisplayPlacement> GetExtendedDisplayPlacement(std::wstring_view deviceId) const;
        void SaveExtendedDisplayPlacement(std::wstring_view deviceId, OsmiumVirtualDisplayPlacement const& placement) const;
        void SaveDeviceName(winrt::hstring const& deviceName) const;
        bool AdoptAssignedDeviceId(std::wstring_view deviceId, std::wstring_view deviceSecret) const;
        void SaveLanguagePreference(winrt::hstring const& language) const;
        void SaveThemePreference(winrt::hstring const& theme) const;
        void SaveAccessCodeSettings(winrt::hstring const& fixedCode, bool useFixedCode,
            winrt::hstring const& refreshPolicy) const;
        std::wstring RegenerateTemporaryAccessCode() const;

    private:
        void SaveStringPreference(wchar_t const* key, winrt::hstring const& value) const;
        std::filesystem::path dataDirectory_;
        bool serviceHostMode_{};
    };
}
