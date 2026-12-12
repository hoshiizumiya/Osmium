export module Osmium.Core.FileWorkspaceClient;

import std;
import winrt.Windows.Data.Json;
import Osmium.Core.FileWorkspacePaths;
import Osmium.Core.FileWorkspaceStorage;

export namespace Osmium::Core
{
    class FileWorkspaceClient final
    {
    public:
        using SendControl = std::function<bool(std::span<std::byte const>)>;
        using SendFile = std::function<bool(std::filesystem::path const&, std::int64_t, std::uint32_t,
            std::function<void(std::int64_t)> const&, std::stop_token)>;
        using Access = std::function<bool()>;

        FileWorkspaceClient(SendControl sendControl, SendFile sendFile, Access canSend, Access canReceive,
                            bool standalone = false);
        ~FileWorkspaceClient();
        FileWorkspaceClient(FileWorkspaceClient const&) = delete;
        FileWorkspaceClient& operator=(FileWorkspaceClient const&) = delete;

        WorkspaceFolderPage ListRemote(std::wstring_view path, int offset = 0, std::stop_token cancellation = {});
        void CreateRemoteFolder(std::wstring_view path, std::stop_token cancellation = {});
        std::wstring Upload(std::filesystem::path const& source, std::wstring_view target, std::int64_t size,
            std::function<void(std::int64_t)> progress = {}, std::stop_token cancellation = {});
        std::filesystem::path Download(std::wstring_view source, std::filesystem::path const& destinationFolder,
            std::int64_t size, std::function<void(std::int64_t)> progress = {}, std::stop_token cancellation = {},
            std::optional<std::wstring_view> destinationName = std::nullopt);
        void HandleControlPacket(std::span<std::byte const> packet) noexcept;
        bool OpenIncomingFile(std::uint32_t grantId, std::int64_t size) noexcept;
        bool HandleIncomingFile(std::uint32_t grantId, std::filesystem::path const& payload,
            std::int64_t size) noexcept;
        void Close() noexcept;

    private:
        struct PendingFile final
        {
            std::filesystem::path Destination;
            std::int64_t Size{};
            std::function<void(std::int64_t)> Progress;
            std::shared_ptr<std::promise<std::filesystem::path>> Completion;
            std::stop_token Cancellation;
            std::chrono::steady_clock::time_point Created{std::chrono::steady_clock::now()};
            bool Opened{};
        };
        std::uint32_t AllocateId() noexcept;
        winrt::Windows::Data::Json::JsonObject Request(std::uint32_t id,
            winrt::Windows::Data::Json::JsonObject request, std::stop_token cancellation);
        void SendCancel(std::uint32_t id) noexcept;
        const bool standalone_;
        SendControl sendControl_;
        SendFile sendFile_;
        Access canSend_;
        Access canReceive_;
        std::atomic<std::uint32_t> nextId_{1};
        std::mutex mutex_;
        std::unordered_map<std::uint32_t, std::shared_ptr<std::promise<winrt::Windows::Data::Json::JsonObject>>> requests_;
        std::unordered_map<std::uint32_t, PendingFile> pendingFiles_;
        bool closed_{};
    };
}
