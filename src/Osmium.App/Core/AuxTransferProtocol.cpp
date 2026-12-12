module Osmium.Core.AuxTransferProtocol;

import std;

namespace Osmium::Core
{
    namespace
    {
        template<typename T>
        T ReadLittleEndian(std::span<std::byte const> bytes, std::size_t offset)
        {
            using U = std::make_unsigned_t<T>;
            U value{};
            for (std::size_t index = 0; index < sizeof(T); ++index)
                value |= static_cast<U>(std::to_integer<std::uint8_t>(bytes[offset + index])) << (index * 8);
            return static_cast<T>(value);
        }

        template<typename T>
        void WriteLittleEndian(std::span<std::byte> bytes, std::size_t offset, T input)
        {
            using U = std::make_unsigned_t<T>;
            const auto value = static_cast<U>(input);
            for (std::size_t index = 0; index < sizeof(T); ++index)
                bytes[offset + index] = static_cast<std::byte>((value >> (index * 8)) & 0xff);
        }

        bool IsTransferType(std::uint8_t value) noexcept
        {
            return (value >= static_cast<std::uint8_t>(AuxTransferType::ClipboardText) &&
                value <= static_cast<std::uint8_t>(AuxTransferType::FileWorkspaceData)) ||
                value == static_cast<std::uint8_t>(AuxTransferType::ClipboardRaw);
        }

        std::optional<AuxClipboardPeer> ReadClipboardPeer(std::span<std::byte const> bytes, std::size_t offset)
        {
            if (bytes.size() < offset + 19) return {};
            AuxClipboardPeer peer{};
            peer.Capabilities = std::to_integer<std::uint8_t>(bytes[offset]);
            peer.LimitMiB = std::to_integer<std::uint8_t>(bytes[offset + 1]);
            if (peer.LimitMiB < 1 || peer.LimitMiB > 64) peer.LimitMiB = 5;
            peer.Features = std::to_integer<std::uint8_t>(bytes[offset + 2]);
            for (std::size_t index = 0; index < peer.Source.size(); ++index)
                peer.Source[index] = std::to_integer<std::uint8_t>(bytes[offset + 3 + index]);
            if (!(peer.Features & 8) || std::ranges::all_of(peer.Source, [](auto value) { return value == 0; })) return {};
            return peer;
        }

        void AppendClipboardPeer(std::vector<std::byte>& bytes, std::optional<AuxClipboardPeer> const& clipboard)
        {
            if (!clipboard) return;
            bytes.push_back(static_cast<std::byte>(clipboard->Capabilities));
            bytes.push_back(static_cast<std::byte>(clipboard->LimitMiB));
            bytes.push_back(static_cast<std::byte>(clipboard->Features));
            for (const auto value : clipboard->Source) bytes.push_back(static_cast<std::byte>(value));
        }

        bool IsRejectReason(std::uint8_t value) noexcept
        {
            return value <= static_cast<std::uint8_t>(AuxTransferRejectReason::Cancelled);
        }
    }

    std::uint32_t AuxTransferCrc32(std::span<std::byte const> bytes) noexcept
    {
        std::uint32_t crc = 0xffffffffu;
        for (auto byte : bytes)
        {
            crc ^= std::to_integer<std::uint8_t>(byte);
            for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
        return ~crc;
    }

    std::uint64_t AuxTransferChunkCount(std::uint64_t totalBytes) noexcept
    {
        return totalBytes == 0 ? 0 : (totalBytes - 1) / AuxTransferChunkPayloadSize + 1;
    }

    std::int64_t ExpandAuxTransferChunkIndex(std::uint32_t wireSequence, std::int64_t windowBase) noexcept
    {
        const auto base = static_cast<std::uint32_t>(windowBase);
        return windowBase + static_cast<std::int32_t>(wireSequence - base);
    }

    std::optional<AuxTransferMessage> DecodeAuxTransferPacket(std::span<std::byte const> bytes)
    {
        if (bytes.size() < 2) return std::nullopt;
        const auto kind = static_cast<AuxTransferPacketKind>(std::to_integer<std::uint8_t>(bytes[0]));
        switch (kind)
        {
        case AuxTransferPacketKind::FeatureConfig:
            if (bytes.size() < 12 || bytes.size() > 64) return std::nullopt;
            return AuxFeatureConfigPacket{ReadLittleEndian<std::uint32_t>(bytes, 1),
                {bytes[5] != std::byte{}, bytes[6] != std::byte{},
                    static_cast<FileTransferDirection>(std::to_integer<std::uint8_t>(bytes[7])),
                    ReadLittleEndian<std::uint16_t>(bytes, 8), ReadLittleEndian<std::uint16_t>(bytes, 10)}, ReadClipboardPeer(bytes, 12)};
        case AuxTransferPacketKind::FeatureConfigAck:
            if (bytes.size() < 6 || bytes.size() > 64) return std::nullopt;
            return AuxFeatureConfigAckPacket{ReadLittleEndian<std::uint32_t>(bytes, 1), bytes[5] != std::byte{}, ReadClipboardPeer(bytes, 6)};
        case AuxTransferPacketKind::TransferStart:
        {
            if (bytes.size() < 24) return std::nullopt;
            const auto type = std::to_integer<std::uint8_t>(bytes[5]);
            const auto length = ReadLittleEndian<std::uint16_t>(bytes, 22);
            const std::size_t payloadOffset = 24 + length;
            if (!IsTransferType(type) || payloadOffset > bytes.size()) return std::nullopt;
            AuxTransferStartPacket packet;
            packet.TransferId = ReadLittleEndian<std::uint32_t>(bytes, 1);
            packet.Type = static_cast<AuxTransferType>(type);
            packet.TotalBytes = ReadLittleEndian<std::int64_t>(bytes, 6);
            packet.TotalChunks = ReadLittleEndian<std::uint32_t>(bytes, 14);
            packet.ItemCount = ReadLittleEndian<std::int32_t>(bytes, 18);
            packet.SummaryUtf8.assign(bytes.begin() + 24, bytes.begin() + payloadOffset);
            if (packet.Type == AuxTransferType::FileBatch && bytes.size() >= payloadOffset + 4)
                packet.ClipboardRequestId = ReadLittleEndian<std::uint32_t>(bytes, payloadOffset);
            packet.DirectUpload = packet.Type == AuxTransferType::FileBatch && packet.ClipboardRequestId == 0 &&
                bytes.size() >= payloadOffset + 5 && (std::to_integer<std::uint8_t>(bytes[payloadOffset + 4]) & 1u) != 0;
            if (packet.Type == AuxTransferType::FileWorkspaceData && bytes.size() == payloadOffset + 4)
                packet.WorkspaceGrant = ReadLittleEndian<std::uint32_t>(bytes, payloadOffset);
            return packet;
        }
        case AuxTransferPacketKind::TransferStartAck:
            if (bytes.size() != 7 || !IsRejectReason(std::to_integer<std::uint8_t>(bytes[6]))) return std::nullopt;
            return AuxTransferStartAckPacket{ReadLittleEndian<std::uint32_t>(bytes, 1), bytes[5] != std::byte{},
                static_cast<AuxTransferRejectReason>(std::to_integer<std::uint8_t>(bytes[6]))};
        case AuxTransferPacketKind::TransferChunk:
        {
            if (bytes.size() <= 13 || bytes.size() > 13 + AuxTransferChunkPayloadSize) return std::nullopt;
            AuxTransferChunkPacket packet{ReadLittleEndian<std::uint32_t>(bytes, 1),
                ReadLittleEndian<std::uint32_t>(bytes, 5), ReadLittleEndian<std::uint32_t>(bytes, 9), {}};
            packet.Payload.assign(bytes.begin() + 13, bytes.end());
            return packet;
        }
        case AuxTransferPacketKind::TransferAck:
            if (bytes.size() != 18) return std::nullopt;
            return AuxTransferAckPacket{ReadLittleEndian<std::uint32_t>(bytes, 1),
                ReadLittleEndian<std::uint32_t>(bytes, 5), ReadLittleEndian<std::uint64_t>(bytes, 9), (bytes[17] & std::byte{1}) != std::byte{}, (bytes[17] & std::byte{2}) != std::byte{}};
        case AuxTransferPacketKind::TransferCancel:
            if (bytes.size() != 6 || !IsRejectReason(std::to_integer<std::uint8_t>(bytes[5]))) return std::nullopt;
            return AuxTransferCancelPacket{ReadLittleEndian<std::uint32_t>(bytes, 1),
                static_cast<AuxTransferRejectReason>(std::to_integer<std::uint8_t>(bytes[5]))};
        default:
            return std::nullopt;
        }
    }

    std::vector<std::byte> EncodeAuxFeatureConfigPacket(std::uint32_t sequence, AuxFeatureConfig const& config,
        std::optional<AuxClipboardPeer> const& clipboard)
    {
        std::vector<std::byte> bytes(12);
        bytes[0] = static_cast<std::byte>(AuxTransferPacketKind::FeatureConfig);
        WriteLittleEndian<std::uint32_t>(bytes, 1, sequence);
        bytes[5] = static_cast<std::byte>(config.SharedClipboardEnabled);
        bytes[6] = static_cast<std::byte>(config.FileTransferEnabled);
        bytes[7] = static_cast<std::byte>(config.Direction);
        WriteLittleEndian<std::uint16_t>(bytes, 8, static_cast<std::uint16_t>(std::clamp(config.MaxFileTransferMb, 1, 8192)));
        WriteLittleEndian<std::uint16_t>(bytes, 10, static_cast<std::uint16_t>(std::clamp(config.MaxClipboardMb, 1, 64)));
        AppendClipboardPeer(bytes, clipboard);
        return bytes;
    }

    std::vector<std::byte> EncodeAuxFeatureConfigAckPacket(std::uint32_t sequence, bool hostAllowsFileTransfer,
        std::optional<AuxClipboardPeer> const& clipboard)
    {
        std::vector<std::byte> bytes(6);
        bytes[0] = static_cast<std::byte>(AuxTransferPacketKind::FeatureConfigAck);
        WriteLittleEndian<std::uint32_t>(bytes, 1, sequence);
        bytes[5] = static_cast<std::byte>(hostAllowsFileTransfer);
        AppendClipboardPeer(bytes, clipboard);
        return bytes;
    }

    std::vector<std::byte> EncodeAuxTransferStartPacket(AuxTransferStartPacket const& packet)
    {
        if (packet.TransferId == 0 || packet.SummaryUtf8.size() > 200) throw std::invalid_argument("Invalid transfer start packet");
        const auto offset = 24 + packet.SummaryUtf8.size();
        const auto extra = packet.DirectUpload ? 5u : (packet.ClipboardRequestId || packet.WorkspaceGrant ? 4u : 0u);
        std::vector<std::byte> bytes(offset + extra);
        bytes[0] = static_cast<std::byte>(AuxTransferPacketKind::TransferStart);
        WriteLittleEndian<std::uint32_t>(bytes, 1, packet.TransferId);
        bytes[5] = static_cast<std::byte>(packet.Type);
        WriteLittleEndian<std::int64_t>(bytes, 6, packet.TotalBytes);
        WriteLittleEndian<std::uint32_t>(bytes, 14, packet.TotalChunks);
        WriteLittleEndian<std::int32_t>(bytes, 18, packet.ItemCount);
        WriteLittleEndian<std::uint16_t>(bytes, 22, static_cast<std::uint16_t>(packet.SummaryUtf8.size()));
        std::ranges::copy(packet.SummaryUtf8, bytes.begin() + 24);
        if (packet.ClipboardRequestId) WriteLittleEndian<std::uint32_t>(bytes, offset, packet.ClipboardRequestId);
        else if (packet.WorkspaceGrant) WriteLittleEndian<std::uint32_t>(bytes, offset, packet.WorkspaceGrant);
        if (packet.DirectUpload) bytes[offset + 4] = std::byte{1};
        return bytes;
    }

    std::vector<std::byte> EncodeAuxTransferStartAckPacket(std::uint32_t id, bool accepted, AuxTransferRejectReason reason)
    {
        std::vector<std::byte> bytes(7);
        bytes[0] = static_cast<std::byte>(AuxTransferPacketKind::TransferStartAck);
        WriteLittleEndian<std::uint32_t>(bytes, 1, id);
        bytes[5] = static_cast<std::byte>(accepted);
        bytes[6] = static_cast<std::byte>(reason);
        return bytes;
    }

    std::vector<std::byte> EncodeAuxTransferChunkPacket(std::uint32_t id, std::uint32_t sequence,
        std::span<std::byte const> payload)
    {
        if (id == 0 || payload.empty() || payload.size() > AuxTransferChunkPayloadSize) throw std::invalid_argument("Invalid transfer chunk");
        std::vector<std::byte> bytes(13 + payload.size());
        bytes[0] = static_cast<std::byte>(AuxTransferPacketKind::TransferChunk);
        WriteLittleEndian<std::uint32_t>(bytes, 1, id);
        WriteLittleEndian<std::uint32_t>(bytes, 5, sequence);
        WriteLittleEndian<std::uint32_t>(bytes, 9, AuxTransferCrc32(payload));
        std::ranges::copy(payload, bytes.begin() + 13);
        return bytes;
    }

    std::vector<std::byte> EncodeAuxTransferAckPacket(std::uint32_t id, std::uint32_t baseSequence,
        std::uint64_t sackMask, bool complete, bool superseded)
    {
        std::vector<std::byte> bytes(18);
        bytes[0] = static_cast<std::byte>(AuxTransferPacketKind::TransferAck);
        WriteLittleEndian<std::uint32_t>(bytes, 1, id);
        WriteLittleEndian<std::uint32_t>(bytes, 5, baseSequence);
        WriteLittleEndian<std::uint64_t>(bytes, 9, sackMask);
        bytes[17] = static_cast<std::byte>((complete ? 1 : 0) | (superseded ? 2 : 0));
        return bytes;
    }

    std::vector<std::byte> EncodeAuxTransferCancelPacket(std::uint32_t id, AuxTransferRejectReason reason)
    {
        std::vector<std::byte> bytes(6);
        bytes[0] = static_cast<std::byte>(AuxTransferPacketKind::TransferCancel);
        WriteLittleEndian<std::uint32_t>(bytes, 1, id);
        bytes[5] = static_cast<std::byte>(reason);
        return bytes;
    }
}
