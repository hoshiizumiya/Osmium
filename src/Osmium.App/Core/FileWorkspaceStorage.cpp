module;
#include <objbase.h>
#include <windows.h>

module Osmium.Core.FileWorkspaceStorage;

import std;
import Osmium.Core.FileWorkspacePaths;

namespace Osmium::Core
{
    namespace
    {
        constexpr std::size_t PageSize = 24;

        std::filesystem::path MakeIncomingPath(std::filesystem::path const& folder)
        {
            GUID id{};
            if (FAILED(CoCreateGuid(&id))) throw FileWorkspaceException("io");
            wchar_t name[64]{};
            if (StringFromGUID2(id, name, static_cast<int>(std::size(name))) == 0) throw FileWorkspaceException("io");
            std::wstring compact;
            for (wchar_t c : std::wstring_view(name)) if (c != L'{' && c != L'}' && c != L'-' && c != L'\0') compact.push_back(c);
            return folder / (L".osmium-incoming-" + compact);
        }

        bool IsSafeExistingDirectory(std::filesystem::path const& path) noexcept
        {
            const DWORD attributes = GetFileAttributesW(path.c_str());
            return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
                (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) == 0;
        }

        std::filesystem::path UniqueName(std::filesystem::path const& folder, std::wstring_view name,
                                         std::span<std::filesystem::path const> reserved)
        {
            if (!IsPortableWorkspaceName(name)) throw FileWorkspaceException("target");
            const auto available = [reserved](std::filesystem::path const& candidate)
            {
                if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
                const auto normalized = candidate.generic_wstring();
                return std::ranges::none_of(reserved, [&](auto const& path)
                {
                    const auto other = path.generic_wstring();
                    return CompareStringOrdinal(normalized.c_str(), -1, other.c_str(), -1, TRUE) == CSTR_EQUAL;
                });
            };
            auto candidate = folder / std::wstring(name);
            if (available(candidate)) return candidate;

            auto stem = std::filesystem::path(name).stem().native();
            auto extension = std::filesystem::path(name).extension().native();
            for (int index = 1; index < 10000; ++index)
            {
                auto suffix = L" (" + std::to_wstring(index) + L")";
                const auto suffixLength = suffix.size() + extension.size();
                const auto maxStem = suffixLength >= 240 ? std::size_t{1} : 240 - suffixLength;
                auto base = stem.substr(0, std::min(stem.size(), maxStem));
                candidate = folder / (base + suffix + extension);
                if (available(candidate)) return candidate;
            }
            throw FileWorkspaceException("busy");
        }

        bool IsRegularFile(std::filesystem::path const& path) noexcept
        {
            const DWORD attributes = GetFileAttributesW(path.c_str());
            return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
                (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) == 0;
        }

        void AppendUploadTree(std::filesystem::path const& source, std::wstring const& remoteBase,
            std::vector<FileJobInput>& result, std::int64_t maxTotalBytes, std::int64_t& total)
        {
            const DWORD attributes = GetFileAttributesW(source.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) != 0)
                throw FileWorkspaceException("source");
            if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
            {
                if (!IsRegularFile(source)) throw FileWorkspaceException("source");
                const auto name = source.filename().native();
                if (!IsPortableWorkspaceName(name)) throw FileWorkspaceException("source");
                const auto size = static_cast<std::int64_t>(std::filesystem::file_size(source));
                if (size < 0 || size > maxTotalBytes - total) throw FileWorkspaceException("size");
                total += size;
                const auto remotePath = RemoteWorkspaceChildPath(remoteBase, name);
                result.push_back({true, name, source.native(), remotePath, remotePath, size});
                return;
            }

            const auto folderName = source.filename().native();
            if (!IsPortableWorkspaceName(folderName)) throw FileWorkspaceException("source");
            const auto nestedBase = RemoteWorkspaceChildPath(remoteBase, folderName);
            std::error_code error;
            for (std::filesystem::directory_iterator item(source, error), end; item != end; item.increment(error))
            {
                if (error) throw FileWorkspaceException("source");
                const auto childAttributes = GetFileAttributesW(item->path().c_str());
                if (childAttributes == INVALID_FILE_ATTRIBUTES || (childAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) != 0)
                    continue;
                if ((childAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                {
                    AppendUploadTree(item->path(), nestedBase, result, maxTotalBytes, total);
                    continue;
                }
                const auto name = item->path().filename().native();
                if (!IsPortableWorkspaceName(name)) throw FileWorkspaceException("source");
                const auto size = static_cast<std::int64_t>(item->file_size(error));
                if (error || size < 0 || size > maxTotalBytes - total) throw FileWorkspaceException("size");
                total += size;
                const auto remotePath = nestedBase + L"/" + name;
                result.push_back({true, name, item->path().native(), remotePath, remotePath, size});
            }
            if (error) throw FileWorkspaceException("source");
        }
    }

    WorkspaceFolderPage ReadWorkspacePage(std::filesystem::path const& root, std::wstring_view relative,
        int offset, bool canUpload, bool canDownload)
    {
        if (offset < 0) throw FileWorkspaceException("target");
        const auto path = ResolveWorkspacePath(root, relative, false, false);
        auto entries = ReadWorkspaceDirectory(path);
        if (static_cast<std::size_t>(offset) > entries.size()) throw FileWorkspaceException("target");
        const auto begin = entries.begin() + offset;
        const auto end = begin + std::min(PageSize, static_cast<std::size_t>(entries.end() - begin));
        WorkspaceFolderPage page;
        page.Path = std::wstring(relative);
        page.Entries.assign(begin, end);
        if (end != entries.end()) page.Next = static_cast<int>(end - entries.begin());
        page.CanUpload = canUpload;
        page.CanDownload = canDownload;
        return page;
    }

    void CreateWorkspaceFolder(std::filesystem::path const& root, std::wstring_view relative)
    {
        auto path = ResolveWorkspacePath(root, relative, false, true);
        if (!CreateDirectoryW(path.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
            throw FileWorkspaceException("io");
        if (!IsSafeExistingDirectory(path)) throw FileWorkspaceException("target");
    }

    std::filesystem::path ReserveWorkspaceDestination(std::filesystem::path const& folder, std::wstring_view name,
        std::span<std::filesystem::path const> reserved)
    {
        if (!IsSafeExistingDirectory(folder)) throw FileWorkspaceException("target");
        return UniqueName(folder, name, reserved);
    }

    std::vector<FileJobInput> BuildWorkspaceUploadPlan(std::span<std::filesystem::path const> sources,
        std::wstring_view remoteFolder, std::int64_t maxTotalBytes)
    {
        if (sources.empty() || maxTotalBytes < 0) throw FileWorkspaceException("source");
        const auto remoteBase = NormalizeRemoteWorkspacePath(remoteFolder);
        std::vector<FileJobInput> result;
        std::int64_t total{};
        for (auto const& source : sources) AppendUploadTree(source, remoteBase, result, maxTotalBytes, total);
        if (result.empty()) throw FileWorkspaceException("source");
        return result;
    }

    std::vector<FileJobInput> BuildWorkspaceDownloadPlan(std::span<WorkspaceEntry const> entries,
        std::wstring_view remoteFolder, std::filesystem::path const& localFolder, std::int64_t maxTotalBytes)
    {
        if (entries.empty() || maxTotalBytes < 0 || !IsSafeExistingDirectory(localFolder)) throw FileWorkspaceException("target");
        const auto remoteBase = NormalizeRemoteWorkspacePath(remoteFolder);
        std::vector<FileJobInput> result;
        std::unordered_set<std::wstring> reservedNames;
        std::int64_t total{};
        for (auto const& entry : entries)
        {
            if (entry.Directory || !IsPortableWorkspaceName(entry.Name) || entry.Size < 0 || entry.Size > maxTotalBytes - total)
                throw FileWorkspaceException(entry.Directory ? "directory" : "size");
            total += entry.Size;
            const auto destination = ReserveWorkspaceDestination(localFolder, entry.Name);
            auto foldedName = destination.filename().native();
            std::ranges::transform(foldedName, foldedName.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towupper(c)); });
            if (!reservedNames.insert(std::move(foldedName)).second) throw FileWorkspaceException("busy");
            const auto remotePath = RemoteWorkspaceChildPath(remoteBase, entry.Name);
            result.push_back({false, entry.Name, remotePath, destination.native(), destination.native(), entry.Size});
        }
        return result;
    }

    WorkspaceFileSink::WorkspaceFileSink(std::filesystem::path destination, std::int64_t expectedSize,
        std::function<bool()> canWrite, std::function<void(std::int64_t)> progress)
        : destination_(std::move(destination)), expectedSize_(expectedSize), canWrite_(std::move(canWrite)), progress_(std::move(progress))
    {
        if (expectedSize_ < 0) throw FileWorkspaceException("size");
        auto const folder = destination_.parent_path();
        if (!IsSafeExistingDirectory(folder) || destination_.filename().empty()) throw FileWorkspaceException("target");
        const auto attrs = GetFileAttributesW(destination_.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES) throw FileWorkspaceException("busy");
        temporary_ = MakeIncomingPath(folder);
        output_.open(temporary_, std::ios::binary | std::ios::out | std::ios::trunc);
        if (!output_) throw FileWorkspaceException("io");
    }

    WorkspaceFileSink::~WorkspaceFileSink()
    {
        output_.close();
        if (!committed_) DeleteFileW(temporary_.c_str());
    }

    std::int64_t WorkspaceFileSink::BytesWritten() const noexcept { return bytesWritten_; }
    std::filesystem::path const& WorkspaceFileSink::Destination() const noexcept { return destination_; }

    void WorkspaceFileSink::CheckWritable(std::stop_token cancellation) const
    {
        if (cancellation.stop_requested()) throw FileWorkspaceException("cancelled");
        if (canWrite_ && !canWrite_()) throw FileWorkspaceException("denied");
    }

    void WorkspaceFileSink::Write(std::span<std::byte const> bytes, std::stop_token cancellation)
    {
        CheckWritable(cancellation);
        if (bytes.size() > static_cast<std::size_t>(expectedSize_ - bytesWritten_)) throw FileWorkspaceException("size");
        output_.write(reinterpret_cast<char const*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!output_) throw FileWorkspaceException("io");
        bytesWritten_ += static_cast<std::int64_t>(bytes.size());
        if (progress_) progress_(bytesWritten_);
    }

    void WorkspaceFileSink::Commit(std::stop_token cancellation)
    {
        CheckWritable(cancellation);
        if (bytesWritten_ != expectedSize_) throw FileWorkspaceException("size");
        output_.flush();
        if (!output_) throw FileWorkspaceException("io");
        output_.close();
        CheckWritable(cancellation);
        if (!IsSafeExistingDirectory(destination_.parent_path()) || GetFileAttributesW(destination_.c_str()) != INVALID_FILE_ATTRIBUTES)
            throw FileWorkspaceException("target");
        if (!MoveFileExW(temporary_.c_str(), destination_.c_str(), MOVEFILE_WRITE_THROUGH)) throw FileWorkspaceException("io");
        committed_ = true;
    }
}
