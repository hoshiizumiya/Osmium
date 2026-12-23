export module Osmium.Core.SignalingClient;

import std;
import winrt.Windows.Data.Json;
import Osmium.Core.LoggingService;
import Osmium.Core.SettingsService;
import Osmium.Core.AccountModels;

export namespace Osmium::Core
{
    struct RelayNodeInfo final { std::wstring Label, Location, Isp, Address; };
    struct RelayFallbackRoute final
    {
        std::wstring RouteId, SessionId, Channel{L"video"}, RelayToken, RelayPath{L"/relay"};
        std::wstring AudioRelayToken, AudioRelayPath{L"/relay-audio"}, FromDeviceId;
        std::optional<RelayNodeInfo> Node;
        int InitialBitrateKbps{};
        bool Unavailable{}, Replacement{}, Queued{};
        int QueuePosition{}, QueueTotal{};
    };

    struct ExtendedDisplaySpec final
    {
        int Width{1920}, Height{1080}, RefreshRate{60};
        int PhysicalWidthMm{}, PhysicalHeightMm{};
        std::wstring InviteId;
    };

    struct ExtendedDisplayInviteReply final
    {
        std::wstring InviteId, TargetDeviceId, TargetDeviceName;
        bool Accepted{};
        std::wstring Code, Reason;
        std::optional<ExtendedDisplaySpec> DisplaySpec;
    };

    std::optional<ExtendedDisplaySpec> ParseExtendedDisplaySpec(
        winrt::Windows::Data::Json::JsonObject const& root, std::wstring_view property);

    class SignalingClient final
    {
    public:
        using MessageHandler = std::function<void(winrt::Windows::Data::Json::JsonObject const&)>;
        using RelayFallbackHandler = std::function<void(RelayFallbackRoute const&)>;
        explicit SignalingClient(LoggingService& logging);
        ~SignalingClient();
        SignalingClient(SignalingClient const&) = delete;
        SignalingClient& operator=(SignalingClient const&) = delete;

        void Start(SettingsService const& settings, std::wstring_view ltoken);
        void Stop();
        void RequestReconnect() noexcept;
        void UpdateAuthToken(std::wstring_view ltoken);
        void UpdateDeviceIdentity(std::wstring_view deviceId, std::wstring_view deviceSecret);
        void UpdateStatus(bool allowRemote, bool allowInput, bool allowStandaloneFiles,
            bool allowRemotePower, bool allowQuickLaunch,
            std::wstring_view deviceName, std::vector<std::wstring> wolMacs = {},
            std::vector<std::wstring> wolBroadcasts = {}, bool wolReady = false);
        static constexpr std::wstring_view FileWorkspacePurpose = L"file-workspace-v1";
        static constexpr std::wstring_view FileWorkspaceChallengePrefix = L"file-workspace-v1:";
        bool IsConnected() const noexcept;
        bool GuestControllerEnabled() const noexcept;
        bool IsAccountAuthenticated() const noexcept;
        bool WaitForAccountAuth(std::chrono::milliseconds timeout);
        bool IsAccountAuthUpdatePending() const;
        bool IsAccountDeviceIdentityRejected() const;
        std::pair<std::wstring, std::wstring> DeviceIdentitySnapshot() const;
        ExtendedDisplayInviteReply InviteExtendedDisplay(std::wstring_view inviteId, std::wstring_view targetDeviceId,
            std::wstring_view hostDeviceName, std::stop_token cancellation = {});
        std::pair<std::wstring, std::uint16_t> StunEndpoint() const;
        std::wstring ServerUrl() const;
        void SetMessageHandler(MessageHandler handler);
        void AddMessageHandler(MessageHandler handler);
        void SetRelayFallbackHandler(RelayFallbackHandler handler);
        void AddRelayFallbackHandler(RelayFallbackHandler handler);
        void SendRelayFallback(std::wstring_view sessionId, std::wstring_view channel = L"video");
        void SendRelayRouteStatus(RelayFallbackRoute const& route, std::wstring_view status);
        bool VerifyRelayProof(RelayFallbackRoute const& route, std::wstring_view proof,
            std::stop_token cancellation = {}, std::chrono::milliseconds timeout = std::chrono::seconds(15));
        bool SendConnectRequest(std::wstring_view sessionId, std::wstring_view targetDeviceId,
            std::wstring_view clientPublicKey, winrt::Windows::Data::Json::JsonArray const& candidates,
            bool enableEncryption, bool sameAccountConnect, bool viewOnly, bool relayOnly, bool fileTransferOnly = false);
        bool SendConnectAuth(std::wstring_view sessionId, std::wstring_view targetDeviceId,
            std::wstring_view authTagBase64, winrt::Windows::Data::Json::JsonArray const& candidates,
            winrt::Windows::Data::Json::JsonArray const& audioCandidates, bool fileWorkspace = false);
        void SendConnectRejected(std::wstring_view sessionId, std::wstring_view targetDeviceId,
            std::wstring_view code, std::wstring_view message);
        void SendConnectChallenge(std::wstring_view sessionId, std::wstring_view targetClientDeviceId,
            std::wstring_view hostPublicKey, std::wstring_view nonce, bool enableEncryption = true,
            bool relayOnly = false, bool viewOnly = false);
        void SendConnectAuthVerified(std::wstring_view sessionId, std::wstring_view targetClientDeviceId,
            std::wstring_view hostVersion, winrt::Windows::Data::Json::JsonArray const& candidates, bool fileWorkspace = false);
        bool SendAccountForceDisconnect(std::wstring_view targetHostDeviceId);
        bool SendAccountBlacklistUser(std::wstring_view targetHostDeviceId);
        void SendSessionConfirm(std::wstring_view sessionId);
        void SendSessionEnd(std::wstring_view sessionId, std::wstring_view targetDeviceId,
            std::wstring_view reason, std::optional<std::wstring_view> role = std::nullopt, bool failed = false);
        void SendQuickLaunchBrowseRequest(std::wstring_view requestId, std::wstring_view targetDeviceId, std::wstring_view path);
        void SendQuickLaunchValidateRequest(std::wstring_view requestId, std::wstring_view targetDeviceId, std::wstring_view path);
        void SendQuickLaunchBrowseResponse(std::wstring_view requesterDeviceId, QuickLaunchBrowseResult const& result);
        void SendQuickLaunchValidateResponse(std::wstring_view requesterDeviceId, QuickLaunchValidateResult const& result);
        void SendQuickLaunchStartRequest(std::wstring_view requestId, std::wstring_view targetDeviceId,
            std::wstring_view appId, std::wstring_view exePath, std::wstring_view appName);
        void SendQuickLaunchStartResponse(std::wstring_view requesterDeviceId, QuickLaunchStartResponse const& result);
        void SendQuickLaunchCancel(std::wstring_view requestId, std::wstring_view targetDeviceId);

    private:
        void Run(std::stop_token stopToken);
        bool SendJson(std::wstring const& message);
        bool SendAccountDeviceAction(std::wstring_view type, std::wstring_view targetHostDeviceId);
        void RestoreSessionState();
        void FlushSessionEnds();
        void SendSessionEndNotice(std::wstring const& sessionId);
        std::vector<std::wstring> GetLiveSessionIds();
        std::wstring RegistrationMessage();
        void SendStatusIfNeeded();
        void Log(std::string const& message);

        struct SessionEndNotice final
        {
            std::wstring SessionId, TargetDeviceId, Reason, Role, Server, Device;
            std::uint64_t Deadline{};
            bool HasRole{}, Failed{};
        };

        LoggingService& logging_;
        std::jthread worker_;
        mutable std::mutex mutex_;
        std::condition_variable authChanged_;
        std::wstring serverUrl_;
        std::wstring deviceId_;
        std::wstring deviceSecret_;
        std::wstring fallbackDeviceSecret_;
        std::wstring deviceName_;
        std::wstring ltoken_;
        std::wstring lastRegisterDeviceId_, previousRegisterDeviceId_, lastRegisterLtoken_, rejectedAuthDeviceId_;
        std::wstring stunHost_;
        std::uint16_t stunPort_{3478};
        bool allowRemote_{true};
        bool allowInput_{};
        bool interactiveUser_{};
        bool allowStandaloneFiles_{};
        bool advertisedStandaloneFiles_{};
        bool statusPending_{};
        std::mutex statusSendMutex_;
        bool allowRemotePower_{};
        bool allowQuickLaunch_{};
        bool wolReady_{};
        bool registerInFlight_{};
        bool authUpdatePending_{};
        bool m_bypassProxy{true};
        std::vector<std::wstring> wolMacs_;
        std::vector<std::wstring> wolBroadcasts_;
        std::mutex socketMutex_;
        void* socket_{};
        void* m_onlineMarker{};
        std::atomic_bool connected_{};
        std::atomic_bool m_guestControllerPolicy{};
        std::atomic_bool m_accountAuthenticated{};
        std::atomic_uint64_t m_reconnectGeneration{};
        std::uint64_t instanceId_{};
        std::vector<MessageHandler> messageHandlers_;
        std::vector<RelayFallbackHandler> relayFallbackHandlers_;
        std::unordered_map<std::wstring, std::shared_ptr<std::promise<bool>>> relayProofChecks_;
        struct PendingDisplayInvite final
        {
            std::wstring TargetDeviceId;
            std::promise<ExtendedDisplayInviteReply> Completion;
        };
        std::unordered_map<std::wstring, std::shared_ptr<PendingDisplayInvite>> m_displayInvites;
        std::unordered_map<std::wstring, SessionEndNotice> pendingSessionEnds_;
        std::unordered_map<std::wstring, std::pair<std::wstring, std::wstring>> liveSessions_;
        std::unordered_set<std::wstring> remotelyEndedSessions_;
        std::atomic_bool supportsSessionEndAck_{};
    };
}
