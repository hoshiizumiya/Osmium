export module Osmium.Core.FileWorkspaceStorage;

import std;
import Osmium.Core.FileWorkspacePaths;
import Osmium.Core.FileWorkspaceQueue;

export namespace Osmium::Core
{
    struct WorkspaceFolderPage final
    {
        std::wstring Path;
        std::vector<WorkspaceEntry> Entries;
        std::optional<int> Next;
        bool CanUpload{};
        bool CanDownload{};
        std::optional<std::wstring> Parent;
        std::vector<std::pair<std::wstring, std::wstring>> Volumes;
    };

    WorkspaceFolderPage ReadWorkspacePage(std::filesystem::path const& root, std::wstring_view relative,
        int offset, bool canUpload, bool canDownload);
    void CreateWorkspaceFolder(std::filesystem::path const& root, std::wstring_view relative);
    std::filesystem::path ReserveWorkspaceDestination(std::filesystem::path const& folder, std::wstring_view name,
        std::span<std::filesystem::path const> reserved = {});
    std::vector<FileJobInput> BuildWorkspaceUploadPlan(std::span<std::filesystem::path const> sources,
        std::wstring_view remoteFolder, std::int64_t maxTotalBytes);
    std::vector<FileJobInput> BuildWorkspaceDownloadPlan(std::span<WorkspaceEntry const> entries,
        std::wstring_view remoteFolder, std::filesystem::path const& localFolder, std::int64_t maxTotalBytes);

    class WorkspaceFileSink final
    {
    public:
        WorkspaceFileSink(std::filesystem::path destination, std::int64_t expectedSize,
            std::function<bool()> canWrite = {}, std::function<void(std::int64_t)> progress = {});
        ~WorkspaceFileSink();
        WorkspaceFileSink(WorkspaceFileSink const&) = delete;
        WorkspaceFileSink& operator=(WorkspaceFileSink const&) = delete;

        std::int64_t BytesWritten() const noexcept;
        std::filesystem::path const& Destination() const noexcept;
        void Write(std::span<std::byte const> bytes, std::stop_token cancellation = {});
        void Commit(std::stop_token cancellation = {});

    private:
        void CheckWritable(std::stop_token cancellation) const;
        std::filesystem::path destination_;
        std::filesystem::path temporary_;
        std::ofstream output_;
        std::int64_t expectedSize_{};
        std::int64_t bytesWritten_{};
        std::function<bool()> canWrite_;
        std::function<void(std::int64_t)> progress_;
        bool committed_{};
    };
}
