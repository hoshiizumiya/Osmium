module;
#include <windows.h>
module Osmium.Core.FileWorkspacePaths;

import std;
import winrt_base;

namespace Osmium::Core
{
    namespace
    {
        std::size_t Utf8Length(std::wstring_view value)
        {
            if (value.empty()) return 0;
            const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
            if (count <= 0) throw FileWorkspaceException("target");
            return static_cast<std::size_t>(count);
        }

        bool IsDeviceName(std::wstring_view name) noexcept
        {
            std::wstring stem(name.substr(0, name.find(L'.')));
            while (!stem.empty() && stem.back() == L' ') stem.pop_back();
            std::transform(stem.begin(), stem.end(), stem.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towupper(c)); });
            if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" || stem == L"NUL" ||
                stem == L"CONIN$" || stem == L"CONOUT$") return true;
            if (stem.size() == 4 && (stem.starts_with(L"COM") || stem.starts_with(L"LPT")))
                return std::wstring_view(L"123456789¹²³").find(stem[3]) != std::wstring_view::npos;
            return false;
        }

        DWORD TryAttributes(std::filesystem::path const& path) noexcept
        {
            return GetFileAttributesW(path.c_str());
        }

        bool IsAvailableWorkspaceVolume(std::filesystem::path const& path)
        {
            const auto type = GetDriveTypeW(path.c_str());
            return type != DRIVE_UNKNOWN && type != DRIVE_NO_ROOT_DIR && TryAttributes(path) != INVALID_FILE_ATTRIBUTES;
        }
    }

    bool IsPortableWorkspaceName(std::wstring_view name) noexcept
    {
        try
        {
            if (name.empty() || Utf8Length(name) > 255 || name == L"." || name == L".." || name.back() == L'.' || name.back() == L' ' ||
                name.size() >= 17 && _wcsnicmp(std::wstring(name).c_str(), L".osmium-incoming-", 17) == 0 || IsDeviceName(name)) return false;
            for (wchar_t c : name)
                if (c < 32 || std::wstring_view(L"<>:\"/\\|?*").find(c) != std::wstring_view::npos) return false;
            return true;
        }
        catch (...) { return false; }
    }

    std::vector<std::wstring> SplitWorkspacePath(std::wstring_view path, bool allowEmpty)
    {
        if (path.empty() && allowEmpty) return {};
        if (path.empty() || Utf8Length(path) > 2048) throw FileWorkspaceException("target");
        std::vector<std::wstring> parts;
        std::size_t start = 0;
        while (start <= path.size())
        {
            const auto end = path.find(L'/', start);
            const auto part = path.substr(start, end == std::wstring_view::npos ? path.size() - start : end - start);
            if (!IsPortableWorkspaceName(part)) throw FileWorkspaceException("target");
            parts.emplace_back(part);
            if (end == std::wstring_view::npos) break;
            start = end + 1;
        }
        return parts;
    }

    std::wstring NormalizeRemoteWorkspacePath(std::wstring_view path)
    {
        std::wstring normalized(path);
        std::ranges::replace(normalized, L'\\', L'/');
        const auto isDriveLetter = [](wchar_t ch) { return (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z'); };
        const auto rootLength = normalized.starts_with(L'/') ? 1u :
            normalized.size() >= 3 && isDriveLetter(normalized[0]) && normalized[1] == L':' && normalized[2] == L'/' ? 3u : 0u;
        while (normalized.size() > rootLength && normalized.ends_with(L'/')) normalized.pop_back();
        SplitWorkspacePath(std::wstring_view(normalized).substr(rootLength), true);
        return normalized;
    }

    std::wstring RemoteWorkspaceChildPath(std::wstring_view parent, std::wstring_view child)
    {
        auto path = std::wstring(parent);
        if (!path.empty() && !path.ends_with(L'/') && !path.ends_with(L'\\')) path += L'/';
        path += child;
        return path;
    }

    std::filesystem::path ResolveWorkspacePath(std::filesystem::path const& root, std::wstring_view relative,
        bool file, bool createDirectories)
    {
        const auto parts = SplitWorkspacePath(relative, !file);
        auto path = root;
        const auto rootAttributes = TryAttributes(path);
        if (rootAttributes == INVALID_FILE_ATTRIBUTES || !(rootAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (rootAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) throw FileWorkspaceException("target");
        for (std::size_t index = 0; index < parts.size(); ++index)
        {
            path /= parts[index];
            const bool lastFile = file && index + 1 == parts.size();
            const DWORD attributes = TryAttributes(path);
            if (lastFile)
            {
                if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)))
                    throw FileWorkspaceException("target");
                continue;
            }
            if (attributes == INVALID_FILE_ATTRIBUTES && createDirectories) std::filesystem::create_directory(path);
            const DWORD current = TryAttributes(path);
            if (current == INVALID_FILE_ATTRIBUTES || !(current & FILE_ATTRIBUTE_DIRECTORY) || (current & FILE_ATTRIBUTE_REPARSE_POINT))
                throw FileWorkspaceException("target");
        }
        return path;
    }

    std::filesystem::path ResolveStandaloneWorkspacePath(std::filesystem::path const& home,
        std::wstring_view requested, bool file, bool createDirectories)
    {
        auto absolute = requested.empty() && !file && !createDirectories
            ? home.generic_wstring() : std::wstring(requested);
        std::ranges::replace(absolute, L'\\', L'/');
        if (absolute.size() < 3 || absolute[1] != L':' || absolute[2] != L'/' ||
            !(absolute[0] >= L'A' && absolute[0] <= L'Z') && !(absolute[0] >= L'a' && absolute[0] <= L'z'))
            throw FileWorkspaceException("target");
        const std::filesystem::path volume(absolute.substr(0, 3));
        if (!IsAvailableWorkspaceVolume(volume)) throw FileWorkspaceException("target");
        if (!file) while (absolute.size() > 3 && absolute.back() == L'/') absolute.pop_back();
        auto path = ResolveWorkspacePath(volume, std::wstring_view(absolute).substr(3), file, createDirectories);
        if (file && (absolute.size() == 3 || absolute.back() == L'/')) throw FileWorkspaceException("target");
        return path;
    }

    std::vector<std::filesystem::path> AvailableWorkspaceVolumes()
    {
        std::vector<std::filesystem::path> volumes;
        const auto drives = GetLogicalDrives();
        for (unsigned i = 0; i < 26; ++i)
        {
            if (!(drives & (1u << i))) continue;
            const std::filesystem::path path(std::wstring{static_cast<wchar_t>(L'A' + i), L':', L'\\'});
            if (IsAvailableWorkspaceVolume(path)) volumes.push_back(path);
        }
        return volumes;
    }

    std::vector<WorkspaceEntry> ReadWorkspaceDirectory(std::filesystem::path const& path)
    {
        std::vector<WorkspaceEntry> result;
        for (auto const& item : std::filesystem::directory_iterator(path))
        {
            const auto name = item.path().filename().native();
            const auto attributes = TryAttributes(item.path());
            if (!IsPortableWorkspaceName(name) || attributes == INVALID_FILE_ATTRIBUTES ||
                (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))) continue;
            const bool directory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            std::error_code error;
            const auto modified = item.last_write_time(error);
            const auto modifiedMs = error ? 0 : std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::clock_cast<std::chrono::system_clock>(modified).time_since_epoch()).count();
            const auto size = directory ? 0 : item.file_size(error);
            if (!directory && (error || size > static_cast<std::uintmax_t>(std::numeric_limits<std::int64_t>::max()))) continue;
            result.push_back({name, directory, static_cast<std::int64_t>(size), modifiedMs});
        }
        std::stable_sort(result.begin(), result.end(), [](auto const& a, auto const& b)
        {
            if (a.Directory != b.Directory) return a.Directory > b.Directory;
            return a.Name < b.Name;
        });
        return result;
    }
}
