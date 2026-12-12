module;
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wil/resource.h>

module Osmium.Core.ClipboardService;
import std;
import winrt.Windows.Foundation;
import winrt.Windows.Data.Json;
import winrt.Windows.Graphics.Imaging;
import winrt.Windows.Storage.Streams;

namespace Osmium::Core
{
    namespace
    {
        constexpr UINT UnicodeText = CF_UNICODETEXT;
        constexpr UINT Dib = CF_DIB;
        constexpr UINT DibV5 = CF_DIBV5;
        constexpr UINT DropFiles = CF_HDROP;
        constexpr int OpenAttempts = 8;

        UINT PreferredDropEffectFormat() noexcept
        {
            return RegisterClipboardFormatW(L"Preferred DropEffect");
        }
        UINT PngFormat() noexcept
        {
            return RegisterClipboardFormatW(L"PNG");
        }
        UINT FileOfferFormat() noexcept
        {
            return RegisterClipboardFormatW(L"Osmium File Clipboard Offer");
        }

        HWND ClipboardOwner() noexcept
        {
            HWND owner = GetActiveWindow();
            return owner ? owner : GetForegroundWindow();
        }

        bool CopyClipboardFormat(UINT format, std::size_t maxBytes, std::vector<std::uint8_t>& output) noexcept
        {
            if (!IsClipboardFormatAvailable(format)) return false;
            HANDLE data = GetClipboardData(format);
            if (!data) return false;
            const auto size = GlobalSize(data);
            if (!size || size > maxBytes) return false;
            auto source = static_cast<std::uint8_t const*>(GlobalLock(data));
            if (!source) return false;
            output.assign(source, source + size);
            GlobalUnlock(data);
            return true;
        }

        bool WriteClipboardFormat(UINT format, std::span<std::uint8_t const> bytes) noexcept
        {
            if (!format || bytes.empty()) return false;
            HGLOBAL global = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes.size());
            if (!global) return false;
            auto destination = static_cast<std::uint8_t*>(GlobalLock(global));
            if (!destination)
            {
                GlobalFree(global); return false;
            }
            std::copy(bytes.begin(), bytes.end(), destination);
            GlobalUnlock(global);
            if (SetClipboardData(format, global)) return true;
            GlobalFree(global);
            return false;
        }

        void WriteU16(std::vector<std::uint8_t>& data, std::size_t offset, std::uint16_t value)
        {
            data[offset] = static_cast<std::uint8_t>(value);
            data[offset + 1] = static_cast<std::uint8_t>(value >> 8);
        }

        void WriteU32(std::vector<std::uint8_t>& data, std::size_t offset, std::uint32_t value)
        {
            for (int i = 0; i < 4; ++i) data[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
        }

        std::uint32_t ReadU32(std::span<std::uint8_t const> data, std::size_t offset)
        {
            return static_cast<std::uint32_t>(data[offset]) |
                (static_cast<std::uint32_t>(data[offset + 1]) << 8) |
                (static_cast<std::uint32_t>(data[offset + 2]) << 16) |
                (static_cast<std::uint32_t>(data[offset + 3]) << 24);
        }

        std::uint16_t ReadU16(std::span<std::uint8_t const> data, std::size_t offset)
        {
            return static_cast<std::uint16_t>(data[offset] | (static_cast<std::uint16_t>(data[offset + 1]) << 8));
        }

        bool OpenClipboardWithRetry(HWND owner) noexcept
        {
            for (int attempt = 0; attempt < OpenAttempts; ++attempt)
            {
                if (OpenClipboard(owner)) return true;
                if (attempt + 1 < OpenAttempts) std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
            return false;
        }
    }

    namespace
    {
        constexpr std::size_t RawHeader = 36;
        constexpr std::size_t RawMetadataLimit = 32 * 1024;
        constexpr std::size_t RawFormatLimit = 64;
        constexpr std::size_t ClipboardHardLimit = 64 * 1024 * 1024;
        constexpr std::wstring_view RegisteredPrefix = L"win32:registered:";

        UINT OriginFormat() noexcept { return RegisterClipboardFormatW(L"Osmium Remote Clipboard"); }

        struct PortableAlias { std::wstring_view Mime, Legacy; wchar_t const* Name; UINT Standard{}; };
        constexpr PortableAlias Aliases[] = {
            {L"image/png", L"win32:PNG", L"PNG"}, {L"image/jpeg", L"win32:JFIF", L"JFIF"},
            {L"image/gif", L"win32:GIF", L"GIF"}, {L"image/tiff", L"win32:CF_TIFF", nullptr, CF_TIFF},
            {L"image/tiff", L"win32:TIFF", L"TIFF"}, {L"text/rtf", L"win32:Rich Text Format", L"Rich Text Format"}
        };

        UINT AliasFormat(PortableAlias const& alias)
        {
            return alias.Standard ? alias.Standard : RegisterClipboardFormatW(alias.Name);
        }

        bool CleanIdentifier(std::wstring_view id)
        {
            return !id.empty() && id.size() <= 255 &&
                !std::ranges::any_of(id, [](wchar_t ch) { return ch < 32 || (ch >= 127 && ch < 160); }) &&
                winrt::to_string(winrt::hstring(id)).size() <= 255;
        }

        std::wstring Lower(std::wstring_view value)
        {
            std::wstring result(value);
            for (auto& ch : result) if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
            return result;
        }

        bool SafeMime(std::wstring_view id)
        {
            if (!CleanIdentifier(id)) return false;
            auto media = Lower(id.substr(0, id.find(L';')));
            while (!media.empty() && media.back() == L' ') media.pop_back();
            if (media.starts_with(L"application/x-osmium-")) return false;
            constexpr std::wstring_view excluded[] = {
                L"text/uri-list", L"text/x-moz-url", L"text/x-moz-url-data", L"application/x-qt-windows-mime",
                L"application/x-gnome-copied-files", L"application/x-kde-cutselection", L"application/x-kde4-urilist",
                L"application/x-moz-file", L"application/x-java-file-list", L"application/vnd.portal.filetransfer",
                L"application/vnd.portal.files", L"application/x-file-promise", L"application/x-file-list",
                L"application/x-ole-object", L"application/x-windows-file-drop"
            };
            const auto slash = media.find(L'/');
            return slash != std::wstring::npos && slash != 0 && slash + 1 < media.size() &&
                media.find(L'/', slash + 1) == std::wstring::npos &&
                std::ranges::all_of(media, [](wchar_t ch)
                {
                    return (ch >= L'a' && ch <= L'z') || (ch >= L'0' && ch <= L'9') ||
                        std::wstring_view(L"!#$%&'*+-.^_|~/").find(ch) != std::wstring_view::npos;
                }) && std::ranges::find(excluded, media) == std::end(excluded);
        }

        bool SafeRegisteredFormat(std::wstring_view name)
        {
            if (!CleanIdentifier(name) || name.find(L'/') != std::wstring_view::npos ||
                name.front() == L' ' || name.back() == L' ' ||
                winrt::to_string(winrt::hstring(name)).size() > 255 - RegisteredPrefix.size()) return false;
            constexpr std::wstring_view excluded[] = {
                L"filegroupdescriptor", L"filegroupdescriptorw", L"filecontents", L"filename", L"filenamew",
                L"shell idlist array", L"shell object offsets", L"filenamemap", L"filenamemapw", L"preferred dropeffect",
                L"performed dropeffect", L"logical performed dropeffect", L"paste succeeded", L"ole private data",
                L"dataobject", L"link source", L"link source descriptor", L"uniformresourcelocator", L"uniformresourcelocatorw",
                L"excludeclipboardcontentfrommonitorprocessing", L"canincludeinclipboardhistory", L"canuploadtocloudclipboard"
            };
            const auto lower = Lower(name);
            return !lower.starts_with(L"osmium ") && std::ranges::find(excluded, lower) == std::end(excluded);
        }

        bool IsImage(std::wstring_view id)
        {
            return Lower(id).starts_with(L"image/") || id == L"win32:CF_DIB" || id == L"win32:CF_DIBV5" ||
                std::ranges::any_of(Aliases, [id](auto const& a) { return a.Legacy == id && a.Mime.starts_with(L"image/"); });
        }

        std::wstring NativeId(UINT format)
        {
            if (format == UnicodeText) return L"win32:CF_UNICODETEXT";
            if (format == Dib) return L"win32:CF_DIB";
            if (format == DibV5) return L"win32:CF_DIBV5";
            if (format == RegisterClipboardFormatW(L"HTML Format")) return L"win32:CF_HTML";
            if (format == CF_TIFF) return L"image/tiff";
            if (format < 0xc000) return {};
            wchar_t name[256]{};
            const int length = GetClipboardFormatNameW(format, name, static_cast<int>(std::size(name)));
            if (length <= 0) return {};
            const std::wstring_view value(name, length);
            for (const auto& a : Aliases) if (a.Name && value == a.Name) return std::wstring(a.Mime);
            if (SafeMime(value)) return std::wstring(value);
            if (SafeRegisteredFormat(value)) return std::wstring(RegisteredPrefix) + name;
            return {};
        }

        UINT ResolveNative(std::wstring const& id)
        {
            if (id == L"win32:CF_UNICODETEXT") return UnicodeText;
            if (id == L"win32:CF_DIB") return Dib;
            if (id == L"win32:CF_DIBV5") return DibV5;
            if (id == L"win32:CF_HTML") return RegisterClipboardFormatW(L"HTML Format");
            for (const auto& a : Aliases) if (id == a.Legacy) return AliasFormat(a);
            if (id.starts_with(RegisteredPrefix))
            {
                const auto name = id.substr(RegisteredPrefix.size());
                return SafeRegisteredFormat(name) ? RegisterClipboardFormatW(name.c_str()) : 0;
            }
            return SafeMime(id) ? RegisterClipboardFormatW(id.c_str()) : 0;
        }

        std::vector<std::uint8_t> UnicodeBytes(std::span<std::uint8_t const> utf8)
        {
            if (utf8.empty()) return {};
            const auto input = reinterpret_cast<char const*>(utf8.data());
            const int size = static_cast<int>(utf8.size());
            const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input, size, nullptr, 0);
            if (!count) return {};
            std::wstring text(count + 1, L'\0');
            if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input, size, text.data(), count)) return {};
            const auto begin = reinterpret_cast<std::uint8_t const*>(text.data());
            return {begin, begin + text.size() * sizeof(wchar_t)};
        }

        std::size_t HtmlOffset(std::string_view html, std::string_view label)
        {
            const auto position = html.substr(0, 512).find(label);
            if (position == std::string_view::npos) return 0;
            std::size_t offset{};
            const auto begin = html.data() + position + label.size();
            const auto result = std::from_chars(begin, html.data() + html.size(), offset);
            return result.ec == std::errc{} ? offset : 0;
        }

        std::vector<std::uint8_t> WindowsHtml(std::span<std::uint8_t const> fragment)
        {
            constexpr std::string_view start = "<html><body><!--StartFragment-->";
            constexpr std::string_view end = "<!--EndFragment--></body></html>";
            constexpr std::string_view layout =
                "Version:1.0\r\nStartHTML:{:010}\r\nEndHTML:{:010}\r\nStartFragment:{:010}\r\nEndFragment:{:010}\r\n";
            constexpr int zero = 0;
            const auto header = std::vformat(layout, std::make_format_args(zero, zero, zero, zero)).size();
            const auto first = header + start.size();
            const auto last = first + fragment.size();
            const auto finish = last + end.size();
            const auto text = std::vformat(layout, std::make_format_args(header, finish, first, last));
            std::vector<std::uint8_t> result(text.begin(), text.end());
            result.insert(result.end(), start.begin(), start.end());
            result.insert(result.end(), fragment.begin(), fragment.end());
            result.insert(result.end(), end.begin(), end.end());
            result.push_back(0);
            return result;
        }

        ClipboardSourceId GuidBytes(GUID const& id)
        {
            ClipboardSourceId result{};
            for (unsigned i = 0; i < 4; ++i) result[i] = static_cast<std::uint8_t>(id.Data1 >> (24 - i * 8));
            result[4] = static_cast<std::uint8_t>(id.Data2 >> 8);
            result[5] = static_cast<std::uint8_t>(id.Data2);
            result[6] = static_cast<std::uint8_t>(id.Data3 >> 8);
            result[7] = static_cast<std::uint8_t>(id.Data3);
            std::ranges::copy(id.Data4, result.begin() + 8);
            return result;
        }

        ClipboardSourceId LoadClipboardSource()
        {
            GUID fresh{};
            if (FAILED(CoCreateGuid(&fresh))) return {};
            PWSTR path{};
            if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path))) return GuidBytes(fresh);
            const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> directory(path, CoTaskMemFree);
            const auto folder = std::filesystem::path(directory.get()) / L"Osmium";
            std::filesystem::create_directories(folder);
            const auto identity = folder / L"clipboard-source.uuid";
            auto read = [&]() -> std::optional<ClipboardSourceId>
            {
                std::ifstream input(identity, std::ios::binary);
                std::string text(36, '\0');
                if (!input.read(text.data(), static_cast<std::streamsize>(text.size()))) return {};
                const auto value = L"{" + std::wstring(text.begin(), text.end()) + L"}";
                GUID guid{};
                if (FAILED(CLSIDFromString(value.c_str(), &guid))) return {};
                auto id = GuidBytes(guid);
                return std::ranges::any_of(id, [](auto byte) { return byte != 0; }) ? std::optional{id} : std::nullopt;
            };
            if (auto id = read()) return *id;
            wchar_t value[39]{};
            if (StringFromGUID2(fresh, value, 39))
            {
                const auto temporary = folder / (L"clipboard-source." + std::wstring(value + 1, 36) + L".tmp");
                auto cleanup = wil::scope_exit([&] { DeleteFileW(temporary.c_str()); });
                const std::wstring_view characters(value + 1, 36);
                const std::string text(characters.begin(), characters.end());
                std::ofstream output(temporary, std::ios::binary);
                output << text;
                output.close();
                if (output && MoveFileExW(temporary.c_str(), identity.c_str(), MOVEFILE_WRITE_THROUGH)) return GuidBytes(fresh);
                if (auto id = read()) return *id;
            }
            return GuidBytes(fresh);
        }

        struct ClipboardHistory
        {
            std::mutex Mutex;
            std::map<ClipboardSourceId, std::pair<std::uint64_t, std::uint64_t>> Latest;
        };

        ClipboardHistory& History()
        {
            static ClipboardHistory history;
            return history;
        }

        bool Supersedes(ClipboardHistory const& history, ClipboardStamp const& stamp)
        {
            const auto found = history.Latest.find(stamp.Source);
            return found != history.Latest.end() &&
                (found->second.second == stamp.CopyId || found->second >= std::pair{stamp.CopiedAt, stamp.CopyId});
        }

        void Remember(ClipboardHistory& history, ClipboardStamp const& stamp)
        {
            if (history.Latest.size() >= 256 && !history.Latest.contains(stamp.Source)) history.Latest.erase(history.Latest.begin());
            history.Latest[stamp.Source] = {stamp.CopiedAt, stamp.CopyId};
        }
    }

    std::array<std::uint8_t, ClipboardStamp::Size> ClipboardStamp::Encode() const noexcept
    {
        std::array<std::uint8_t, Size> bytes{};
        for (unsigned i = 0; i < 8; ++i)
        {
            bytes[i] = static_cast<std::uint8_t>(CopiedAt >> (i * 8));
            bytes[24 + i] = static_cast<std::uint8_t>(CopyId >> (i * 8));
        }
        std::ranges::copy(Source, bytes.begin() + 8);
        return bytes;
    }

    std::optional<ClipboardStamp> ClipboardStamp::Decode(std::span<std::uint8_t const> bytes) noexcept
    {
        if (bytes.size() < Size || bytes[7] >= 128) return {};
        ClipboardStamp stamp{};
        for (unsigned i = 0; i < 8; ++i)
        {
            stamp.CopiedAt |= static_cast<std::uint64_t>(bytes[i]) << (i * 8);
            stamp.CopyId |= static_cast<std::uint64_t>(bytes[24 + i]) << (i * 8);
        }
        std::ranges::copy(bytes.subspan(8, 16), stamp.Source.begin());
        if (std::ranges::all_of(stamp.Source, [](auto byte) { return byte == 0; })) return {};
        return stamp;
    }

    ClipboardSourceId ClipboardService::SourceIdentity() noexcept
    {
        static const auto identity = []
        {
            try { return LoadClipboardSource(); }
            catch (...) { GUID id{}; return SUCCEEDED(CoCreateGuid(&id)) ? GuidBytes(id) : ClipboardSourceId{}; }
        }();
        return identity;
    }

    ClipboardStamp ClipboardService::Stamp(std::uint32_t sequence) noexcept
    {
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        return {static_cast<std::uint64_t>(std::max<std::int64_t>(0, now)), SourceIdentity(), sequence};
    }

    bool ClipboardService::HasRemoteOrigin() noexcept { return IsClipboardFormatAvailable(OriginFormat()) != FALSE; }

    bool ClipboardService::HasRawImage() noexcept
    {
        return HasDibImage() || std::ranges::any_of(Aliases, [](auto const& a)
        {
            return a.Mime.starts_with(L"image/") &&
                (IsClipboardFormatAvailable(AliasFormat(a)) || IsClipboardFormatAvailable(RegisterClipboardFormatW(a.Mime.data())));
        });
    }

    bool ClipboardService::IsSuperseded(ClipboardStamp const& stamp)
    {
        auto& history = History();
        const std::lock_guard lock(history.Mutex);
        return Supersedes(history, stamp);
    }

    void ClipboardService::RememberRemoteCopy(ClipboardStamp const& stamp)
    {
        auto& history = History();
        const std::lock_guard lock(history.Mutex);
        if (!Supersedes(history, stamp)) Remember(history, stamp);
    }

    std::vector<std::byte> ClipboardService::ReadRaw(std::uint32_t expected, bool images, std::size_t limit, bool& oversized)
    {
        using namespace winrt::Windows::Data::Json;
        oversized = false;
        if (!OpenClipboardWithRetry(nullptr)) return {};
        auto close = wil::scope_exit([] { CloseClipboard(); });
        if (SequenceNumber() != expected || HasRemoteOrigin()) return {};
        limit = std::min(limit, ClipboardHardLimit);
        std::vector<std::pair<std::wstring, std::vector<std::uint8_t>>> formats;
        std::set<std::wstring> seen;
        std::size_t total{};
        std::vector<std::uint8_t> bitmap;
        std::wstring bitmapId;
        auto append = [&](std::wstring id, std::span<std::uint8_t const> bytes, bool required)
        {
            if (bytes.empty() || seen.contains(id)) return;
            if (formats.size() >= RawFormatLimit || bytes.size() > limit - total)
            {
                oversized |= required;
                return;
            }
            total += bytes.size();
            seen.insert(id);
            formats.emplace_back(std::move(id), std::vector(bytes.begin(), bytes.end()));
        };
        for (UINT native = EnumClipboardFormats(0); native && !oversized; native = EnumClipboardFormats(native))
        {
            auto id = NativeId(native);
            if (id.empty() || (!images && IsImage(id))) continue;
            const auto handle = GetClipboardData(native);
            if (!handle) continue;
            const auto size = GlobalSize(handle);
            if (!size) continue;
            const auto data = static_cast<std::uint8_t const*>(GlobalLock(handle));
            if (!data) continue;
            auto unlock = wil::scope_exit([&] { GlobalUnlock(handle); });
            auto bytes = std::span(data, size);
            if (native == Dib || native == DibV5)
            {
                if (size <= ClipboardHardLimit && (bitmap.empty() || native == DibV5))
                {
                    bitmap.assign(bytes.begin(), bytes.end());
                    bitmapId = id;
                }
                else if (bitmap.empty() && !seen.contains(L"image/png")) oversized = true;
                continue;
            }
            if (native == UnicodeText && size >= sizeof(wchar_t))
            {
                const auto first = reinterpret_cast<wchar_t const*>(data);
                const auto last = first + size / sizeof(wchar_t);
                const auto end = std::find(first, last, L'\0');
                if (end == last) continue;
                bytes = bytes.first(static_cast<std::size_t>(end + 1 - first) * sizeof(wchar_t));
            }
            append(id, bytes, true);
            if (oversized) break;
            if (id == L"win32:CF_UNICODETEXT" && bytes.size() >= 2 && bytes.size() % 2 == 0)
            {
                const auto first = reinterpret_cast<wchar_t const*>(data);
                const auto end = std::find(first, first + bytes.size() / 2, L'\0');
                const auto utf8 = winrt::to_string(winrt::hstring(std::wstring_view(first, end)));
                append(L"text/plain;charset=utf-8", {reinterpret_cast<std::uint8_t const*>(utf8.data()), utf8.size()}, false);
            }
            else if (id == L"win32:CF_HTML")
            {
                const std::string_view html(reinterpret_cast<char const*>(bytes.data()), bytes.size());
                const auto start = HtmlOffset(html, "StartFragment:");
                const auto end = HtmlOffset(html, "EndFragment:");
                if (start > 0 && start < end && end <= html.size()) append(L"text/html", bytes.subspan(start, end - start), false);
            }
        }
        if (oversized || SequenceNumber() != expected) return {};
        close.release();
        CloseClipboard();
        if (!bitmap.empty())
        {
            if (!std::ranges::any_of(formats, [](auto const& format) { return IsImage(format.first); }))
                if (auto png = ConvertDibToPng(bitmap); png && png->size() <= limit - total) append(L"image/png", *png, false);
            const bool haveImage = std::ranges::any_of(formats, [](auto const& format) { return IsImage(format.first); });
            append(std::move(bitmapId), bitmap, !haveImage);
        }
        if (oversized || formats.empty() || SequenceNumber() != expected) return {};
        JsonArray manifest;
        for (const auto& [id, bytes] : formats)
        {
            JsonArray item;
            item.Append(JsonValue::CreateStringValue(id));
            item.Append(JsonValue::CreateNumberValue(static_cast<double>(bytes.size())));
            manifest.Append(item);
        }
        const auto metadata = winrt::to_string(manifest.Stringify());
        if (metadata.size() > RawMetadataLimit) { oversized = true; return {}; }
        std::vector<std::uint8_t> buffer(RawHeader + metadata.size() + total);
        std::ranges::copy(Stamp(expected).Encode(), buffer.begin());
        WriteU32(buffer, ClipboardStamp::Size, static_cast<std::uint32_t>(metadata.size()));
        auto output = std::copy(metadata.begin(), metadata.end(), buffer.begin() + RawHeader);
        for (const auto& [id, bytes] : formats) output = std::ranges::copy(bytes, output).out;
        const auto bytes = std::as_bytes(std::span(buffer));
        return {bytes.begin(), bytes.end()};
    }

    ClipboardWriteResult ClipboardService::WriteRaw(std::span<std::byte const> packet, std::uint32_t expected,
        ClipboardSourceId const& peer, std::size_t limit, bool images, std::uint32_t* writtenSequence)
    {
        using enum ClipboardWriteResult;
        using namespace winrt::Windows::Data::Json;
        const auto bytes = std::span(reinterpret_cast<std::uint8_t const*>(packet.data()), packet.size());
        if (bytes.size() <= RawHeader) return Unavailable;
        const auto stamp = ClipboardStamp::Decode(bytes);
        if (!stamp || stamp->Source != peer || stamp->Source == SourceIdentity()) return Unavailable;
        const auto metadataSize = ReadU32(bytes, ClipboardStamp::Size);
        if (metadataSize == 0 || metadataSize > RawMetadataLimit || metadataSize > bytes.size() - RawHeader) return Unavailable;
        auto body = bytes.subspan(RawHeader + metadataSize);
        if (body.size() > std::min(limit, ClipboardHardLimit)) return TooLarge;
        JsonArray metadata{nullptr};
        if (!JsonArray::TryParse(winrt::to_hstring(std::string_view(
            reinterpret_cast<char const*>(bytes.data() + RawHeader), metadataSize)), metadata) ||
            metadata.Size() == 0 || metadata.Size() > RawFormatLimit) return Unavailable;
        std::map<UINT, std::vector<std::uint8_t>> nativeData;
        std::set<std::wstring> seen;
        std::span<std::uint8_t const> text, html, png;
        std::vector<std::pair<UINT, std::span<std::uint8_t const>>> aliases;
        for (const auto& value : metadata)
        {
            if (value.ValueType() != JsonValueType::Array) return Unavailable;
            const auto item = value.GetArray();
            if (item.Size() != 2 || item.GetAt(0).ValueType() != JsonValueType::String ||
                item.GetAt(1).ValueType() != JsonValueType::Number) return Unavailable;
            const auto id = std::wstring(item.GetStringAt(0));
            const auto length = item.GetNumberAt(1);
            if (!CleanIdentifier(id) || !seen.insert(id).second || !std::isfinite(length) ||
                length < 1 || length > static_cast<double>(body.size()) || std::floor(length) != length) return Unavailable;
            const auto payload = body.first(static_cast<std::size_t>(length));
            body = body.subspan(payload.size());
            if (!images && IsImage(id)) continue;
            if ((id == L"image/png" || id == L"win32:PNG") && png.empty()) png = payload;
            if ((id == L"text/plain" || id == L"text/plain;charset=utf-8") && text.empty()) text = payload;
            if ((id == L"text/html" || id == L"text/html;charset=utf-8") && html.empty()) html = payload;
            for (const auto& a : Aliases) if (id == a.Mime) aliases.emplace_back(AliasFormat(a), payload);
            const auto format = ResolveNative(id);
            if (!format) continue;
            if ((format == UnicodeText && (payload.size() < 2 || payload.size() % 2 || payload[payload.size()-2] || payload.back())) ||
                (format == Dib && payload.size() < 40) || (format == DibV5 && payload.size() < 124)) return Unavailable;
            nativeData.try_emplace(format, payload.begin(), payload.end());
        }
        if (!body.empty()) return Unavailable;
        const auto htmlFormat = RegisterClipboardFormatW(L"HTML Format");
        if (!text.empty() && !nativeData.contains(UnicodeText))
            if (auto encoded = UnicodeBytes(text); !encoded.empty()) nativeData.emplace(UnicodeText, std::move(encoded));
        if (!html.empty() && htmlFormat && !nativeData.contains(htmlFormat)) nativeData.emplace(htmlFormat, WindowsHtml(html));
        for (const auto& [format, data] : aliases) if (format) nativeData.try_emplace(format, data.begin(), data.end());
        if (!png.empty() && !nativeData.contains(Dib) && !nativeData.contains(DibV5))
            if (auto bitmap = ConvertPngToDib(png, ClipboardHardLimit); bitmap && !bitmap->empty())
                nativeData.emplace(Dib, std::move(*bitmap));
        if (nativeData.empty()) return Unavailable;
        auto& history = History();
        const std::lock_guard lock(history.Mutex);
        if (Supersedes(history, *stamp) || SequenceNumber() != expected) return Superseded;
        const auto owner = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0,
                                           HWND_MESSAGE, nullptr, nullptr, nullptr);
        if (!owner) return Unavailable;
        auto destroyOwner = wil::scope_exit([owner] { DestroyWindow(owner); });
        if (!OpenClipboardWithRetry(owner)) return Unavailable;
        auto close = wil::scope_exit([] { CloseClipboard(); });
        if (SequenceNumber() != expected) return Superseded;
        if (!EmptyClipboard()) return Unavailable;
        const auto encodedStamp = stamp->Encode();
        if (!WriteClipboardFormat(OriginFormat(), encodedStamp)) return Unavailable;
        for (const auto& [format, data] : nativeData)
            if (!WriteClipboardFormat(format, data))
            {
                EmptyClipboard();
                return Unavailable;
            }
        Remember(history, *stamp);
        if (writtenSequence) *writtenSequence = SequenceNumber();
        return Written;
    }

    std::uint32_t ClipboardService::SequenceNumber() noexcept
    {
        return GetClipboardSequenceNumber();
    }

    std::optional<std::wstring> ClipboardService::ReadText() noexcept
    {
        if (!IsClipboardFormatAvailable(UnicodeText) || !OpenClipboardWithRetry(GetActiveWindow())) return std::nullopt;
        std::optional<std::wstring> result;
        HANDLE data = GetClipboardData(UnicodeText);
        if (data)
        {
            auto const text = static_cast<wchar_t const*>(GlobalLock(data));
            if (text)
            {
                const auto count = GlobalSize(data) / sizeof(wchar_t);
                const auto end = std::find(text, text + count, L'\0');
                if (end != text + count) result.emplace(text, end);
                GlobalUnlock(data);
            }
        }
        CloseClipboard();
        return result;
    }

    bool ClipboardService::WriteText(std::wstring_view text, std::uint32_t* writtenSequence) noexcept
    {
        return WriteText(text, std::nullopt, writtenSequence);
    }

    bool ClipboardService::WriteText(std::wstring_view text, std::optional<std::uint32_t> expectedSequence,
                                     std::uint32_t* writtenSequence) noexcept
    {
        if (!OpenClipboardWithRetry(ClipboardOwner())) return false;
        bool success = false;
        HANDLE global = nullptr;
        if ((!expectedSequence || GetClipboardSequenceNumber() == *expectedSequence) && EmptyClipboard())
        {
            const auto bytes = (text.size() + 1) * sizeof(wchar_t);
            global = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
            if (global)
            {
                auto destination = static_cast<wchar_t*>(GlobalLock(global));
                if (destination)
                {
                    std::copy(text.begin(), text.end(), destination);
                    GlobalUnlock(global);
                    if (SetClipboardData(UnicodeText, global))
                    {
                        global = nullptr;
                        if (writtenSequence) *writtenSequence = GetClipboardSequenceNumber();
                        success = true;
                    }
                }
            }
        }
        if (global) GlobalFree(global);
        CloseClipboard();
        return success;
    }

    bool ClipboardService::HasDropFiles() noexcept
    {
        return IsClipboardFormatAvailable(DropFiles) != FALSE;
    }

    bool ClipboardService::HasDibImage() noexcept
    {
        return IsClipboardFormatAvailable(Dib) || IsClipboardFormatAvailable(DibV5) ||
            IsClipboardFormatAvailable(PngFormat());
    }

    std::optional<std::vector<std::filesystem::path>> ClipboardService::ReadDropFiles(std::uint32_t* sequence) noexcept
    {
        if (!HasDropFiles() || !OpenClipboardWithRetry(ClipboardOwner())) return std::nullopt;
        std::optional<std::vector<std::filesystem::path>> result;
        try
        {
            HDROP drop = static_cast<HDROP>(GetClipboardData(DropFiles));
            if (drop)
            {
                const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
                bool valid = count > 0 && count <= 4096;
                std::vector<std::filesystem::path> paths;
                if (valid) paths.reserve(count);
                for (UINT i = 0; valid && i < count; ++i)
                {
                    const UINT length = DragQueryFileW(drop, i, nullptr, 0);
                    if (!length || length > 32767)
                    {
                        valid = false; break;
                    }
                    std::wstring path(length + 1, L'\0');
                    if (DragQueryFileW(drop, i, path.data(), length + 1) != length)
                    {
                        valid = false; break;
                    }
                    path.resize(length);
                    if (std::filesystem::exists(path)) paths.emplace_back(std::move(path));
                }
                if (valid && !paths.empty()) result.emplace(std::move(paths));
            }
        }
        catch (...)
        {
            result.reset();
        }
        CloseClipboard();
        if (result && sequence) *sequence = GetClipboardSequenceNumber();
        return result;
    }

    std::optional<std::vector<std::uint8_t>> ClipboardService::ReadDib(std::size_t maxBytes) noexcept
    {
        if (!HasDibImage() || !OpenClipboardWithRetry(GetActiveWindow())) return std::nullopt;
        std::optional<std::vector<std::uint8_t>> result;
        std::vector<std::uint8_t> bytes;
        std::vector<std::uint8_t> png;
        if (CopyClipboardFormat(Dib, maxBytes, bytes) && bytes.size() >= 40) result.emplace(std::move(bytes));
        else if (CopyClipboardFormat(DibV5, maxBytes, bytes) && bytes.size() >= 40) result.emplace(std::move(bytes));
        else if (CopyClipboardFormat(PngFormat(), maxBytes, png) && png.size() >= 8)
        {
        }
        CloseClipboard();
        if (!result && !png.empty()) result = ConvertPngToDib(png, maxBytes);
        return result;
    }

    std::optional<std::vector<std::uint8_t>> ClipboardService::ConvertPngToDib(
        std::span<std::uint8_t const> pngBytes, std::size_t maxBytes) noexcept
    {
        try
        {
            if (pngBytes.size() < 8 || pngBytes.size() > std::numeric_limits<std::uint32_t>::max()) return std::nullopt;
            using namespace winrt::Windows::Graphics::Imaging;
            using namespace winrt::Windows::Storage::Streams;
            auto stream = InMemoryRandomAccessStream();
            DataWriter writer(stream.GetOutputStreamAt(0));
            writer.WriteBytes(winrt::array_view<std::uint8_t const>(pngBytes.data(), static_cast<std::uint32_t>(pngBytes.size())));
            writer.StoreAsync().get();
            writer.DetachStream();
            stream.FlushAsync().get();
            stream.Seek(0);
            auto decoder = BitmapDecoder::CreateAsync(stream).get();
            const auto width = decoder.PixelWidth();
            const auto height = decoder.PixelHeight();
            const std::uint64_t pixelBytes = static_cast<std::uint64_t>(width) * height * 4;
            if (!width || !height || pixelBytes + 40 > maxBytes || pixelBytes > std::numeric_limits<std::uint32_t>::max())
                return std::nullopt;
            auto pixels = decoder.GetPixelDataAsync(BitmapPixelFormat::Bgra8, BitmapAlphaMode::Straight,
                                                    BitmapTransform{}, ExifOrientationMode::RespectExifOrientation, ColorManagementMode::DoNotColorManage)
                .get().DetachPixelData();
            if (pixels.size() < pixelBytes) return std::nullopt;
            std::vector<std::uint8_t> dib(static_cast<std::size_t>(40 + pixelBytes));
            WriteU32(dib, 0, 40);
            WriteU32(dib, 4, width);
            WriteU32(dib, 8, height);
            WriteU16(dib, 12, 1);
            WriteU16(dib, 14, 32);
            WriteU32(dib, 16, 0);
            WriteU32(dib, 20, static_cast<std::uint32_t>(pixelBytes));
            const auto rowBytes = static_cast<std::size_t>(width) * 4;
            for (std::size_t y = 0; y < height; ++y)
                std::copy_n(pixels.begin() + (height - 1 - y) * rowBytes, rowBytes, dib.begin() + 40 + y * rowBytes);
            return dib;
        }
        catch (...)
        {
            return std::nullopt;
        }
    }

    std::optional<std::vector<std::uint8_t>> ClipboardService::ConvertDibToPng(
        std::span<std::uint8_t const> dibBytes) noexcept
    {
        try
        {
            if (dibBytes.size() < 40) return std::nullopt;
            const auto header = ReadU32(dibBytes, 0);
            if ((header != 40 && header != 52 && header != 56 && header != 108 && header != 124) || header >= dibBytes.size()) return std::nullopt;
            const auto width = static_cast<std::int32_t>(ReadU32(dibBytes, 4));
            const auto rawHeight = static_cast<std::int32_t>(ReadU32(dibBytes, 8));
            const auto height = std::llabs(static_cast<long long>(rawHeight));
            const auto depth = ReadU16(dibBytes, 14);
            const auto compression = ReadU32(dibBytes, 16);
            if (width <= 0 || height <= 0 || (depth != 1 && depth != 4 && depth != 8 && depth != 16 && depth != 24 && depth != 32) ||
                (compression != 0 && compression != 3 && compression != 6)) return std::nullopt;
            const auto palette = ReadU32(dibBytes, 32);
            if (palette > 256) return std::nullopt;
            const std::uint64_t paletteEntries = palette == 0 && depth <= 8 ? (1ull << depth) : palette;
            const std::uint64_t maskBytes = header == 40 && compression != 0 ? (compression == 6 ? 16 : 12) : 0;
            const std::uint64_t pixelOffset = header + paletteEntries * 4 + maskBytes;
            const std::uint64_t rowBytes = ((static_cast<std::uint64_t>(width) * depth + 31) / 32) * 4;
            if (pixelOffset + rowBytes * static_cast<std::uint64_t>(height) > dibBytes.size()) return std::nullopt;

            std::vector<std::uint8_t> bmp(14 + dibBytes.size());
            bmp[0] = 'B'; bmp[1] = 'M';
            WriteU32(bmp, 2, static_cast<std::uint32_t>(bmp.size()));
            WriteU32(bmp, 10, static_cast<std::uint32_t>(14 + pixelOffset));
            std::copy(dibBytes.begin(), dibBytes.end(), bmp.begin() + 14);
            using namespace winrt::Windows::Graphics::Imaging;
            using namespace winrt::Windows::Storage::Streams;
            auto input = InMemoryRandomAccessStream();
            DataWriter inputWriter(input.GetOutputStreamAt(0));
            inputWriter.WriteBytes(bmp);
            inputWriter.StoreAsync().get();
            inputWriter.DetachStream();
            input.FlushAsync().get();
            input.Seek(0);
            auto decoder = BitmapDecoder::CreateAsync(input).get();
            auto pixels = decoder.GetPixelDataAsync(BitmapPixelFormat::Bgra8, BitmapAlphaMode::Straight,
                                                    BitmapTransform{}, ExifOrientationMode::IgnoreExifOrientation, ColorManagementMode::DoNotColorManage)
                .get().DetachPixelData();
            auto output = InMemoryRandomAccessStream();
            auto encoder = BitmapEncoder::CreateAsync(BitmapEncoder::PngEncoderId(), output).get();
            encoder.SetPixelData(BitmapPixelFormat::Bgra8, BitmapAlphaMode::Straight,
                                 decoder.PixelWidth(), decoder.PixelHeight(), 96, 96, pixels);
            encoder.FlushAsync().get();
            output.Seek(0);
            const auto length = static_cast<std::uint32_t>(output.Size());
            if (length < 8) return std::nullopt;
            DataReader reader(output.GetInputStreamAt(0));
            reader.LoadAsync(length).get();
            std::vector<std::uint8_t> result(length);
            reader.ReadBytes(result);
            return result;
        }
        catch (...)
        {
            return std::nullopt;
        }
    }

    bool ClipboardService::WriteDropFiles(std::span<std::filesystem::path const> paths,
                                          std::optional<std::uint32_t> expectedSequence, std::uint32_t* writtenSequence) noexcept
    {
        if (paths.empty() || paths.size() > 4096) return false;
        try
        {
            std::wstring names;
            for (auto const& path : paths)
            {
                if (!std::filesystem::exists(path)) continue;
                names.append(std::filesystem::absolute(path).native());
                names.push_back(L'\0');
            }
            if (names.empty()) return false;
            names.push_back(L'\0');
            const auto headerBytes = sizeof(DROPFILES);
            const auto totalBytes = headerBytes + (names.size() * sizeof(wchar_t));
            if (!OpenClipboardWithRetry(ClipboardOwner())) return false;
            bool success = false;
            HGLOBAL global = nullptr;
            if ((!expectedSequence || GetClipboardSequenceNumber() == *expectedSequence) && EmptyClipboard())
            {
                global = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, totalBytes);
                if (global)
                {
                    auto drop = static_cast<DROPFILES*>(GlobalLock(global));
                    if (drop)
                    {
                        drop->pFiles = sizeof(DROPFILES);
                        drop->fWide = TRUE;
                        auto destination = reinterpret_cast<wchar_t*>(reinterpret_cast<std::byte*>(drop) + headerBytes);
                        std::copy(names.begin(), names.end(), destination);
                        GlobalUnlock(global);
                        if (SetClipboardData(DropFiles, global))
                        {
                            global = nullptr;
                            const auto effectFormat = PreferredDropEffectFormat();
                            HGLOBAL effect = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD));
                            if (effect)
                            {
                                if (auto value = static_cast<DWORD*>(GlobalLock(effect)))
                                {
                                    *value = DROPEFFECT_COPY;
                                    GlobalUnlock(effect);
                                    if (!SetClipboardData(effectFormat, effect)) GlobalFree(effect);
                                }
                                else GlobalFree(effect);
                            }
                            if (writtenSequence) *writtenSequence = GetClipboardSequenceNumber();
                            success = true;
                        }
                    }
                }
            }
            if (global) GlobalFree(global);
            CloseClipboard();
            return success;
        }
        catch (...)
        {
            CloseClipboard(); return false;
        }
    }

    std::optional<std::uint32_t> ClipboardService::SetFileOffer(std::uint32_t expectedSequence) noexcept
    {
        const UINT format = FileOfferFormat();
        if (!format || !OpenClipboardWithRetry(ClipboardOwner())) return std::nullopt;

        HGLOBAL global = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, 1);
        if (!global)
        {
            CloseClipboard();
            return std::nullopt;
        }
        auto data = static_cast<std::uint8_t*>(GlobalLock(global));
        if (!data)
        {
            GlobalFree(global);
            CloseClipboard();
            return std::nullopt;
        }
        *data = 1;
        GlobalUnlock(global);

        std::optional<std::uint32_t> sequence;
        if (GetClipboardSequenceNumber() == expectedSequence && EmptyClipboard() && SetClipboardData(format, global))
        {
            global = nullptr;
            sequence = GetClipboardSequenceNumber();
        }
        if (global) GlobalFree(global);
        CloseClipboard();
        return sequence;
    }

    bool ClipboardService::IsCurrentFileOffer(std::uint32_t sequence) noexcept
    {
        const UINT format = FileOfferFormat();
        return format && GetClipboardSequenceNumber() == sequence && IsClipboardFormatAvailable(format) != FALSE;
    }

    void ClipboardService::ClearFileOffer(std::uint32_t sequence, std::uint32_t* writtenSequence) noexcept
    {
        const UINT format = FileOfferFormat();
        if (!format || !OpenClipboardWithRetry(ClipboardOwner())) return;
        if (GetClipboardSequenceNumber() == sequence && IsClipboardFormatAvailable(format) && EmptyClipboard() && writtenSequence)
            *writtenSequence = GetClipboardSequenceNumber();
        CloseClipboard();
    }

    bool ClipboardService::WriteDib(std::span<std::uint8_t const> dibBytes, std::uint32_t* writtenSequence) noexcept
    {
        return WriteDib(dibBytes, std::nullopt, writtenSequence);
    }

    bool ClipboardService::WriteDib(std::span<std::uint8_t const> dibBytes,
                                    std::optional<std::uint32_t> expectedSequence, std::uint32_t* writtenSequence) noexcept
    {
        if (dibBytes.size() < 40 || dibBytes.size() > 64 * 1024 * 1024) return false;
        const auto png = ConvertDibToPng(dibBytes);
        if (!OpenClipboardWithRetry(ClipboardOwner())) return false;
        bool success = false;
        HGLOBAL global = nullptr;
        if ((!expectedSequence || GetClipboardSequenceNumber() == *expectedSequence) && EmptyClipboard())
        {
            global = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, dibBytes.size());
            if (global)
            {
                if (auto destination = static_cast<std::uint8_t*>(GlobalLock(global)))
                {
                    std::copy(dibBytes.begin(), dibBytes.end(), destination);
                    GlobalUnlock(global);
                    const auto headerSize = ReadU32(dibBytes, 0);
                    if (SetClipboardData(headerSize == 124 ? DibV5 : Dib, global))
                    {
                        global = nullptr;
                        if (png) WriteClipboardFormat(PngFormat(), *png);
                        if (writtenSequence) *writtenSequence = GetClipboardSequenceNumber();
                        success = true;
                    }
                }
            }
        }
        if (global) GlobalFree(global);
        CloseClipboard();
        return success;
    }

    std::filesystem::path ClipboardService::StagingRootDirectory()
    {
        return std::filesystem::temp_directory_path() / L"Osmium" / L"clipboard-staging";
    }

    bool ClipboardService::IsInsideStagingDirectory(std::filesystem::path const& path) noexcept
    {
        try
        {
            auto candidate = std::filesystem::weakly_canonical(path);
            auto root = std::filesystem::weakly_canonical(StagingRootDirectory());
            auto relative = candidate.lexically_relative(root);
            return !relative.empty() && *relative.begin() != L"..";
        }
        catch (...)
        {
            return false;
        }
    }

    void ClipboardService::CleanupOldStagingDirectories(std::chrono::hours maxAge) noexcept
    {
        try
        {
            const auto root = StagingRootDirectory();
            if (!std::filesystem::is_directory(root)) return;
            const auto cutoff = std::filesystem::file_time_type::clock::now() - maxAge;
            for (auto const& item : std::filesystem::directory_iterator(root))
                if (item.is_directory() && item.last_write_time() < cutoff)
                {
                    std::error_code ignored;
                    std::filesystem::remove_all(item.path(), ignored);
                }
        }
        catch (...)
        {
        }
    }
}
