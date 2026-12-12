export module Osmium.Core.AuxTransferTypes;

import std;
import Osmium.Core.OsmiumSettings;

export namespace Osmium::Core
{
    enum class AuxTransferType : std::uint8_t
    {
        ClipboardText = 1, ClipboardImage = 2, FileBatch = 3, DesktopWallpaper = 4,
        FileClipboard = 5, PortMapping = 6, FileWorkspaceControl = 7, FileWorkspaceData = 8, ClipboardRaw = 10
    };

    inline constexpr std::size_t MaxDesktopWallpaperBytes = 512 * 1024;

    enum class AuxTransferRejectReason : std::uint8_t
    {
        None = 0, Disabled = 1, TooLarge = 2, DirectionNotAllowed = 3, IoError = 4, Cancelled = 5
    };

    enum class AuxTransferState : std::uint8_t
    {
        Started, Progress, Completed, Failed, Cancelled, Rejected
    };

    struct AuxFeatureConfig final
    {
        bool SharedClipboardEnabled{};
        bool FileTransferEnabled{};
        FileTransferDirection Direction{ FileTransferDirection::Bidirectional };
        int MaxFileTransferMb{ 256 };
        int MaxClipboardMb{ 8 };
        bool operator==(AuxFeatureConfig const&) const = default;
    };

    using ClipboardSourceId = std::array<std::uint8_t, 16>;

    struct AuxClipboardPeer final
    {
        ClipboardSourceId Source{};
        std::uint8_t Capabilities{};
        std::uint8_t Features{};
        int LimitMiB{5};
    };

    struct AuxFeatureState final
    {
        AuxFeatureConfig Local;
        std::optional<AuxFeatureConfig> Remote;
        std::uint32_t Sequence{};
        bool Controller{}, Stopped{}, HostAllowsFileTransfer{}, ConfigAcknowledged{};
        std::optional<AuxClipboardPeer> ClipboardPeer;

        bool CanExchangeRawClipboard() const noexcept
        {
            return !Stopped && ClipboardPeer && Local.SharedClipboardEnabled &&
                (Remote ? Remote->SharedClipboardEnabled : Controller);
        }

        bool CanExchangeClipboardFiles() const noexcept
        {
            return CanExchangeRawClipboard() && (ClipboardPeer->Features & 2) != 0;
        }

        bool PeerAcceptsClipboardFiles() const noexcept
        {
            return CanExchangeClipboardFiles() && (ClipboardPeer->Capabilities & 64) != 0;
        }

        std::size_t ClipboardLimit() const noexcept
        {
            return static_cast<std::size_t>(std::min(Local.MaxClipboardMb, ClipboardPeer ? ClipboardPeer->LimitMiB : 5)) * 1024 * 1024;
        }

        bool CanSendClipboard() const noexcept
        {
            return !Stopped && Local.SharedClipboardEnabled && Remote && Remote->SharedClipboardEnabled;
        }

        bool FilePolicyAllows() const noexcept
        {
            return !Stopped && Local.FileTransferEnabled && Remote && Remote->FileTransferEnabled &&
                HostAllowsFileTransfer && (!Controller || ConfigAcknowledged);
        }

        bool CanSendFiles() const noexcept
        {
            const auto direction = Controller ? FileTransferDirection::ControllerToHostOnly : FileTransferDirection::HostToControllerOnly;
            return FilePolicyAllows() &&
                (Local.Direction == FileTransferDirection::Bidirectional || Local.Direction == direction) &&
                (Remote->Direction == FileTransferDirection::Bidirectional || Remote->Direction == direction);
        }

        bool CanReceiveFiles() const noexcept
        {
            const auto direction = Controller ? FileTransferDirection::HostToControllerOnly : FileTransferDirection::ControllerToHostOnly;
            return FilePolicyAllows() &&
                (Local.Direction == FileTransferDirection::Bidirectional || Local.Direction == direction) &&
                (Remote->Direction == FileTransferDirection::Bidirectional || Remote->Direction == direction);
        }
    };

    struct AuxTransferProgress final
    {
        bool IsOutgoing{};
        AuxTransferType TransferType{ AuxTransferType::ClipboardText };
        std::wstring SummaryName;
        int ItemCount{};
        std::int64_t TransferredBytes{};
        std::int64_t TotalBytes{};
        AuxTransferState State{ AuxTransferState::Started };
        AuxTransferRejectReason RejectReason{ AuxTransferRejectReason::None };
        std::optional<std::wstring> ErrorMessage;
        bool PasteReplayed{};
        bool IsClipboardOperation{};
    };

    inline constexpr std::size_t AuxClipboardChunkPayloadSize = 1160;
    inline constexpr std::size_t MaxPortPacketBytes = 16 * 1024 + 5;
}
