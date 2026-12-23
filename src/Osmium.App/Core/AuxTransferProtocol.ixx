export module Osmium.Core.AuxTransferProtocol;

import std;
import Osmium.Core.AuxTransferTypes;

export namespace Osmium::Core
{
    enum class AuxTransferPacketKind : std::uint8_t
    {
        FeatureConfig = 1, FeatureConfigAck = 2, TransferStart = 10, TransferStartAck = 11,
        TransferChunk = 12, TransferAck = 13, TransferCancel = 14
    };

    struct AuxFeatureConfigPacket final { std::uint32_t Sequence{}; AuxFeatureConfig Config; std::optional<AuxClipboardPeer> Clipboard; };
    struct AuxFeatureConfigAckPacket final { std::uint32_t Sequence{}; bool HostAllowsFileTransfer{}; std::optional<AuxClipboardPeer> Clipboard; };
    struct AuxTransferStartPacket final
    {
        std::uint32_t TransferId{};
        AuxTransferType Type{};
        std::int64_t TotalBytes{};
        std::uint32_t TotalChunks{};
        std::int32_t ItemCount{};
        std::vector<std::byte> SummaryUtf8;
        std::uint32_t ClipboardRequestId{};
        std::uint32_t WorkspaceGrant{};
        bool DirectUpload{};
    };
    struct AuxTransferStartAckPacket final
    {
        std::uint32_t TransferId{};
        bool Accepted{};
        AuxTransferRejectReason Reason{};
    };
    struct AuxTransferChunkPacket final
    {
        std::uint32_t TransferId{}, Sequence{}, Crc32{};
        std::vector<std::byte> Payload;
    };
    struct AuxTransferAckPacket final
    {
        std::uint32_t TransferId{}, BaseSequence{};
        std::uint64_t SackMask{};
        bool Complete{};
        bool Superseded{};
    };
    struct AuxTransferCancelPacket final { std::uint32_t TransferId{}; AuxTransferRejectReason Reason{}; };

    using AuxTransferMessage = std::variant<AuxFeatureConfigPacket, AuxFeatureConfigAckPacket,
        AuxTransferStartPacket, AuxTransferStartAckPacket, AuxTransferChunkPacket,
        AuxTransferAckPacket, AuxTransferCancelPacket>;

    inline constexpr std::size_t AuxTransferChunkPayloadSize = 1160;
    std::uint32_t AuxTransferCrc32(std::span<std::byte const> bytes) noexcept;
    std::uint64_t AuxTransferChunkCount(std::uint64_t totalBytes) noexcept;
    std::int64_t ExpandAuxTransferChunkIndex(std::uint32_t wireSequence, std::int64_t windowBase) noexcept;
    std::optional<AuxTransferMessage> DecodeAuxTransferPacket(std::span<std::byte const> bytes);
    std::vector<std::byte> EncodeAuxFeatureConfigPacket(std::uint32_t sequence, AuxFeatureConfig const& config,
        std::optional<AuxClipboardPeer> const& clipboard = {});
    std::vector<std::byte> EncodeAuxFeatureConfigAckPacket(std::uint32_t sequence, bool hostAllowsFileTransfer,
        std::optional<AuxClipboardPeer> const& clipboard = {});
    std::vector<std::byte> EncodeAuxTransferStartPacket(AuxTransferStartPacket const& packet);
    std::vector<std::byte> EncodeAuxTransferStartAckPacket(std::uint32_t id, bool accepted, AuxTransferRejectReason reason);
    std::vector<std::byte> EncodeAuxTransferChunkPacket(std::uint32_t id, std::uint32_t sequence,
        std::span<std::byte const> payload);
    std::vector<std::byte> EncodeAuxTransferAckPacket(std::uint32_t id, std::uint32_t baseSequence,
        std::uint64_t sackMask, bool complete, bool superseded = false);
    std::vector<std::byte> EncodeAuxTransferCancelPacket(std::uint32_t id, AuxTransferRejectReason reason);
}
