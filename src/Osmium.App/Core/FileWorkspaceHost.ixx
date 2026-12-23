export module Osmium.Core.FileWorkspaceHost;

import std;
import Osmium.Core.AuxTransferTypes;
import Osmium.Core.FileWorkspacePaths;

export namespace Osmium::Core
{
    class FileWorkspaceHost final
    {
    public:
        using SendControl = std::function<bool(std::span<std::byte const>)>;
        using SendFile = std::function<std::uint32_t(std::filesystem::path const&, std::int64_t,
            std::uint32_t grantId, std::wstring_view displayName)>;
        using CancelTransfer = std::function<void(std::uint32_t)>;
        using WaitTransfer = std::function<bool(std::uint32_t, std::stop_token)>;
        using Access = std::function<bool()>;

        FileWorkspaceHost(std::filesystem::path root, SendControl sendControl, SendFile sendFile,
            CancelTransfer cancelTransfer, WaitTransfer waitTransfer, Access canSend, Access canReceive,
            bool standalone = false);
        ~FileWorkspaceHost();
        FileWorkspaceHost(FileWorkspaceHost const&) = delete;
        FileWorkspaceHost& operator=(FileWorkspaceHost const&) = delete;

        void HandleControl(std::span<std::byte const> packet) noexcept;
        bool OpenIncomingFile(std::uint32_t grantId, std::int64_t size) noexcept;
        bool HandleIncomingFile(std::uint32_t grantId, std::filesystem::path const& payload,
            std::int64_t size) noexcept;
        void Close() noexcept;

    private:
        struct Grant final
        {
            std::filesystem::path Destination;
            std::int64_t Size{};
            std::chrono::steady_clock::time_point Expires;
            bool Opened{}, Committing{}, Cancelled{};
        };
        struct DownloadWorker final
        {
            std::shared_ptr<std::atomic_bool> Finished;
            std::jthread Thread;
        };
        void RequireTransferSlotLocked(std::uint32_t id);
        bool SendReply(std::uint32_t id, std::wstring_view path, std::wstring_view error,
            std::span<WorkspaceEntry const> entries = {}, std::optional<int> next = std::nullopt, bool listing = false);
        std::filesystem::path Resolve(std::wstring_view path, bool file = false, bool create = false) const;
        std::filesystem::path root_;
        const bool standalone_;
        SendControl sendControl_;
        SendFile sendFile_;
        CancelTransfer cancelTransfer_;
        WaitTransfer waitTransfer_;
        Access canSend_;
        Access canReceive_;
        std::mutex mutex_;
        std::unordered_map<std::uint32_t, Grant> grants_;
        std::unordered_map<std::uint32_t, std::uint32_t> outgoingTransfers_;
        std::vector<DownloadWorker> workers_;
        bool closed_{};
    };
}
