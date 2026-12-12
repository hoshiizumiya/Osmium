export module Osmium.Core.ClipboardService;

import std;
import Osmium.Core.AuxTransferTypes;

export namespace Osmium::Core
{
    struct ClipboardStamp final
    {
        static constexpr std::size_t Size = 32;
        std::uint64_t CopiedAt{};
        ClipboardSourceId Source{};
        std::uint64_t CopyId{};
        std::array<std::uint8_t, Size> Encode() const noexcept;
        static std::optional<ClipboardStamp> Decode(std::span<std::uint8_t const> bytes) noexcept;
    };

    enum class ClipboardWriteResult { Written, Superseded, Unavailable, TooLarge };

    class ClipboardService final
    {
    public:
        static std::uint32_t SequenceNumber() noexcept;
        static ClipboardSourceId SourceIdentity() noexcept;
        static ClipboardStamp Stamp(std::uint32_t sequence) noexcept;
        static bool HasRemoteOrigin() noexcept;
        static bool HasRawImage() noexcept;
        static bool IsSuperseded(ClipboardStamp const& stamp);
        static void RememberRemoteCopy(ClipboardStamp const& stamp);
        static std::vector<std::byte> ReadRaw(std::uint32_t expected, bool images, std::size_t limit, bool& oversized);
        static ClipboardWriteResult WriteRaw(std::span<std::byte const> bytes, std::uint32_t expected,
            ClipboardSourceId const& peer, std::size_t limit, bool images, std::uint32_t* writtenSequence);
        static std::optional<std::wstring> ReadText() noexcept;
        static bool WriteText(std::wstring_view text, std::uint32_t* writtenSequence = nullptr) noexcept;
        static bool WriteText(std::wstring_view text, std::optional<std::uint32_t> expectedSequence,
                              std::uint32_t* writtenSequence) noexcept;
        static bool HasDropFiles() noexcept;
        static bool HasDibImage() noexcept;
        static std::optional<std::vector<std::filesystem::path>> ReadDropFiles(std::uint32_t* sequence = nullptr) noexcept;
        static std::optional<std::vector<std::uint8_t>> ReadDib(std::size_t maxBytes) noexcept;
        static std::optional<std::vector<std::uint8_t>> ConvertPngToDib(
            std::span<std::uint8_t const> pngBytes, std::size_t maxBytes) noexcept;
        static std::optional<std::vector<std::uint8_t>> ConvertDibToPng(
            std::span<std::uint8_t const> dibBytes) noexcept;
        static bool WriteDropFiles(std::span<std::filesystem::path const> paths,
                                   std::optional<std::uint32_t> expectedSequence = std::nullopt, std::uint32_t* writtenSequence = nullptr) noexcept;
        static std::optional<std::uint32_t> SetFileOffer(std::uint32_t expectedSequence) noexcept;
        static bool IsCurrentFileOffer(std::uint32_t sequence) noexcept;
        static void ClearFileOffer(std::uint32_t sequence, std::uint32_t* writtenSequence = nullptr) noexcept;
        static bool WriteDib(std::span<std::uint8_t const> dibBytes, std::uint32_t* writtenSequence = nullptr) noexcept;
        static bool WriteDib(std::span<std::uint8_t const> dibBytes, std::optional<std::uint32_t> expectedSequence,
                             std::uint32_t* writtenSequence) noexcept;
        static std::filesystem::path StagingRootDirectory();
        static bool IsInsideStagingDirectory(std::filesystem::path const& path) noexcept;
        static void CleanupOldStagingDirectories(std::chrono::hours maxAge) noexcept;
    };
}
