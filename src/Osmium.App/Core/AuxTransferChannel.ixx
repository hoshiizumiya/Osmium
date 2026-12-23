export module Osmium.Core.AuxTransferChannel;

import std;
import Osmium.Core.AuxTransferTypes;
import Osmium.Core.AuxTransferProtocol;

export namespace Osmium::Core
{
    class AuxTransferChannel final
    {
    public:
        using SendRaw = std::function<bool(std::span<std::byte const>)>;
        using Received = std::function<bool(AuxTransferType, std::filesystem::path const&,
                                            std::wstring_view, std::int32_t, std::uint32_t, std::uint32_t, bool, std::optional<std::uint32_t>)>;
        using SmallPacketReceived = std::function<bool(AuxTransferType, std::vector<std::byte>, std::optional<std::uint32_t>)>;
        using RawClipboardReceived = std::function<AuxTransferState(std::span<std::byte const>, std::uint32_t)>;
        using IncomingFileStarted = std::function<bool(std::uint32_t, std::int64_t)>;
        using IncomingClipboardSequence = std::function<std::optional<std::uint32_t>()>;
        using ProgressChanged = std::function<void(AuxTransferProgress const&)>;

        enum class Mode { RemoteSession, StandaloneWorkspace };

        explicit AuxTransferChannel(bool isController, SendRaw sendRaw, Mode mode = Mode::RemoteSession);
        ~AuxTransferChannel();
        AuxTransferChannel(AuxTransferChannel const&) = delete;
        AuxTransferChannel& operator=(AuxTransferChannel const&) = delete;

        void SetReceivedHandler(Received handler);
        void SetSmallPacketReceivedHandler(SmallPacketReceived handler);
        void SetRawClipboardReceivedHandler(RawClipboardReceived handler);
        void EnableVirtualClipboardFiles(std::function<void()> policyChanged);
        void ReportClipboardProgress(AuxTransferProgress progress);
        void SetIncomingFileStartedHandler(IncomingFileStarted handler);
        void SetIncomingClipboardSequenceHandler(IncomingClipboardSequence handler);
        void SetProgressHandler(ProgressChanged handler);
        void SetHostFileTransferPolicy(bool allowed);
        void SendFeatureConfig(AuxFeatureConfig config);
        AuxFeatureState ReadFeatures() const;
        bool IsStandaloneWorkspace() const noexcept { return workspaceOnly_; }
        std::uint32_t SendStream(AuxTransferType type, std::filesystem::path source,
                                 std::int64_t totalBytes, std::int32_t itemCount, std::wstring summaryName, std::uint32_t workspaceGrant = 0,
                                 std::function<void(std::int64_t)> progress = {});
        std::uint32_t SendMemory(AuxTransferType type, std::span<std::byte const> bytes,
                                 std::int32_t itemCount, std::wstring summaryName);
        std::uint32_t SendFileBatch(std::span<std::filesystem::path const> sources, std::int64_t maxTotalBytes);
        std::uint32_t SendFileBatch(std::span<std::filesystem::path const> sources, std::int64_t maxTotalBytes,
                                    std::uint32_t clipboardRequestId, bool directUpload);
        bool SendDesktopWallpaper(std::span<std::uint8_t const> imageBytes);
        std::uint32_t SendPortPacket(std::span<std::byte const> packet);
        std::uint32_t SendWorkspaceControl(std::span<std::byte const> packet);
        std::uint32_t SendFileClipboard(std::span<std::byte const> message);
        void HandleIncomingPacket(std::span<std::byte const> bytes);
        std::optional<AuxTransferState> TakeTransferResult(std::uint32_t transferId);
        bool WaitForTransfer(std::uint32_t transferId, std::stop_token cancellation = {},
                             std::chrono::milliseconds timeout = std::chrono::minutes(2));
        bool HasActiveOutgoingFileTransfer() const;
        bool HasIncomingFileRequest(std::uint32_t requestId) const;
        void Cancel(std::uint32_t transferId, AuxTransferRejectReason reason = AuxTransferRejectReason::Cancelled);
        void Stop() noexcept;

    private:
        struct OutgoingTransfer;
        struct IncomingTransfer;
        struct IncomingReceipt
        {
            std::uint64_t Chunks{};
            std::chrono::steady_clock::time_point Time;
            bool Superseded{};
            bool Failed{};
        };
        void RefreshClipboardFilePolicy(bool updateAck = false);
        void Pump(std::stop_token stopToken);
        AuxFeatureState ReadFeaturesLocked() const;
        bool CanSendPayloadLocked(AuxTransferType type) const;
        std::optional<AuxClipboardPeer> LocalClipboardLocked() const;
        void ApplyClipboardPeerLocked(std::optional<AuxClipboardPeer> const& peer);
        void Receive(AuxTransferMessage const& message);
        void ReceiveStart(AuxTransferStartPacket const& packet);
        void ReceiveChunk(AuxTransferChunkPacket const& packet);
        void RaiseProgress(AuxTransferProgress progress);
        bool SendPacket(std::vector<std::byte> const& packet) noexcept;

        const bool isController_;
        const bool workspaceOnly_;
        SendRaw sendRaw_;
        mutable std::mutex mutex_;
        std::condition_variable_any changed_;
        std::unordered_map<std::uint32_t, std::unique_ptr<OutgoingTransfer>> outgoing_;
        std::unordered_map<std::uint32_t, std::pair<AuxTransferState, std::chrono::steady_clock::time_point>> completedOutgoing_;
        std::unordered_map<std::uint32_t, std::unique_ptr<IncomingTransfer>> incoming_;
        std::unordered_map<std::uint32_t, IncomingReceipt> completedIncoming_;
        AuxFeatureConfig localConfig_;
        bool hostAllowsFileTransfer_{ true };
        std::optional<AuxFeatureConfig> remoteConfig_;
        std::uint32_t nextTransferId_{};
        std::uint32_t nextConfigSequence_{};
        std::uint32_t pendingConfigSequence_{};
        std::uint32_t ackedConfigSequence_{};
        std::uint32_t lastRemoteConfigSequence_{};
        std::chrono::steady_clock::time_point configLastSent_{};
        bool remoteHostFileTransferAllowed_{ true };
        std::optional<AuxClipboardPeer> clipboardPeer_;
        std::uint32_t latestIncomingClipboard_{};
        bool nativeClipboardFiles_{};
        std::function<void()> clipboardPolicyChanged_;
        RawClipboardReceived rawClipboardReceived_;
        Received received_;
        SmallPacketReceived smallPacketReceived_;
        IncomingFileStarted incomingFileStarted_;
        IncomingClipboardSequence incomingClipboardSequence_;
        ProgressChanged progressChanged_;
        std::jthread pump_;
        bool stopped_{};
    };
}
