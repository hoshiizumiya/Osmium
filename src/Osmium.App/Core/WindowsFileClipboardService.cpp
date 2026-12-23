module;
#include <windows.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wil/resource.h>

#undef GetObject

module Osmium.Core.WindowsFileClipboardService;

import std;
import winrt_base;
import winrt.Windows.Data.Json;
import Osmium.Core.AuxTransferChannel;
import Osmium.Core.AuxTransferTypes;
import Osmium.Core.ClipboardService;
import Osmium.Core.FileWorkspacePaths;

namespace Osmium::Core
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        constexpr auto PasteExpiry = std::chrono::minutes(2);
        constexpr std::uint32_t MaxRange = 256 * 1024;
        constexpr std::size_t MaxEntries = 10000;
        constexpr std::size_t MaxManifest = 4 * 1024 * 1024;
        constexpr std::size_t HeaderSize = 9;

        template<typename T>
        T ReadWire(std::span<std::byte const> bytes, std::size_t position)
        {
            T result{};
            for (std::size_t i = 0; i < sizeof(T); ++i)
                result |= static_cast<T>(std::to_integer<std::uint8_t>(bytes[position + i])) << (8 * i);
            return result;
        }

        template<typename T>
        void WriteWire(std::span<std::byte> bytes, std::size_t position, T value)
        {
            for (std::size_t i = 0; i < sizeof(T); ++i) bytes[position + i] = static_cast<std::byte>(value >> (8 * i));
        }

        std::vector<std::byte> Frame(FileMessage kind, std::uint32_t revision, std::uint32_t id = 0,
                                    std::size_t extra = 0)
        {
            std::vector<std::byte> bytes(HeaderSize + extra);
            bytes[0] = static_cast<std::byte>(kind);
            WriteWire(bytes, 1, revision);
            WriteWire(bytes, 5, id);
            return bytes;
        }

        std::uint32_t NextId(std::uint32_t& value)
        {
            if (++value == 0) ++value;
            return value;
        }

        template<class T>
        std::uint32_t UniqueId(std::uint32_t& previous, T const& used)
        {
            auto value = NextId(previous);
            while (used.contains(value)) value = NextId(previous);
            return value;
        }

        bool InteractiveClipboard() noexcept
        {
            DWORD session{};
            return ProcessIdToSessionId(GetCurrentProcessId(), &session) && session != 0;
        }

        bool ClipboardWindowHasFocus(HWND window)
        {
            return window && window == GetAncestor(GetForegroundWindow(), GA_ROOTOWNER);
        }

        struct FileEntry
        {
            std::wstring Relative;
            std::uint64_t Size{};
            bool Directory{};
            std::shared_ptr<wil::unique_hfile> Handle;
            FILETIME Written{};
        };

        struct FileSelection
        {
            std::uint32_t Revision{};
            std::uint32_t ClipboardSequence{};
            ClipboardStamp Stamp;
            std::vector<FileEntry> Entries;
            std::vector<std::wstring> Roots;
            std::uint64_t Bytes{};
        };

        struct IgnoreCase
        {
            bool operator()(std::wstring_view a, std::wstring_view b) const
            {
                return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_LESS_THAN;
            }
        };

        std::wstring Summary(FileSelection const& files)
        {
            if (files.Roots.empty()) return {};
            return files.Roots.size() == 1 ? files.Roots.front() :
                files.Roots.front() + L" (+" + std::to_wstring(files.Roots.size() - 1) + L")";
        }

        void ScanSource(FileSelection& selection, std::set<std::wstring, IgnoreCase>& paths,
                        std::filesystem::path const& path, std::wstring relative, unsigned depth,
                        std::function<bool()> const& current)
        {
            if (!current() || selection.Entries.size() >= MaxEntries || depth > 32 || relative.size() >= MAX_PATH ||
                !IsPortableWorkspaceName(path.filename().native()) || !paths.insert(relative).second)
                throw std::runtime_error("Clipboard file selection changed or exceeds its limits");
            const auto attributes = GetFileAttributesW(path.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)))
                throw std::runtime_error("Unsupported clipboard file");
            const bool directory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            FileEntry entry{std::move(relative), 0, directory};
            if (!directory)
            {
                auto handle = std::make_shared<wil::unique_hfile>(CreateFileW(path.c_str(), GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OVERLAPPED, nullptr));
                BY_HANDLE_FILE_INFORMATION info{};
                if (!*handle || !GetFileInformationByHandle(handle->get(), &info) ||
                    (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)))
                    throw std::runtime_error("Could not pin clipboard source file");
                entry.Size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
                if (entry.Size > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) - selection.Bytes)
                    throw std::runtime_error("Clipboard file size overflow");
                entry.Handle = std::move(handle);
                entry.Written = info.ftLastWriteTime;
                selection.Bytes += entry.Size;
            }
            const auto prefix = entry.Relative;
            selection.Entries.push_back(std::move(entry));
            if (directory)
                for (const auto& child : std::filesystem::directory_iterator(path))
                    ScanSource(selection, paths, child.path(), prefix + L"/" + child.path().filename().native(), depth + 1, current);
        }

        std::string EncodeManifest(FileSelection const& files)
        {
            using namespace winrt::Windows::Data::Json;
            JsonArray entries;
            for (const auto& file : files.Entries)
            {
                JsonObject item;
                item.Insert(L"rel", JsonValue::CreateStringValue(file.Relative));
                item.Insert(L"size", JsonValue::CreateNumberValue(static_cast<double>(file.Size)));
                item.Insert(L"dir", JsonValue::CreateBooleanValue(file.Directory));
                entries.Append(item);
            }
            JsonArray roots;
            for (auto const& root : files.Roots) roots.Append(JsonValue::CreateStringValue(root));
            JsonObject manifest;
            manifest.Insert(L"roots", roots);
            manifest.Insert(L"items", entries);
            return winrt::to_string(manifest.Stringify());
        }

        std::shared_ptr<FileSelection> DecodeManifest(std::span<std::byte const> bytes)
        {
            using namespace winrt::Windows::Data::Json;
            if (bytes.empty() || bytes.size() > MaxManifest) return {};
            JsonObject manifest{nullptr};
            if (!JsonObject::TryParse(winrt::to_hstring(std::string_view(
                reinterpret_cast<char const*>(bytes.data()), bytes.size())), manifest)) return {};
            const auto roots = manifest.GetNamedArray(L"roots", nullptr);
            const auto entries = manifest.GetNamedArray(L"items", nullptr);
            if (!roots || !entries || !roots.Size() || !entries.Size() ||
                roots.Size() > MaxEntries || entries.Size() > MaxEntries) return {};
            auto result = std::make_shared<FileSelection>();
            std::map<std::wstring, bool, IgnoreCase> seen;
            std::set<std::wstring, IgnoreCase> top;
            for (auto const& root : roots)
            {
                if (root.ValueType() != JsonValueType::String) return {};
                auto name = std::wstring(root.GetString());
                if (!IsPortableWorkspaceName(name) || !top.insert(name).second) return {};
                result->Roots.push_back(std::move(name));
            }
            for (const auto& value : entries)
            {
                if (value.ValueType() != JsonValueType::Object) return {};
                const auto entry = value.GetObject();
                auto name = std::wstring(entry.GetNamedString(L"rel", L""));
                const auto size = entry.GetNamedNumber(L"size", -1);
                const auto kind = entry.GetNamedValue(L"dir", nullptr);
                if (!kind || kind.ValueType() != JsonValueType::Boolean || name.empty() || name.size() >= MAX_PATH ||
                    !std::isfinite(size) || size < 0 || size > 9007199254740991.0 || std::floor(size) != size) return {};
                const bool directory = kind.GetBoolean();
                if ((directory && size != 0) || !seen.try_emplace(name, directory).second ||
                    static_cast<std::uint64_t>(size) > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) - result->Bytes) return {};
                if (SplitWorkspacePath(name).size() > 33) return {};
                result->Bytes += static_cast<std::uint64_t>(size);
                result->Entries.push_back({std::move(name), static_cast<std::uint64_t>(size), directory});
            }
            for (const auto& [path, directory] : seen)
            {
                const auto split = path.find_last_of(L'/');
                if (split == std::wstring::npos)
                {
                    if (!top.erase(path)) return {};
                }
                else
                {
                    const auto parent = seen.find(path.substr(0, split));
                    if (parent == seen.end() || !parent->second) return {};
                }
            }
            return top.empty() ? result : nullptr;
        }

        bool ReadPinned(FileEntry const& file, std::uint64_t offset, std::span<std::byte> output)
        {
            if (!file.Handle || offset > file.Size || output.size() > file.Size - offset) return false;
            auto unchanged = [&]
            {
                BY_HANDLE_FILE_INFORMATION info{};
                return GetFileInformationByHandle(file.Handle->get(), &info) &&
                    ((static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow) == file.Size &&
                    CompareFileTime(&info.ftLastWriteTime, &file.Written) == 0;
            };
            if (!unchanged()) return false;
            wil::unique_handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            if (!event) return false;
            OVERLAPPED read{};
            read.Offset = static_cast<DWORD>(offset);
            read.OffsetHigh = static_cast<DWORD>(offset >> 32);
            read.hEvent = event.get();
            DWORD count{};
            const auto handle = file.Handle->get();
            if (!ReadFile(handle, output.data(), static_cast<DWORD>(output.size()), nullptr, &read) &&
                GetLastError() != ERROR_IO_PENDING) return false;
            if (!GetOverlappedResultEx(handle, &read, &count, 10000, FALSE))
            {
                CancelIoEx(handle, &read);
                GetOverlappedResult(handle, &read, &count, TRUE);
                return false;
            }
            return count == output.size() && unchanged();
        }

        class OleClipboardThread final
        {
            static constexpr UINT Wake = WM_APP + 37;
            std::mutex mutex_;
            std::deque<std::function<void()>> work_;
            std::jthread thread_;
            DWORD id_{};

        public:
            OleClipboardThread()
            {
                std::promise<DWORD> ready;
                auto id = ready.get_future();
                thread_ = std::jthread([this, ready = std::move(ready)]() mutable
                {
                    const auto result = OleInitialize(nullptr);
                    if (FAILED(result)) { ready.set_value(0); return; }
                    MSG message{};
                    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
                    ready.set_value(GetCurrentThreadId());
                    while (GetMessageW(&message, nullptr, 0, 0) > 0)
                    {
                        if (message.message == Wake)
                        {
                            std::deque<std::function<void()>> pending;
                            { const std::lock_guard lock(mutex_); pending.swap(work_); }
                            for (const auto& work : pending) try { work(); } catch (...) {}
                        }
                        else DispatchMessageW(&message);
                    }
                    OleUninitialize();
                });
                id_ = id.get();
            }

            ~OleClipboardThread()
            {
                if (id_) PostThreadMessageW(id_, WM_QUIT, 0, 0);
                if (thread_.joinable()) thread_.join();
            }

            bool Post(std::function<void()> work)
            {
                const std::lock_guard lock(mutex_);
                if (!id_) return false;
                work_.push_back(std::move(work));
                if (PostThreadMessageW(id_, Wake, 0, 0)) return true;
                work_.pop_back();
                return false;
            }

            bool Invoke(std::function<bool()> work)
            {
                if (id_ == GetCurrentThreadId()) return work();
                auto done = std::make_shared<std::promise<bool>>();
                auto future = done->get_future();
                auto expired = std::make_shared<std::atomic_bool>(false);
                if (!Post([done, expired, work = std::move(work)]
                {
                    bool result{};
                    try { if (!expired->load()) result = work(); } catch (...) {}
                    done->set_value(result);
                })) return false;
                if (future.wait_for(std::chrono::seconds(4)) != std::future_status::ready)
                {
                    expired->store(true);
                    return false;
                }
                return future.get();
            }

            static OleClipboardThread& Instance()
            {
                static OleClipboardThread thread;
                return thread;
            }
        };

        using ReadRange = std::function<bool(std::uint32_t, std::uint64_t, std::span<std::byte>)>;

        struct StreamLifetime
        {
            std::function<void()> Released;
            ~StreamLifetime() { if (Released) Released(); }
        };

        class ClipboardStream final : public IStream
        {
            std::atomic<ULONG> refs_{1};
            std::shared_ptr<FileSelection const> files_;
            std::uint32_t index_;
            std::uint64_t offset_{};
            ReadRange read_;
            std::shared_ptr<StreamLifetime> lifetime_;

        public:
            ClipboardStream(std::shared_ptr<FileSelection const> files, std::uint32_t index, ReadRange read,
                            std::shared_ptr<StreamLifetime> lifetime, std::uint64_t offset = 0)
                : files_(std::move(files)), index_(index), offset_(offset), read_(std::move(read)),
                  lifetime_(std::move(lifetime)) {}

            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) noexcept override
            {
                if (!out) return E_POINTER;
                *out = nullptr;
                if (iid != IID_IUnknown && iid != IID_IStream && iid != IID_ISequentialStream) return E_NOINTERFACE;
                *out = static_cast<IStream*>(this);
                AddRef();
                return S_OK;
            }
            ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++refs_; }
            ULONG STDMETHODCALLTYPE Release() noexcept override
            {
                const auto count = --refs_;
                if (!count) delete this;
                return count;
            }

            HRESULT STDMETHODCALLTYPE Read(void* data, ULONG count, ULONG* transferred) noexcept override
            {
                if (transferred) *transferred = 0;
                if (!data && count) return STG_E_INVALIDPOINTER;
                const auto size = files_->Entries[index_].Size;
                const auto available = offset_ < size ? size - offset_ : 0;
                const auto desired = static_cast<ULONG>(std::min<std::uint64_t>(count, available));
                ULONG done{};
                try
                {
                    while (done < desired)
                    {
                        const auto length = std::min<ULONG>(desired - done, MaxRange);
                        const auto output = std::span(static_cast<std::byte*>(data) + done, length);
                        if (!read_(index_, offset_, output)) return STG_E_READFAULT;
                        offset_ += length;
                        done += length;
                        if (transferred) *transferred = done;
                    }
                }
                catch (...) { return STG_E_READFAULT; }
                return done == count ? S_OK : S_FALSE;
            }

            HRESULT STDMETHODCALLTYPE Write(void const*, ULONG, ULONG*) noexcept override { return STG_E_ACCESSDENIED; }
            HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) noexcept override { return STG_E_ACCESSDENIED; }

            HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* next) noexcept override
            {
                std::uint64_t base{};
                switch (origin)
                {
                case STREAM_SEEK_SET: break;
                case STREAM_SEEK_CUR: base = offset_; break;
                case STREAM_SEEK_END: base = files_->Entries[index_].Size; break;
                default: return STG_E_INVALIDFUNCTION;
                }
                if (move.QuadPart < 0)
                {
                    const auto distance = static_cast<std::uint64_t>(-(move.QuadPart + 1)) + 1;
                    if (distance > base) return STG_E_INVALIDFUNCTION;
                    offset_ = base - distance;
                }
                else
                {
                    const auto distance = static_cast<std::uint64_t>(move.QuadPart);
                    if (distance > std::numeric_limits<std::int64_t>::max() - base) return STG_E_INVALIDFUNCTION;
                    offset_ = base + distance;
                }
                if (next) next->QuadPart = offset_;
                return S_OK;
            }

            HRESULT STDMETHODCALLTYPE CopyTo(IStream* target, ULARGE_INTEGER bytes, ULARGE_INTEGER* read,
                                             ULARGE_INTEGER* written) noexcept override
            {
                if (!target) return STG_E_INVALIDPOINTER;
                if (read) read->QuadPart = 0;
                if (written) written->QuadPart = 0;
                std::array<std::byte, 64 * 1024> buffer{};
                while (bytes.QuadPart)
                {
                    const auto count = static_cast<ULONG>(std::min<std::uint64_t>(buffer.size(), bytes.QuadPart));
                    ULONG got{}, sent{};
                    const auto result = Read(buffer.data(), count, &got);
                    if (read) read->QuadPart += got;
                    if (FAILED(result) || !got) return result;
                    const auto write = target->Write(buffer.data(), got, &sent);
                    if (written) written->QuadPart += sent;
                    if (FAILED(write)) return write;
                    if (sent != got) return STG_E_WRITEFAULT;
                    bytes.QuadPart -= got;
                    if (result == S_FALSE) return S_FALSE;
                }
                return S_OK;
            }

            HRESULT STDMETHODCALLTYPE Commit(DWORD) noexcept override { return S_OK; }
            HRESULT STDMETHODCALLTYPE Revert() noexcept override { return STG_E_INVALIDFUNCTION; }
            HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) noexcept override { return STG_E_INVALIDFUNCTION; }
            HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) noexcept override { return STG_E_INVALIDFUNCTION; }

            HRESULT STDMETHODCALLTYPE Stat(STATSTG* stat, DWORD flags) noexcept override
            {
                if (!stat) return STG_E_INVALIDPOINTER;
                *stat = {};
                stat->type = STGTY_STREAM;
                const auto& file = files_->Entries[index_];
                stat->cbSize.QuadPart = file.Size;
                stat->grfMode = STGM_READ;
                if (!(flags & STATFLAG_NONAME))
                {
                    const auto bytes = (file.Relative.size() + 1) * sizeof(wchar_t);
                    stat->pwcsName = static_cast<wchar_t*>(CoTaskMemAlloc(bytes));
                    if (!stat->pwcsName) return E_OUTOFMEMORY;
                    std::memcpy(stat->pwcsName, file.Relative.c_str(), bytes);
                }
                return S_OK;
            }

            HRESULT STDMETHODCALLTYPE Clone(IStream** out) noexcept override
            {
                if (!out) return E_POINTER;
                *out = nullptr;
                try { *out = new ClipboardStream(files_, index_, read_, lifetime_, offset_); }
                catch (...) { return E_OUTOFMEMORY; }
                return S_OK;
            }
        };

        class VirtualClipboard final : public IDataObject, public IDataObjectAsyncCapability
        {
            std::atomic<ULONG> refs_{1};
            std::shared_ptr<FileSelection const> files_;
            std::function<ReadRange()> begin_;
            std::function<void(std::optional<bool>)> end_;
            ReadRange read_;
            unsigned streams_{};
            BOOL asynchronous_{TRUE};
            BOOL inOperation_{FALSE};

            void StreamReleased() noexcept
            {
                if (--streams_ != 0 || inOperation_ || !read_) return;
                try { end_(std::nullopt); } catch (...) {}
                read_ = {};
            }

            static CLIPFORMAT Descriptors() { return static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW)); }
            static CLIPFORMAT Contents() { return static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILECONTENTS)); }
            static CLIPFORMAT Origin() { return static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"Osmium Remote Clipboard")); }
            static CLIPFORMAT DropEffect() { return static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT)); }

            static HRESULT Global(STGMEDIUM* medium, std::size_t size, auto const& fill)
            {
                auto handle = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, size);
                if (!handle) return E_OUTOFMEMORY;
                auto memory = GlobalLock(handle);
                if (!memory) { GlobalFree(handle); return E_OUTOFMEMORY; }
                fill(memory);
                GlobalUnlock(handle);
                medium->tymed = TYMED_HGLOBAL;
                medium->hGlobal = handle;
                return S_OK;
            }

        public:
            VirtualClipboard(std::shared_ptr<FileSelection const> files, std::function<ReadRange()> begin,
                             std::function<void(std::optional<bool>)> end)
                : files_(std::move(files)), begin_(std::move(begin)), end_(std::move(end)) {}

            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) noexcept override
            {
                if (!out) return E_POINTER;
                *out = nullptr;
                if (iid == IID_IUnknown || iid == IID_IDataObject) *out = static_cast<IDataObject*>(this);
                else if (iid == __uuidof(IDataObjectAsyncCapability)) *out = static_cast<IDataObjectAsyncCapability*>(this);
                else return E_NOINTERFACE;
                AddRef();
                return S_OK;
            }
            ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++refs_; }
            ULONG STDMETHODCALLTYPE Release() noexcept override
            {
                const auto count = --refs_;
                if (!count) delete this;
                return count;
            }

            HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) noexcept override
            {
                if (!format) return E_POINTER;
                if (!(format->dwAspect & DVASPECT_CONTENT)) return DV_E_DVASPECT;
                if (format->cfFormat == Contents())
                {
                    if (!(format->tymed & TYMED_ISTREAM)) return DV_E_TYMED;
                    const auto index = format->lindex;
                    if (index < 0 || static_cast<std::size_t>(index) >= files_->Entries.size() || files_->Entries[index].Directory)
                        return DV_E_LINDEX;
                    return S_OK;
                }
                if (format->cfFormat == Descriptors() || format->cfFormat == Origin() || format->cfFormat == DropEffect())
                    return format->tymed & TYMED_HGLOBAL ? S_OK : DV_E_TYMED;
                return DV_E_FORMATETC;
            }

            HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) noexcept override
            {
                if (!medium) return E_POINTER;
                *medium = {};
                const auto available = QueryGetData(format);
                if (FAILED(available)) return available;
                try
                {
                    if (format->cfFormat == Contents())
                    {
                        // Shell can request a stream for inspection without pasting. Its first Read opens the lease.
                        if (!read_) read_ = begin_();
                        if (!read_) return STG_E_READFAULT;
                        auto lifetime = std::make_shared<StreamLifetime>();
                        winrt::com_ptr<IDataObject> keepAlive;
                        keepAlive.copy_from(static_cast<IDataObject*>(this));
                        lifetime->Released = [this, keepAlive = std::move(keepAlive)] { StreamReleased(); };
                        ++streams_;
                        medium->pstm = new ClipboardStream(files_, static_cast<std::uint32_t>(format->lindex), read_,
                            std::move(lifetime));
                        medium->tymed = TYMED_ISTREAM;
                        return S_OK;
                    }
                    if (format->cfFormat == Origin())
                    {
                        const auto stamp = files_->Stamp.Encode();
                        return Global(medium, stamp.size(), [&](void* bytes) { std::memcpy(bytes, stamp.data(), stamp.size()); });
                    }
                    if (format->cfFormat == DropEffect())
                        return Global(medium, sizeof(DWORD), [](void* bytes) { *static_cast<DWORD*>(bytes) = DROPEFFECT_COPY; });
                    return Global(medium, offsetof(FILEGROUPDESCRIPTORW, fgd) + files_->Entries.size() * sizeof(FILEDESCRIPTORW),
                                  [&](void* bytes)
                    {
                        auto group = static_cast<FILEGROUPDESCRIPTORW*>(bytes);
                        group->cItems = static_cast<UINT>(files_->Entries.size());
                        auto descriptors = reinterpret_cast<FILEDESCRIPTORW*>(
                            static_cast<std::byte*>(bytes) + offsetof(FILEGROUPDESCRIPTORW, fgd));
                        for (std::size_t i = 0; i < files_->Entries.size(); ++i)
                        {
                            const auto& file = files_->Entries[i];
                            auto& descriptor = descriptors[i];
                            descriptor.dwFlags = FD_ATTRIBUTES | FD_PROGRESSUI | (file.Directory ? 0 : FD_FILESIZE);
                            descriptor.dwFileAttributes = file.Directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
                            descriptor.nFileSizeHigh = static_cast<DWORD>(file.Size >> 32);
                            descriptor.nFileSizeLow = static_cast<DWORD>(file.Size);
                            std::ranges::copy(file.Relative, descriptor.cFileName);
                            std::ranges::replace(descriptor.cFileName, L'/', L'\\');
                        }
                    });
                }
                catch (...) { return E_OUTOFMEMORY; }
            }

            HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) noexcept override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* output) noexcept override
            {
                if (output) output->ptd = nullptr;
                return DATA_S_SAMEFORMATETC;
            }
            HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) noexcept override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** out) noexcept override
            {
                if (!out) return E_POINTER;
                *out = nullptr;
                if (direction != DATADIR_GET) return E_NOTIMPL;
                const std::array formats{
                    FORMATETC{Descriptors(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
                    FORMATETC{Contents(), nullptr, DVASPECT_CONTENT, -1, TYMED_ISTREAM},
                    FORMATETC{Origin(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
                    FORMATETC{DropEffect(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}
                };
                return SHCreateStdEnumFmtEtc(static_cast<UINT>(formats.size()), formats.data(), out);
            }
            HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) noexcept override { return OLE_E_ADVISENOTSUPPORTED; }
            HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) noexcept override { return OLE_E_ADVISENOTSUPPORTED; }
            HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) noexcept override { return OLE_E_ADVISENOTSUPPORTED; }
            HRESULT STDMETHODCALLTYPE SetAsyncMode(BOOL value) noexcept override { asynchronous_ = value; return S_OK; }
            HRESULT STDMETHODCALLTYPE GetAsyncMode(BOOL* out) noexcept override { if (!out) return E_POINTER; *out = asynchronous_; return S_OK; }
            HRESULT STDMETHODCALLTYPE StartOperation(IBindCtx*) noexcept override { inOperation_ = TRUE; return S_OK; }
            HRESULT STDMETHODCALLTYPE InOperation(BOOL* out) noexcept override { if (!out) return E_POINTER; *out = inOperation_; return S_OK; }
            HRESULT STDMETHODCALLTYPE EndOperation(HRESULT result, IBindCtx*, DWORD) noexcept override
            {
                inOperation_ = FALSE;
                try { end_(SUCCEEDED(result)); } catch (...) {}
                read_ = {};
                return S_OK;
            }
        };
    }


    struct WindowsFileClipboardService::Impl final : std::enable_shared_from_this<Impl>
    {
        struct Coverage
        {
            std::map<std::pair<std::uint32_t, std::uint64_t>, std::uint64_t> Intervals;
            std::uint64_t Bytes{};

            void Add(std::uint32_t index, std::uint64_t first, std::size_t length)
            {
                auto last = first + length;
                auto position = Intervals.lower_bound({index, first});
                if (position != Intervals.begin())
                {
                    const auto before = std::prev(position);
                    if (before->first.first == index && before->second >= first) position = before;
                }
                if (Intervals.size() >= MaxEntries + 512 &&
                    (position == Intervals.end() || position->first.first != index || position->first.second > last)) return;
                while (position != Intervals.end() && position->first.first == index && position->first.second <= last)
                {
                    first = std::min(first, position->first.second);
                    last = std::max(last, position->second);
                    Bytes -= position->second - position->first.second;
                    position = Intervals.erase(position);
                }
                Bytes += last - first;
                Intervals.emplace(std::pair{index, first}, last);
            }
        };

        struct Paste
        {
            std::shared_ptr<FileSelection const> Files;
            std::uint32_t Id{};
            Clock::time_point LastUse{Clock::now()};
            Coverage Progress;
            // One range per active paste, shared by all streams and their clones.
            std::uint32_t CachedEntry{};
            std::uint64_t CachedOffset{};
            std::vector<std::byte> Cache;
            unsigned PendingRanges{};
            bool Closed{};
        };

        struct Range
        {
            std::uint32_t Revision{}, PasteId{}, Length{};
            wil::unique_handle Ready{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
            std::vector<std::byte> Data;
        };

        struct ReadJob
        {
            std::shared_ptr<Paste> Source;
            std::uint32_t Request{}, Entry{};
            std::uint64_t Offset{};
            std::uint32_t Size{};
        };

        struct Lease
        {
            std::weak_ptr<Impl> Owner;
            std::shared_ptr<FileSelection const> Files;
            std::shared_ptr<Paste> Target;
            ~Lease() { Close(false); }
            void Close(std::optional<bool> success)
            {
                if (const auto owner = Owner.lock(); owner && Target)
                {
                    if (owner->PublishedLease.get() == this)
                    {
                        // Synchronous consumers can release one complete file before
                        // requesting the next. Keep the batch briefly across that gap.
                        const auto& progress = Target->Progress;
                        const auto index = Target->CachedEntry;
                        const auto range = progress.Intervals.find({index, 0});
                        if (!success && progress.Bytes < Files->Bytes && range != progress.Intervals.end() &&
                            range->second == Files->Entries[index].Size)
                        {
                            owner->ReleaseAt = Clock::now() + std::chrono::seconds(5);
                            return;
                        }
                        owner->ReleaseAt = Clock::time_point::max();
                    }
                    owner->FinishTarget(Target, success);
                }
                Target.reset();
            }
        };

        Impl(std::weak_ptr<AuxTransferChannel> channel, bool isController, bool outgoingAllowed, bool images)
            : Channel(std::move(channel)), IsController(isController), OutgoingAllowed(outgoingAllowed), Images(images),
              InitialSequence(ClipboardService::SequenceNumber()), LastKnownSequence(InitialSequence)
        {
        }

        std::weak_ptr<AuxTransferChannel> Channel;
        const bool IsController, OutgoingAllowed;
        std::atomic_bool Images;
        std::atomic_bool HasVirtualOffer{};
        std::atomic<Clock::time_point> ReleaseAt{Clock::time_point::max()};
        std::mutex Mutex;
        std::condition_variable_any Changed;
        const std::uint32_t InitialSequence;
        std::uint32_t LastKnownSequence{};
        std::uint32_t Revision{}, LatestRemoteRevision{}, NextRequest{}, NextPaste{};
        std::optional<std::uint32_t> LastWrite;
        HWND Window{};
        bool Scheduled{}, Stopped{}, RetireSelection{};
        std::stop_source Cancellation;
        std::jthread Worker;
        std::deque<ReadJob> Jobs;
        std::shared_ptr<FileSelection const> Selection;
        bool SelectionOpened{};
        // Worker only. A withdrawal must settle before the peer snapshots its clipboard for the next offer.
        std::uint32_t LastSentSequence{}, OutgoingRaw{};
        std::uint32_t PendingPublication{}, RetriedSequence{};
        std::map<std::uint32_t, std::shared_ptr<Paste>> Sources, Targets;
        std::map<std::uint32_t, std::shared_ptr<Range>> Ranges;
        // Only accessed on the OLE apartment.
        winrt::com_ptr<IDataObject> Published;
        std::shared_ptr<FileSelection const> PublishedFiles;
        std::shared_ptr<Lease> PublishedLease;
        std::optional<std::pair<std::uint32_t, std::uint64_t>> SuspendedCopy;

        void Start()
        {
            const auto aux = Channel.lock();
            if (!aux || !InteractiveClipboard()) return;
            aux->SetRawClipboardReceivedHandler([weak = weak_from_this()](std::span<std::byte const> data, std::uint32_t sequence)
            {
                if (const auto self = weak.lock()) return self->ReceiveRaw(data, sequence);
                return AuxTransferState::Cancelled;
            });
            if (OutgoingAllowed)
                aux->EnableVirtualClipboardFiles([weak = weak_from_this()]
                {
                    if (const auto self = weak.lock()) self->RefreshPolicy();
                });
            Worker = std::jthread([this](std::stop_token stop)
            {
                winrt::init_apartment(winrt::apartment_type::multi_threaded);
                Run(stop);
                winrt::uninit_apartment();
            });
        }

        void Report(std::shared_ptr<FileSelection const> const& files, bool outgoing, AuxTransferState state,
                    std::uint64_t bytes, AuxTransferRejectReason reason = AuxTransferRejectReason::None) const
        {
            if (auto aux = Channel.lock())
                aux->ReportClipboardProgress({outgoing, files ? AuxTransferType::FileClipboard : AuxTransferType::ClipboardRaw,
                    files ? Summary(*files) : L"", files ? static_cast<int>(files->Roots.size()) : 1,
                    static_cast<std::int64_t>(bytes), files ? static_cast<std::int64_t>(files->Bytes) : 0, state, reason});
        }

        std::uint32_t Send(std::span<std::byte const> frame, bool wait = false) const
        {
            const auto aux = Channel.lock();
            if (!aux || Cancellation.stop_requested()) return 0;
            try
            {
                const auto id = aux->SendFileClipboard(frame);
                if (wait && !aux->WaitForTransfer(id, Cancellation.get_token(), std::chrono::seconds(6))) return 0;
                return id;
            }
            catch (...) { return 0; }
        }

        std::optional<std::uint32_t> IncomingSequence()
        {
            const std::lock_guard lock(Mutex);
            if (Stopped) return {};
            if (IsController && Window && !ClipboardWindowHasFocus(Window)) return LastKnownSequence;
            return ClipboardService::SequenceNumber();
        }

        AuxTransferState ReceiveRaw(std::span<std::byte const> data, std::uint32_t expected)
        {
            const auto aux = Channel.lock();
            if (!aux) return AuxTransferState::Cancelled;
            const auto features = aux->ReadFeatures();
            if (!features.CanExchangeRawClipboard()) return AuxTransferState::Cancelled;
            std::uint32_t written{};
            const auto result = ClipboardService::WriteRaw(data, expected, features.ClipboardPeer->Source,
                                                           features.ClipboardLimit(), Images.load(), &written);
            if (result == ClipboardWriteResult::Written)
            {
                RememberWrite(written);
                return AuxTransferState::Completed;
            }
            return result == ClipboardWriteResult::Superseded ? AuxTransferState::Cancelled : AuxTransferState::Failed;
        }

        void RememberWrite(std::uint32_t sequence)
        {
            const std::lock_guard lock(Mutex);
            LastWrite = sequence;
            LastKnownSequence = sequence;
        }

        bool Queue()
        {
            if (!Worker.joinable()) return false;
            const std::lock_guard lock(Mutex);
            if (Stopped) return false;
            Scheduled = true;
            Changed.notify_one();
            return true;
        }

        void Run(std::stop_token stop)
        {
            while (!stop.stop_requested())
            {
                std::optional<ReadJob> job;
                bool inspect{};
                {
                    std::unique_lock lock(Mutex);
                    Changed.wait_for(lock, stop, std::chrono::milliseconds(150), [&] { return Stopped || Scheduled || !Jobs.empty(); });
                    if (Stopped || stop.stop_requested()) return;
                    if (!Jobs.empty())
                    {
                        job = std::move(Jobs.front());
                        Jobs.pop_front();
                    }
                    else inspect = std::exchange(Scheduled, false) || !IsController;
                    const auto outdated = [](auto const& row) { return Clock::now() - row.second->LastUse > PasteExpiry; };
                    std::erase_if(Sources, outdated);
                }
                try
                {
                    if (job) Serve(*job);
                    if (inspect || PendingPublication) Sync();
                }
                catch (...) {}
            }
        }

        bool StillLocal(std::uint32_t expected, bool requireFocus)
        {
            const std::lock_guard lock(Mutex);
            return !Stopped && ClipboardService::SequenceNumber() == expected &&
                (!LastWrite || *LastWrite != expected) &&
                (!requireFocus || !IsController || ClipboardWindowHasFocus(Window)) &&
                !ClipboardService::HasRemoteOrigin();
        }

        void Withdraw(AuxTransferState state = AuxTransferState::Cancelled)
        {
            std::shared_ptr<FileSelection const> selection;
            std::uint32_t revision{};
            bool opened{};
            {
                const std::lock_guard lock(Mutex);
                if (!Selection) return;
                selection = std::move(Selection);
                opened = SelectionOpened;
                revision = NextId(Revision);
            }
            if (const auto aux = Channel.lock(); aux && PendingPublication) aux->Cancel(PendingPublication);
            PendingPublication = Send(Frame(FileMessage::Withdraw, revision));
            if (!opened) Report(selection, true, state, 0);
        }

        void FailOffer(std::uint32_t sequence, AuxTransferState state)
        {
            Withdraw(state);
            // Retry a transient failure once. A rejected selection needs a new copy.
            if (state == AuxTransferState::Failed && RetriedSequence != sequence)
            {
                RetriedSequence = sequence;
                LastSentSequence = 0;
            }
        }

        void RefreshPolicy()
        {
            const auto aux = Channel.lock();
            if (!aux) return;
            const auto state = aux->ReadFeatures();
            std::vector<std::shared_ptr<Paste>> cancelled;
            {
                const std::lock_guard lock(Mutex);
                if (Stopped) return;
                if (!state.PeerAcceptsClipboardFiles())
                {
                    RetireSelection |= static_cast<bool>(Selection);
                    for (auto const& [id, source] : Sources) source->Closed = true;
                    Sources.clear();
                    Jobs.clear();
                }
                if (!state.CanReceiveClipboardFiles())
                {
                    for (auto const& [id, paste] : Targets)
                    {
                        paste->Closed = true;
                        paste->Cache.clear();
                        cancelled.push_back(paste);
                    }
                    for (auto const& [id, range] : Ranges) SetEvent(range->Ready.get());
                }
                Scheduled = true;
            }
            Changed.notify_all();
            for (const auto& paste : cancelled) FinishTarget(paste, false);
            if (!state.CanReceiveClipboardFiles() && HasVirtualOffer.load())
                OleClipboardThread::Instance().Post([self = shared_from_this()] { self->ClearPublished(true); });
        }

        void Sync()
        {
            const auto aux = Channel.lock();
            if (!aux) return;
            const auto features = aux->ReadFeatures();
            // Withdraw cannot travel over a disabled channel. Retire our own offer locally.
            if (HasVirtualOffer.load() && (!features.CanReceiveClipboardFiles() || Clock::now() >= ReleaseAt.load()))
                OleClipboardThread::Instance().Post([self = shared_from_this()]
                {
                    const auto channel = self->Channel.lock();
                    if (channel && !channel->ReadFeatures().CanReceiveClipboardFiles()) self->ClearPublished(true);
                    else if (self->PublishedLease && Clock::now() >= self->ReleaseAt.load()) self->PublishedLease->Close(false);
                });
            if (!OutgoingAllowed) return;
            bool retire{};
            {
                const std::lock_guard lock(Mutex);
                retire = std::exchange(RetireSelection, false);
            }
            if (retire)
            {
                Withdraw();
                LastSentSequence = 0;
            }
            if (!features.CanExchangeRawClipboard())
            {
                Withdraw();
                LastSentSequence = 0;
                // The peer can no longer send Close for interrupted pastes.
                const std::lock_guard lock(Mutex);
                Sources.clear();
                Jobs.clear();
                return;
            }
            const auto sequence = ClipboardService::SequenceNumber();
            if (sequence != LastSentSequence && OutgoingRaw) aux->Cancel(std::exchange(OutgoingRaw, 0));
            std::shared_ptr<FileSelection const> selection;
            {
                const std::lock_guard lock(Mutex);
                selection = Selection;
            }
            if (selection && (selection->ClipboardSequence != sequence || !features.PeerAcceptsClipboardFiles()))
            {
                Withdraw();
                LastSentSequence = 0;
                return;
            }
            if (PendingPublication)
            {
                const auto result = aux->TakeTransferResult(PendingPublication);
                if (!result) return;
                PendingPublication = 0;
                if (selection)
                {
                    {
                        const std::lock_guard lock(Mutex);
                        if (Selection != selection || SelectionOpened) return;
                    }
                    if (ClipboardService::SequenceNumber() != sequence) Withdraw();
                    else if (*result != AuxTransferState::Completed) FailOffer(sequence, *result);
                    else Report(selection, true, AuxTransferState::Started, 0);
                    return;
                }
            }
            if (!sequence || sequence == InitialSequence || sequence == LastSentSequence || !StillLocal(sequence, true)) return;
            const bool images = Images.load();
            if (ClipboardService::HasDropFiles() && !(images && ClipboardService::HasRawImage()))
            {
                if (features.PeerAcceptsClipboardFiles()) PublishFiles(sequence);
                return;
            }
            bool oversized{};
            auto packet = ClipboardService::ReadRaw(sequence, images, features.ClipboardLimit(), oversized);
            if (!StillLocal(sequence, true)) return;
            LastSentSequence = sequence;
            if (oversized) Report({}, true, AuxTransferState::Rejected, 0, AuxTransferRejectReason::TooLarge);
            if (packet.empty()) return;
            const auto id = aux->SendMemory(AuxTransferType::ClipboardRaw, packet, 1, L"");
            aux->ReportClipboardProgress({true, AuxTransferType::ClipboardRaw, L"", 1, 0,
                static_cast<std::int64_t>(packet.size()), AuxTransferState::Started});
            if (!StillLocal(sequence, true)) aux->Cancel(id);
            else OutgoingRaw = id;
        }

        void PublishFiles(std::uint32_t sequence)
        {
            const auto aux = Channel.lock();
            const auto allowed = [&] { return aux && aux->ReadFeatures().PeerAcceptsClipboardFiles() && StillLocal(sequence, true); };
            if (!allowed()) return;
            std::uint32_t readSequence{};
            auto roots = ClipboardService::ReadDropFiles(&readSequence);
            if (!roots || readSequence != sequence) return;
            auto selection = std::make_shared<FileSelection>();
            selection->ClipboardSequence = sequence;
            selection->Stamp = ClipboardService::Stamp(sequence);
            std::set<std::wstring, IgnoreCase> paths;
            try
            {
                for (const auto& root : *roots)
                {
                    const auto name = root.filename().native();
                    ScanSource(*selection, paths, root, name, 0, allowed);
                    selection->Roots.push_back(name);
                }
            }
            catch (...)
            {
                if (allowed()) LastSentSequence = sequence;
                return;
            }
            const auto manifest = EncodeManifest(*selection);
            if (manifest.size() > MaxManifest || selection->Entries.empty() || !allowed()) return;
            selection->Revision = NextId(Revision);
            auto packet = Frame(FileMessage::Offer, selection->Revision, 0, ClipboardStamp::Size + manifest.size());
            const auto stamp = selection->Stamp.Encode();
            auto data = std::ranges::copy(std::as_bytes(std::span(stamp)), packet.begin() + HeaderSize).out;
            std::ranges::copy(std::as_bytes(std::span(manifest)), data);
            {
                const std::lock_guard lock(Mutex);
                if (Stopped) return;
                Selection = selection;
                SelectionOpened = false;
                LastSentSequence = sequence;
            }
            PendingPublication = Send(packet);
            if (!PendingPublication) FailOffer(sequence, AuxTransferState::Failed);
        }

        bool OpenSource(std::uint32_t revision, std::uint32_t id)
        {
            const auto aux = Channel.lock();
            if (!aux || !aux->ReadFeatures().PeerAcceptsClipboardFiles()) return false;
            const std::lock_guard lock(Mutex);
            if (const auto found = Sources.find(id); found != Sources.end()) return found->second->Files->Revision == revision;
            if (Stopped || RetireSelection || Sources.size() >= 8 || !Selection || Selection->Revision != revision ||
                Selection->ClipboardSequence != ClipboardService::SequenceNumber()) return false;
            auto paste = std::make_shared<Paste>();
            paste->Files = Selection;
            paste->Id = id;
            Sources.emplace(id, std::move(paste));
            SelectionOpened = true;
            return true;
        }

        bool RequestSource(std::span<std::byte const> bytes, std::uint32_t revision, std::uint32_t request)
        {
            const auto aux = Channel.lock();
            if (!aux || !aux->ReadFeatures().PeerAcceptsClipboardFiles()) return false;
            const auto entry = ReadWire<std::uint32_t>(bytes, 9);
            const auto offset = ReadWire<std::uint64_t>(bytes, 13);
            const auto count = ReadWire<std::uint32_t>(bytes, 21);
            const auto id = ReadWire<std::uint32_t>(bytes, 25);
            const std::lock_guard lock(Mutex);
            const auto found = Sources.find(id);
            if (Stopped || Jobs.size() >= 8 || found == Sources.end() || found->second->Closed ||
                found->second->Files->Revision != revision ||
                entry >= found->second->Files->Entries.size() || !count || count > MaxRange) return false;
            const auto& file = found->second->Files->Entries[entry];
            if (file.Directory || offset > file.Size || count > file.Size - offset) return false;
            found->second->LastUse = Clock::now();
            Jobs.push_back({found->second, request, entry, offset, count});
            ++found->second->PendingRanges;
            Changed.notify_one();
            return true;
        }

        void Serve(ReadJob const& job)
        {
            const auto selection = job.Source->Files;
            bool sent{};
            try
            {
                const auto aux = Channel.lock();
                if (aux && aux->ReadFeatures().PeerAcceptsClipboardFiles())
                {
                    auto data = Frame(FileMessage::Data, selection->Revision, job.Request, job.Size);
                    const bool read = ReadPinned(selection->Entries[job.Entry], job.Offset, std::span(data).subspan(HeaderSize));
                    if (!read) data.resize(HeaderSize);
                    {
                        const std::lock_guard lock(Mutex);
                        const auto source = Sources.find(job.Source->Id);
                        if (Stopped || source == Sources.end() || source->second != job.Source) return;
                    }
                    sent = Send(data, true) && read;
                }
            }
            catch (...) {}
            std::uint64_t uniqueBytes{};
            bool closed{}, completed{};
            {
                const std::lock_guard lock(Mutex);
                if (Stopped) return;
                if (sent) job.Source->Progress.Add(job.Entry, job.Offset, job.Size);
                --job.Source->PendingRanges;
                uniqueBytes = job.Source->Progress.Bytes;
                closed = job.Source->Closed;
                completed = closed && !job.Source->PendingRanges;
                if (completed) Sources.erase(job.Source->Id);
            }
            if (completed)
                Report(selection, true, uniqueBytes == selection->Bytes ? AuxTransferState::Completed : AuxTransferState::Cancelled, uniqueBytes);
            else if (!closed)
                Report(selection, true, sent ? AuxTransferState::Progress : AuxTransferState::Failed, uniqueBytes);
        }

        bool SourceClose(std::uint32_t revision, std::uint32_t id)
        {
            std::shared_ptr<Paste> paste;
            std::uint64_t bytes{};
            {
                const std::lock_guard lock(Mutex);
                const auto found = Sources.find(id);
                if (found == Sources.end() || found->second->Files->Revision != revision) return true;
                paste = found->second;
                paste->Closed = true;
                if (paste->PendingRanges) return true;
                bytes = paste->Progress.Bytes;
                Sources.erase(found);
            }
            Report(paste->Files, true, bytes == paste->Files->Bytes ? AuxTransferState::Completed : AuxTransferState::Cancelled, bytes);
            return true;
        }

        bool ReceiveRange(std::span<std::byte const> bytes, std::uint32_t revision, std::uint32_t request)
        {
            const std::lock_guard lock(Mutex);
            const auto found = Ranges.find(request);
            if (found == Ranges.end() || found->second->Revision != revision) return false;
            const auto& range = found->second;
            if (bytes.size() == range->Length) range->Data.assign(bytes.begin(), bytes.end());
            SetEvent(range->Ready.get());
            return true;
        }

        bool Fetch(Paste& paste, std::uint32_t index, std::uint64_t offset, std::span<std::byte> data)
        {
            const auto aux = Channel.lock();
            if (!aux || !aux->ReadFeatures().CanReceiveClipboardFiles()) return false;
            const auto size = paste.Files->Entries[index].Size;
            if (data.empty() || data.size() > MaxRange || offset > size || data.size() > size - offset) return false;
            std::shared_ptr<Range> result;
            std::uint32_t request;
            {
                const std::lock_guard lock(Mutex);
                if (Stopped || paste.Closed || !Targets.contains(paste.Id)) return false;
                const auto end = paste.CachedOffset + paste.Cache.size();
                const bool sequential = index == paste.CachedEntry && offset >= paste.CachedOffset && offset <= end;
                if (sequential && data.size() <= end - offset)
                {
                    std::memcpy(data.data(), paste.Cache.data() + (offset - paste.CachedOffset), data.size());
                    paste.Progress.Add(index, offset, data.size());
                    return true;
                }
                if (Ranges.size() >= 8) return false;
                result = std::make_shared<Range>();
                if (!result->Ready) return false;
                result->Revision = paste.Files->Revision;
                result->PasteId = paste.Id;
                result->Length = static_cast<std::uint32_t>(offset == 0 || sequential ?
                    std::min<std::uint64_t>(MaxRange, size - offset) : data.size());
                request = UniqueId(NextRequest, Ranges);
                Ranges.emplace(request, result);
            }
            auto cleanup = wil::scope_exit([&] { const std::lock_guard lock(Mutex); Ranges.erase(request); });
            auto packet = Frame(FileMessage::Read, result->Revision, request, 20);
            WriteWire(packet, 9, index);
            WriteWire(packet, 13, offset);
            WriteWire(packet, 21, result->Length);
            WriteWire(packet, 25, paste.Id);
            if (!Send(packet)) return false;
            auto event = result->Ready.get();
            DWORD signaled{};
            const auto wait = CoWaitForMultipleHandles(COWAIT_DISPATCH_CALLS, 12000, 1, &event, &signaled);
            if (FAILED(wait) || !aux->ReadFeatures().CanReceiveClipboardFiles()) return false;
            std::uint64_t uniqueBytes{};
            {
                const std::lock_guard lock(Mutex);
                if (Stopped || paste.Closed || result->Data.size() != result->Length) return false;
                paste.CachedEntry = index;
                paste.CachedOffset = offset;
                paste.Cache = std::move(result->Data);
                std::memcpy(data.data(), paste.Cache.data(), data.size());
                paste.LastUse = Clock::now();
                paste.Progress.Add(index, offset, data.size());
                uniqueBytes = paste.Progress.Bytes;
            }
            Report(paste.Files, false, AuxTransferState::Progress, uniqueBytes);
            return true;
        }

        bool OpenTarget(Lease& lease)
        {
            const auto aux = Channel.lock();
            if (!aux || !aux->ReadFeatures().CanReceiveClipboardFiles()) return false;
            if (lease.Target)
            {
                if (PublishedLease.get() == &lease && ReleaseAt.exchange(Clock::time_point::max()) != Clock::time_point::max() &&
                    OleIsCurrentClipboard(Published.get()) != S_OK)
                {
                    lease.Close(false);
                    return false;
                }
                return true;
            }
            if (!Published || PublishedFiles != lease.Files || OleIsCurrentClipboard(Published.get()) != S_OK) return false;
            auto paste = std::make_shared<Paste>();
            paste->Files = lease.Files;
            {
                const std::lock_guard lock(Mutex);
                if (Stopped || Targets.size() >= 8) return false;
                paste->Id = UniqueId(NextPaste, Targets);
                Targets.emplace(paste->Id, paste);
            }
            if (!Send(Frame(FileMessage::Open, paste->Files->Revision, paste->Id), true) || !aux->ReadFeatures().CanReceiveClipboardFiles())
            {
                FinishTarget(paste, false);
                return false;
            }
            lease.Target = std::move(paste);
            Report(lease.Files, false, AuxTransferState::Progress, 0);
            return true;
        }

        void FinishTarget(std::shared_ptr<Paste> const& paste, std::optional<bool> success)
        {
            std::uint64_t bytes{};
            {
                const std::lock_guard lock(Mutex);
                if (!Targets.erase(paste->Id)) return;
                paste->Closed = true;
                bytes = paste->Progress.Bytes;
                for (auto const& [id, range] : Ranges) if (range->PasteId == paste->Id) SetEvent(range->Ready.get());
            }
            Send(Frame(FileMessage::Close, paste->Files->Revision, paste->Id));
            Report(paste->Files, false, success.value_or(bytes == paste->Files->Bytes) ?
                AuxTransferState::Completed : AuxTransferState::Cancelled, bytes);
        }

        void ClearPublished(bool suspended = false)
        {
            if (Published && OleIsCurrentClipboard(Published.get()) == S_OK)
            {
                if (FAILED(OleSetClipboard(nullptr)) && suspended) return;
                const auto sequence = ClipboardService::SequenceNumber();
                RememberWrite(sequence);
                if (suspended) SuspendedCopy = std::pair{sequence, PublishedFiles->Stamp.CopyId};
            }
            if (PublishedLease && (suspended || ReleaseAt.load() != Clock::time_point::max())) PublishedLease->Close(false);
            Published = nullptr;
            HasVirtualOffer.store(false);
            PublishedFiles.reset();
            PublishedLease.reset();
        }

        bool PublishVirtual(std::shared_ptr<FileSelection const> files, std::uint32_t expected)
        {
            auto& apartment = OleClipboardThread::Instance();
            return apartment.Invoke([weak = weak_from_this(), files = std::move(files), expected]
            {
                const auto self = weak.lock();
                if (!self || self->Cancellation.stop_requested()) return false;
                const auto aux = self->Channel.lock();
                if (!aux || !aux->ReadFeatures().CanReceiveClipboardFiles()) return false;
                if (ClipboardService::SequenceNumber() != expected) return false;
                // A renewed grant for the same copy may replace only our own offer
                // or the unchanged clipboard left by suspending that offer.
                if (ClipboardService::IsSuperseded(files->Stamp) &&
                    self->SuspendedCopy != std::pair{expected, files->Stamp.CopyId} &&
                    !(self->Published && self->PublishedFiles->Stamp.CopyId == files->Stamp.CopyId &&
                      OleIsCurrentClipboard(self->Published.get()) == S_OK)) return false;
                {
                    const std::lock_guard lock(self->Mutex);
                    if (self->LatestRemoteRevision &&
                        static_cast<std::int32_t>(files->Revision - self->LatestRemoteRevision) <= 0) return false;
                }
                auto lease = std::make_shared<Lease>();
                lease->Owner = weak;
                lease->Files = files;
                winrt::com_ptr<IDataObject> object;
                object.attach(new VirtualClipboard(files, [lease]() -> ReadRange
                {
                    return [lease](std::uint32_t index, std::uint64_t position, std::span<std::byte> output)
                    {
                        const auto owner = lease->Owner.lock();
                        if (!owner || !owner->OpenTarget(*lease)) return false;
                        // Fetch pumps COM calls. EndOperation can release the lease during that wait.
                        const auto target = lease->Target;
                        return target && owner->Fetch(*target, index, position, output);
                    };
                }, [lease](std::optional<bool> success) { lease->Close(success); }));
                if (!aux->ReadFeatures().CanReceiveClipboardFiles() || FAILED(OleSetClipboard(object.get()))) return false;
                {
                    const std::lock_guard lock(self->Mutex);
                    self->LatestRemoteRevision = files->Revision;
                }
                if (self->PublishedLease && self->ReleaseAt.load() != Clock::time_point::max()) self->PublishedLease->Close(false);
                self->SuspendedCopy.reset();
                self->Published = std::move(object);
                self->HasVirtualOffer.store(true);
                self->PublishedFiles = files;
                self->PublishedLease = std::move(lease);
                self->RememberWrite(ClipboardService::SequenceNumber());
                ClipboardService::RememberRemoteCopy(files->Stamp);
                self->Report(files, false, AuxTransferState::Started, 0);
                return true;
            });
        }

        bool Handle(std::span<std::byte const> bytes, std::optional<std::uint32_t> expected)
        {
            if (bytes.size() < HeaderSize || Cancellation.stop_requested()) return false;
            const auto channel = Channel.lock();
            if (!channel || !channel->ReadFeatures().AllowsClipboardFrame(false, bytes)) return false;
            const auto kind = static_cast<FileMessage>(bytes.front());
            const auto revision = ReadWire<std::uint32_t>(bytes, 1);
            const auto request = ReadWire<std::uint32_t>(bytes, 5);
            if (!revision) return false;
            switch (kind)
            {
            case FileMessage::Open: return bytes.size() == HeaderSize && request && OpenSource(revision, request);
            case FileMessage::Read: return bytes.size() == 29 && request && RequestSource(bytes, revision, request);
            case FileMessage::Data: return request && ReceiveRange(bytes.subspan(HeaderSize), revision, request);
            case FileMessage::Close: return bytes.size() == HeaderSize && request && SourceClose(revision, request);
            case FileMessage::Withdraw:
                if (request || bytes.size() != HeaderSize) return false;
                return OleClipboardThread::Instance().Invoke([weak = weak_from_this(), revision]
                {
                    if (auto self = weak.lock())
                    {
                        {
                            const std::lock_guard lock(self->Mutex);
                            if (self->LatestRemoteRevision &&
                                static_cast<std::int32_t>(revision - self->LatestRemoteRevision) <= 0) return true;
                            self->LatestRemoteRevision = revision;
                        }
                        if (self->PublishedFiles && !self->PublishedLease->Target)
                            self->Report(self->PublishedFiles, false, AuxTransferState::Cancelled, 0);
                        self->ClearPublished();
                    }
                    return true;
                });
            case FileMessage::Offer:
                if (request || !expected || bytes.size() <= HeaderSize + ClipboardStamp::Size) return false;
                if (auto aux = Channel.lock())
                {
                    const auto peer = aux->ReadFeatures().ClipboardPeer;
                    const auto encoded = bytes.subspan(HeaderSize, ClipboardStamp::Size);
                    const auto stamp = ClipboardStamp::Decode({reinterpret_cast<std::uint8_t const*>(encoded.data()), encoded.size()});
                    if (!peer || !stamp || stamp->Source != peer->Source) return false;
                    auto files = DecodeManifest(bytes.subspan(HeaderSize + ClipboardStamp::Size));
                    if (!files) return false;
                    files->Revision = revision;
                    files->Stamp = *stamp;
                    return PublishVirtual(std::move(files), *expected);
                }
                return false;
            }
            return false;
        }

        void Stop()
        {
            {
                const std::lock_guard lock(Mutex);
                if (Stopped) return;
                Stopped = true;
                for (const auto& [id, range] : Ranges) SetEvent(range->Ready.get());
                Sources.clear();
                Targets.clear();
                Jobs.clear();
                Selection.reset();
            }
            Cancellation.request_stop();
            Worker.request_stop();
            Changed.notify_all();
            if (Worker.joinable()) Worker.join();
            if (HasVirtualOffer.load())
                OleClipboardThread::Instance().Post([self = shared_from_this()] { self->ClearPublished(); });
        }
    };

    WindowsFileClipboardService::WindowsFileClipboardService(std::weak_ptr<AuxTransferChannel> channel,
        bool isController, bool outgoingAllowed, bool images)
        : impl_(std::make_shared<Impl>(std::move(channel), isController, outgoingAllowed, images))
    {
        impl_->Start();
    }

    WindowsFileClipboardService::~WindowsFileClipboardService() { Stop(); }

    void WindowsFileClipboardService::SetSessionWindowHandle(std::uintptr_t window)
    {
        const std::lock_guard lock(impl_->Mutex);
        impl_->Window = reinterpret_cast<HWND>(window);
    }

    void WindowsFileClipboardService::RememberClipboardOnDeactivation()
    {
        const std::lock_guard lock(impl_->Mutex);
        impl_->LastKnownSequence = ClipboardService::SequenceNumber();
    }

    void WindowsFileClipboardService::RememberClipboardWrite(std::uint32_t sequence) { impl_->RememberWrite(sequence); }
    void WindowsFileClipboardService::SetImageSync(bool enabled) { impl_->Images.store(enabled); }
    std::optional<std::uint32_t> WindowsFileClipboardService::IncomingClipboardSequence() { return impl_->IncomingSequence(); }
    bool WindowsFileClipboardService::PublishSelection() { return impl_->Queue(); }

    bool WindowsFileClipboardService::HandleMessage(std::span<std::byte const> message, std::optional<std::uint32_t> expected)
    {
        try { return impl_->Handle(message, expected); }
        catch (...) { return false; }
    }

    void WindowsFileClipboardService::Stop() noexcept
    {
        if (impl_) try { impl_->Stop(); } catch (...) {}
    }
}
