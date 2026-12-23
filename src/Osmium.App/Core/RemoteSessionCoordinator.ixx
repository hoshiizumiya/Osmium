export module Osmium.Core.RemoteSessionCoordinator;

import std;
import winrt.Windows.Data.Json;
import Osmium.Core.AccountService;
import Osmium.Core.AccountModels;
import Osmium.Core.Engine;
import Osmium.Core.EmbeddedClientSession;
import Osmium.Core.LoggingService;
import Osmium.Core.SessionCrypto;
import Osmium.Core.SignalingClient;
import Osmium.Core.SettingsService;
import Osmium.Core.OsmiumSettings;
import Osmium.Core.AuxTransferChannel;
import Osmium.Core.WindowsFileClipboardService;
import Osmium.Core.AuxTransferDelivery;
import Osmium.Core.AuxTransferTypes;
import Osmium.Core.PortMappingBridge;
import Osmium.Core.PortMappingTypes;
import Osmium.Core.FileWorkspaceClient;
import Osmium.Core.FileWorkspaceStorage;
import Osmium.Core.CloudRelayTransport;
import Osmium.Core.DeviceWallpaperStore;
export import Osmium.Core.LanProtocol;

export namespace Osmium::Core
{
    struct RemoteConnectResult
    {
        bool accepted{};
        std::wstring sessionId;
        std::wstring message;
    };

    struct ActiveHostSession final
    {
        std::wstring Id;
        std::wstring ClientDeviceId;
        std::wstring ClientName;
        std::chrono::steady_clock::time_point StartedAt;
        bool SameAccount{};
        bool ViewOnly{};
    };

    struct ActiveExtendedDisplay final
    {
        std::wstring SessionId, DeviceId, DeviceName, OutputName;
        int DisplayIndex{}, Width{}, Height{}, RefreshRate{}, TransportRoute{};
        std::chrono::steady_clock::time_point StartedAt;
    };

    class RemoteSessionCoordinator final
    {
    public:
        using ApprovalHandler = std::function<bool(std::wstring const& deviceName, std::wstring const& deviceId)>;
        using PortMappingApprovalHandler = std::function<bool(std::wstring_view address, int port, std::stop_token cancellation)>;
        using ShellApprovalHandler = std::function<bool(std::wstring const& deviceName, bool direct, std::stop_token cancellation)>;
        using DriverApprovalHandler = std::function<bool(std::wstring const& deviceName, bool install, std::stop_token cancellation)>;
        using TemporaryAccessCodeChangedHandler = std::function<void(LocalProfile)>;
        using LanAccessApprovalHandler = std::function<bool(std::wstring const& peerName,
                                                            std::wstring const& peerAddress, LanDeadline deadline, std::stop_token cancellation)>;
        RemoteSessionCoordinator(Engine& engine, SignalingClient& signaling,
                                 AccountService& account, SettingsService const& settings, LoggingService& logging, DeviceWallpaperStore& wallpapers);
        ~RemoteSessionCoordinator();
        RemoteSessionCoordinator(RemoteSessionCoordinator const&) = delete;
        RemoteSessionCoordinator& operator=(RemoteSessionCoordinator const&) = delete;

        RemoteConnectResult Connect(std::wstring_view targetDeviceId, std::wstring_view accessCode,
                                    bool viewOnly = false, bool relayOnly = false, bool sameAccountConnect = false,
                                    bool fileTransferOnly = false);
        void Cancel(std::wstring_view sessionId, std::wstring const& error = {});
        void ExpireWorkspaceHandshake(std::wstring_view sessionId);
        void UpdateProfile(LocalProfile profile);
        void UpdateSessionVirtualDisplayAccount(std::wstring_view userId);
        void UpdateSettings(OsmiumSettings settings);
        void UpdateAdvancedSettings(OsmiumSettings settings);
        void SetApprovalHandler(ApprovalHandler handler);
        void SetPortMappingApprovalHandler(PortMappingApprovalHandler handler);
        void SetShellApprovalHandler(ShellApprovalHandler handler);
        void SetDriverApprovalHandler(DriverApprovalHandler handler);
        void SetTemporaryAccessCodeChangedHandler(TemporaryAccessCodeChangedHandler handler);
        void SetLanAccessApprovalHandler(LanAccessApprovalHandler handler);
        bool EffectiveAllowRemoteControl() const;
        bool HasActiveHostPipeline() const;
        void RunLanController(LanChannel channel, LanIdentityStore& identities, std::wstring hostName,
                              std::stop_token cancellation);
        void RunLanHost(LanChannel channel, std::vector<std::byte> request, LanIdentityStore& identities,
                        std::wstring controllerName, std::stop_token cancellation);
        void DisconnectLanController(std::wstring_view fingerprint);
        void DisconnectLanTarget(std::wstring_view fingerprint);
        bool IsHostStreaming() const noexcept;
        std::optional<ActiveHostSession> ReadActiveHostSession() const;
        bool HasActiveSessions() const;
        std::optional<std::wstring> HostSessionIdForDevice(std::wstring_view deviceId) const;
        bool IsControlledByDevice(std::wstring_view deviceId) const;
        bool IsControllingDevice(std::wstring_view deviceId) const;
        bool ForceDisconnectAccountDevice(std::wstring_view deviceId);
        bool BlacklistControllerOnDevice(std::wstring_view deviceId);
        int RemainingConnectCooldownMs() const noexcept;
        void StopHostSessionById(std::wstring_view sessionId);
        void StopHostSessions();
        static bool SupportsExtendedDisplayTarget(AccountDevice const& device);
        std::vector<AccountDevice> ExtendedDisplayTargets() const;
        ExtendedDisplayInviteReply InviteExtendedDisplay(std::wstring_view deviceId, std::stop_token cancellation);
        std::vector<ActiveExtendedDisplay> ActiveExtendedDisplays() const;
        std::wstring LastExtendedDisplayError() const;
        void DisconnectExtendedDisplay(std::wstring_view sessionId, bool notifyPeer = true);
        std::optional<AuxFeatureState> ReadAuxFeatures(std::wstring_view sessionId) const;
        bool SendClipboardText(std::wstring_view sessionId, std::wstring_view text);
        bool SendClipboardImage(std::wstring_view sessionId, std::span<std::uint8_t const> dib);
        bool SendFiles(std::wstring_view sessionId, std::span<std::filesystem::path const> files);
        void PublishFileClipboardOffers();
        void SetClientSessionWindowHandle(std::wstring_view sessionId, std::uintptr_t handle);
        void RememberClientClipboardDeactivation(std::wstring_view sessionId);
        std::uint32_t LastRemoteClipboardSequence(std::wstring_view sessionId) const;
        std::wstring WorkspaceSessionId(std::wstring_view targetDeviceId = {}) const;
        WorkspaceFolderPage ListWorkspace(std::wstring_view sessionId, std::wstring_view path, int offset = 0, std::stop_token cancellation = {});
        void CreateWorkspaceFolderRemote(std::wstring_view sessionId, std::wstring_view path, std::stop_token cancellation = {});
        std::wstring UploadWorkspaceFile(std::wstring_view sessionId, std::filesystem::path const& source, std::wstring_view target,
                                         std::int64_t size, std::function<void(std::int64_t)> progress = {}, std::stop_token cancellation = {});
        std::filesystem::path DownloadWorkspaceFile(std::wstring_view sessionId, std::wstring_view source,
                                                    std::filesystem::path const& destinationFolder, std::int64_t size,
                                                    std::function<void(std::int64_t)> progress = {}, std::stop_token cancellation = {},
                                                    std::optional<std::wstring_view> destinationName = std::nullopt);
        PortMappingError StartPortMapping(PortMappingRule rule, std::uint16_t* boundPort = nullptr,
                                          std::stop_token cancellation = {});
        void StopPortMapping(winrt::guid const& ruleId, std::wstring_view deviceId);
        std::wstring PortMappingDeviceId(std::wstring_view deviceId) const;
        int PortMappingRoute(std::wstring_view deviceId) const;
        bool IsPortMappingActive(PortMappingRule const& rule) const;
        bool IsPortMappingPending(PortMappingRule const& rule) const;
        std::shared_ptr<PortMappingBridge> ClientPortMappingBridge(std::wstring_view deviceId) const;
        std::wstring LastState() const;
        void SetStateHandler(std::function<void(std::wstring const&)> handler);
        void SetClientWindowHandler(std::function<bool(std::wstring const&)> handler);
        void StopClientSessions();
        bool HasClientSession(std::wstring_view id) const;
        void SetClientFinishedHandler(std::function<void(std::wstring const&, std::wstring const&)> handler);

    private:
        void CancelClient(std::wstring_view sessionId, std::wstring const& error, bool expiredWorkspaceOnly);
        struct PendingSession;
        struct PendingHostSession;
        struct ExtendedDisplaySession;
        struct PendingExtendedDisplayInvite
        {
            std::wstring Id;
            std::chrono::steady_clock::time_point Expires;
        };
        void StartExtendedDisplay(winrt::Windows::Data::Json::JsonObject const& message);
        bool HandleExtendedDisplayMessage(std::wstring_view type, winrt::Windows::Data::Json::JsonObject const& message);
        void RunExtendedDisplay(ExtendedDisplaySession& session, std::stop_token stop);
        void OnMessage(winrt::Windows::Data::Json::JsonObject const& message);
        void RunStandaloneFileClient(std::shared_ptr<PendingSession> const& session);
        void RunStandaloneFileHost(std::shared_ptr<PendingHostSession> const& session);
        bool CanHostStandaloneFiles(std::wstring_view controllerUserId) const;
        void HandleChallenge(winrt::Windows::Data::Json::JsonObject const& message);
        void HandleBridgeReady(winrt::Windows::Data::Json::JsonObject const& message);
        void CompleteBridge(std::shared_ptr<PendingSession> session, std::wstring candidates, std::stop_token stop);
        void FinishLanClientSession(std::shared_ptr<PendingSession> const& session) noexcept;
        void HandleIncomingConnect(winrt::Windows::Data::Json::JsonObject const& message);
        void HandleHostSessionConfirmed(std::wstring_view sessionId);
        void HandleHostAuth(winrt::Windows::Data::Json::JsonObject const& message);
        void CompleteHostSession(std::shared_ptr<PendingHostSession> session,
                                 winrt::Windows::Data::Json::JsonObject const& authMessage);
        void CloseHostSession(std::wstring_view sessionId);
        void FinishHostSession(std::shared_ptr<PendingHostSession> const& session);
        void BeginHostEnergySaver(std::shared_ptr<PendingHostSession> const& session);
        static std::int32_t ConfirmDriverAction(void* context, std::int32_t actionType) noexcept;
        void HandleAuxData(std::span<std::uint8_t const> data) noexcept;
        void HandleRelayFallback(RelayFallbackRoute const& route);
        std::shared_ptr<AuxTransferChannel> ClientAuxForSession(std::wstring_view sessionId) const;
        bool HandleReceivedAux(AuxTransferType type, std::filesystem::path const& payload,
                               std::wstring_view summary, std::int32_t itemCount, std::uint32_t workspaceGrant,
                               std::uint32_t clipboardRequestId, bool directUpload,
                               std::optional<std::uint32_t> expectedClipboardSequence,
                               std::filesystem::path const& receivedRoot,
                               std::shared_ptr<WindowsFileClipboardService> const& fileClipboard,
                               std::uint32_t* clipboardSequence = nullptr);
        std::shared_ptr<FileWorkspaceClient> WorkspaceClientForSession(std::wstring_view sessionId) const;
        void SetState(std::wstring state);
        void NotifyClientFinished(std::wstring const& id, std::wstring const& error = {});

        Engine& engine_;
        SignalingClient& signaling_;
        AccountService& account_;
        LocalProfile profile_;
        OsmiumSettings appSettings_;
        mutable std::mutex profileMutex_;
        SettingsService settingsService_;
        std::filesystem::path dataDirectory_;
        LoggingService& logging_;
        DeviceWallpaperStore& wallpapers_;
        mutable std::mutex mutex_;
        std::map<std::wstring, std::shared_ptr<PendingSession>, std::less<>> sessions_;
        std::map<std::wstring, std::shared_ptr<PendingHostSession>, std::less<>> hostSessions_;
        std::map<std::wstring, std::wstring, std::less<>> pendingIncomingHosts_;
        std::set<std::wstring, std::less<>> pendingFileHosts_;
        std::vector<std::jthread> workers_;
        static constexpr std::size_t MaxLanClientSessions = 4;
        static constexpr std::size_t MaxExtendedDisplays = 8;
        std::map<std::wstring, std::unique_ptr<ExtendedDisplaySession>, std::less<>> m_extendedDisplays;
        std::map<std::wstring, PendingExtendedDisplayInvite, std::less<>> m_extendedDisplayInvites;
        std::map<std::wstring, std::wstring, std::less<>> m_startingExtendedDisplayClients;
        std::wstring lastState_;
        std::wstring m_lastExtendedDisplayError;
        std::function<void(std::wstring const&)> stateHandler_;
        std::function<bool(std::wstring const&)> clientWindowHandler_;
        std::function<void(std::wstring const&, std::wstring const&)> clientFinishedHandler_;
        ApprovalHandler approvalHandler_;
        PortMappingApprovalHandler portMappingApprovalHandler_;
        ShellApprovalHandler shellApprovalHandler_;
        DriverApprovalHandler driverApprovalHandler_;
        TemporaryAccessCodeChangedHandler temporaryAccessCodeChangedHandler_;
        LanAccessApprovalHandler lanAccessApprovalHandler_;
        std::weak_ptr<AuxTransferChannel> activeHostAux_;
        std::wstring m_virtualDisplayAccountId; // protected by mutex_
        std::atomic<std::uint64_t> connectCooldownUntil_{};
        bool stopping_{};
    };
}
