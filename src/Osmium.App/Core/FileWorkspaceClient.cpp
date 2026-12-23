module;
#include <windows.h>

#undef GetObject

module Osmium.Core.FileWorkspaceClient;

import std;
import winrt_base;
import Osmium.Core.FileWorkspaceStorage;

namespace Osmium::Core
{
    namespace
    {
        using winrt::Windows::Data::Json::JsonValueType;

        std::vector<std::byte> EncodeJson(winrt::Windows::Data::Json::JsonObject const& value)
        {
            const auto text = winrt::to_string(value.Stringify());
            std::vector<std::byte> bytes(text.size());
            std::ranges::transform(text, bytes.begin(), [](char c) { return static_cast<std::byte>(static_cast<unsigned char>(c)); });
            return bytes;
        }

        std::wstring ReadString(winrt::Windows::Data::Json::JsonObject const& object, wchar_t const* key)
        {
            if (!object.HasKey(key)) return {};
            const auto value = object.GetNamedValue(key);
            return value.ValueType() == winrt::Windows::Data::Json::JsonValueType::String
                ? std::wstring(value.GetString()) : std::wstring{};
        }

        std::int64_t ReadInteger(winrt::Windows::Data::Json::JsonObject const& object, wchar_t const* key)
        {
            if (!object.HasKey(key)) return 0;
            const auto value = object.GetNamedValue(key);
            if (value.ValueType() != winrt::Windows::Data::Json::JsonValueType::Number) return 0;
            const auto number = value.GetNumber();
            if (!std::isfinite(number) || number < 0 || number > 9007199254740991.0 || std::floor(number) != number) return 0;
            return static_cast<std::int64_t>(number);
        }

        void CheckReply(winrt::Windows::Data::Json::JsonObject const& reply)
        {
            const auto error = ReadString(reply, L"error");
            if (!error.empty()) throw FileWorkspaceException(winrt::to_string(winrt::hstring(error)));
        }
    }

    FileWorkspaceClient::FileWorkspaceClient(SendControl sendControl, SendFile sendFile, Access canSend, Access canReceive,
                                               bool standalone)
        : standalone_(standalone), sendControl_(std::move(sendControl)), sendFile_(std::move(sendFile)), canSend_(std::move(canSend)), canReceive_(std::move(canReceive))
    {
        if (!sendControl_ || !sendFile_ || !canSend_ || !canReceive_) throw std::invalid_argument("Invalid workspace client callbacks");
    }

    FileWorkspaceClient::~FileWorkspaceClient() { Close(); }
    std::uint32_t FileWorkspaceClient::AllocateId() noexcept
    {
        auto id = nextId_.fetch_add(1, std::memory_order_relaxed);
        if (id == 0) id = nextId_.fetch_add(1, std::memory_order_relaxed);
        return id;
    }

    winrt::Windows::Data::Json::JsonObject FileWorkspaceClient::Request(std::uint32_t id,
        winrt::Windows::Data::Json::JsonObject request, std::stop_token cancellation)
    {
        using namespace winrt::Windows::Data::Json;
        auto completion = std::make_shared<std::promise<JsonObject>>();
        auto future = completion->get_future();
        request.Insert(L"id", JsonValue::CreateNumberValue(id));
        {
            std::scoped_lock lock(mutex_);
            if (closed_) throw FileWorkspaceException("closed");
            if (!requests_.emplace(id, completion).second) throw FileWorkspaceException("busy");
        }
        if (!sendControl_(EncodeJson(request)))
        {
            std::scoped_lock lock(mutex_);
            requests_.erase(id);
            throw FileWorkspaceException("transfer");
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(12);
        while (future.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready)
        {
            bool closed;
            { std::scoped_lock lock(mutex_); closed = closed_; }
            if (closed || cancellation.stop_requested() || std::chrono::steady_clock::now() >= deadline)
            {
                { std::scoped_lock lock(mutex_); requests_.erase(id); }
                SendCancel(id);
                throw FileWorkspaceException(closed ? "closed" : cancellation.stop_requested() ? "cancelled" : "timeout");
            }
        }
        auto reply = future.get();
        CheckReply(reply);
        return reply;
    }

    void FileWorkspaceClient::SendCancel(std::uint32_t id) noexcept
    {
        try
        {
            using namespace winrt::Windows::Data::Json;
            JsonObject cancel;
            cancel.Insert(L"id", JsonValue::CreateNumberValue(id));
            cancel.Insert(L"op", JsonValue::CreateStringValue(L"cancel"));
            sendControl_(EncodeJson(cancel));
        }
        catch (...) { }
    }

    WorkspaceFolderPage FileWorkspaceClient::ListRemote(std::wstring_view path, int offset, std::stop_token cancellation)
    {
        using namespace winrt::Windows::Data::Json;
        if (!canSend_() && !canReceive_()) throw FileWorkspaceException("denied");
        if (offset < 0) throw FileWorkspaceException("target");
        const auto id = AllocateId();
        winrt::Windows::Data::Json::JsonObject request;
        request.Insert(L"op", winrt::Windows::Data::Json::JsonValue::CreateStringValue(L"list"));
        request.Insert(L"path", winrt::Windows::Data::Json::JsonValue::CreateStringValue(path));
        request.Insert(L"offset", winrt::Windows::Data::Json::JsonValue::CreateNumberValue(offset));
        const auto reply = Request(id, std::move(request), cancellation);
        WorkspaceFolderPage page;
        page.Path = ReadString(reply, L"path");
        page.CanUpload = reply.GetNamedBoolean(L"canUpload", false);
        page.CanDownload = reply.GetNamedBoolean(L"canDownload", false);
        if (const auto parent = ReadString(reply, L"parent"); !parent.empty()) page.Parent = parent;
        if (standalone_ && path.empty() && offset == 0)
        {
            JsonObject rootsRequest;
            rootsRequest.Insert(L"op", JsonValue::CreateStringValue(L"roots"));
            const auto roots = Request(AllocateId(), std::move(rootsRequest), cancellation);
            if (auto volumes = roots.GetNamedArray(L"volumes", nullptr))
                for (auto const& value : volumes)
                {
                    if (value.ValueType() != JsonValueType::Object) continue;
                    const auto item = value.GetObject();
                    auto location = ReadString(item, L"path");
                    auto label = ReadString(item, L"label");
                    if (!location.empty() && !label.empty())
                        page.Volumes.emplace_back(std::move(label), std::move(location));
                }
        }
        if (reply.HasKey(L"next")) page.Next = static_cast<int>(ReadInteger(reply, L"next"));
        if (reply.HasKey(L"entries"))
        {
            for (auto const& value : reply.GetNamedArray(L"entries"))
            {
                if (value.ValueType() != JsonValueType::Object) continue;
                const auto item = value.GetObject();
                const auto modified = ReadInteger(item, L"modified");
                page.Entries.push_back({ReadString(item, L"name"), item.GetNamedBoolean(L"directory", false),
                    ReadInteger(item, L"size"), modified});
            }
        }
        return page;
    }

    void FileWorkspaceClient::CreateRemoteFolder(std::wstring_view path, std::stop_token cancellation)
    {
        if (!canSend_()) throw FileWorkspaceException("denied");
        const auto id = AllocateId();
        winrt::Windows::Data::Json::JsonObject request;
        request.Insert(L"op", winrt::Windows::Data::Json::JsonValue::CreateStringValue(L"mkdir"));
        request.Insert(L"path", winrt::Windows::Data::Json::JsonValue::CreateStringValue(path));
        Request(id, std::move(request), cancellation);
    }

    std::wstring FileWorkspaceClient::Upload(std::filesystem::path const& source, std::wstring_view target,
        std::int64_t size, std::function<void(std::int64_t)> progress, std::stop_token cancellation)
    {
        if (!canSend_() || size < 0 || size > 8ll * 1024 * 1024 * 1024) throw FileWorkspaceException("denied");
        if (std::filesystem::file_size(source) != static_cast<std::uint64_t>(size)) throw FileWorkspaceException("changed");
        const auto id = AllocateId();
        winrt::Windows::Data::Json::JsonObject request;
        request.Insert(L"op", winrt::Windows::Data::Json::JsonValue::CreateStringValue(L"upload"));
        request.Insert(L"path", winrt::Windows::Data::Json::JsonValue::CreateStringValue(target));
        request.Insert(L"size", winrt::Windows::Data::Json::JsonValue::CreateNumberValue(static_cast<double>(size)));
        const auto reply = Request(id, std::move(request), cancellation);
        const auto destination = ReadString(reply, L"path");
        if (destination.empty()) throw FileWorkspaceException("target");
        try
        {
            if (!sendFile_(source, size, id, progress, cancellation)) throw FileWorkspaceException("transfer");
        }
        catch (...)
        {
            SendCancel(id);
            throw;
        }
        if (progress) progress(size);
        return destination;
    }

    std::filesystem::path FileWorkspaceClient::Download(std::wstring_view source,
        std::filesystem::path const& destinationFolder, std::int64_t size,
        std::function<void(std::int64_t)> progress, std::stop_token cancellation,
        std::optional<std::wstring_view> destinationName)
    {
        if (!canReceive_() || size < 0 || size > 8ll * 1024 * 1024 * 1024) throw FileWorkspaceException("denied");
        const auto path = standalone_ ? NormalizeRemoteWorkspacePath(source) : std::wstring(source);
        const auto lastSlash = path.find_last_of(L'/');
        const auto fileName = std::wstring_view(path).substr(lastSlash == std::wstring::npos ? 0 : lastSlash + 1);
        if (!IsPortableWorkspaceName(fileName)) throw FileWorkspaceException("source");
        if (!standalone_) SplitWorkspacePath(source);
        const auto id = AllocateId();
        const auto destination = ReserveWorkspaceDestination(destinationFolder, destinationName.value_or(fileName));
        auto completion = std::make_shared<std::promise<std::filesystem::path>>();
        auto future = completion->get_future();
        {
            std::scoped_lock lock(mutex_);
            if (closed_ || !pendingFiles_.emplace(id, PendingFile{destination, size, std::move(progress), completion, cancellation}).second)
                throw FileWorkspaceException("busy");
        }
        winrt::Windows::Data::Json::JsonObject request;
        request.Insert(L"op", winrt::Windows::Data::Json::JsonValue::CreateStringValue(L"download"));
        request.Insert(L"path", winrt::Windows::Data::Json::JsonValue::CreateStringValue(source));
        request.Insert(L"size", winrt::Windows::Data::Json::JsonValue::CreateNumberValue(static_cast<double>(size)));
        try
        {
            Request(id, std::move(request), cancellation);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(30);
            while (future.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready)
            {
                if (cancellation.stop_requested() || std::chrono::steady_clock::now() >= deadline)
                    throw FileWorkspaceException(cancellation.stop_requested() ? "cancelled" : "timeout");
                {
                    std::scoped_lock lock(mutex_);
                    if (auto grant = pendingFiles_.find(id); grant != pendingFiles_.end() && !grant->second.Opened &&
                        std::chrono::steady_clock::now() - grant->second.Created >= std::chrono::seconds(20))
                        throw FileWorkspaceException("timeout");
                }
            }
            auto saved = future.get();
            if (saved.empty()) throw FileWorkspaceException("transfer");
            return saved;
        }
        catch (...)
        {
            { std::scoped_lock lock(mutex_); pendingFiles_.erase(id); }
            SendCancel(id);
            throw;
        }
    }

    void FileWorkspaceClient::HandleControlPacket(std::span<std::byte const> packet) noexcept
    {
        try
        {
            std::string bytes(packet.size(), '\0');
            std::ranges::transform(packet, bytes.begin(), [](std::byte c) { return static_cast<char>(std::to_integer<unsigned char>(c)); });
            const auto response = winrt::Windows::Data::Json::JsonObject::Parse(winrt::to_hstring(bytes));
            if (ReadString(response, L"op") != L"reply" || !response.HasKey(L"id")) return;
            const auto id = static_cast<std::uint32_t>(ReadInteger(response, L"id"));
            std::shared_ptr<std::promise<winrt::Windows::Data::Json::JsonObject>> completion;
            {
                std::scoped_lock lock(mutex_);
                if (auto found = requests_.find(id); found != requests_.end())
                {
                    completion = found->second;
                    requests_.erase(found);
                }
            }
            if (completion) completion->set_value(response);
        }
        catch (...) { }
    }

    bool FileWorkspaceClient::OpenIncomingFile(std::uint32_t grantId, std::int64_t size) noexcept
    {
        std::scoped_lock lock(mutex_);
        const auto found = pendingFiles_.find(grantId);
        if (closed_ || found == pendingFiles_.end() || found->second.Opened || found->second.Size != size || found->second.Cancellation.stop_requested() || !canReceive_()) return false;
        found->second.Opened = true;
        return true;
    }

    bool FileWorkspaceClient::HandleIncomingFile(std::uint32_t grantId, std::filesystem::path const& payload,
        std::int64_t size) noexcept
    {
        std::optional<PendingFile> pending;
        {
            std::scoped_lock lock(mutex_);
            if (auto found = pendingFiles_.find(grantId); found != pendingFiles_.end())
            {
                pending = std::move(found->second);
                pendingFiles_.erase(found);
            }
        }
        if (!pending || !pending->Opened || pending->Size != size) return false;
        try
        {
            if (!canReceive_() || std::filesystem::file_size(payload) != static_cast<std::uint64_t>(size))
                throw FileWorkspaceException("transfer");
            std::ifstream input(payload, std::ios::binary);
            WorkspaceFileSink sink(pending->Destination, size, [this]
            {
                {
                    std::scoped_lock lock(mutex_);
                    if (closed_) return false;
                }
                return canReceive_();
            }, pending->Progress);
            std::array<std::byte, 128 * 1024> buffer{};
            while (input)
            {
                input.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
                const auto count = input.gcount();
                if (count <= 0) break;
                sink.Write(std::span<std::byte const>(buffer.data(), static_cast<std::size_t>(count)), pending->Cancellation);
            }
            if (!input.eof()) throw FileWorkspaceException("source");
            input.close();
            sink.Commit(pending->Cancellation);
            std::error_code ignored;
            std::filesystem::remove(payload, ignored);
            if (pending->Progress) pending->Progress(size);
            pending->Completion->set_value(pending->Destination);
            return true;
        }
        catch (...)
        {
            try { pending->Completion->set_value({}); } catch (...) { }
            return false;
        }
    }

    void FileWorkspaceClient::Close() noexcept
    {
        std::unordered_map<std::uint32_t, PendingFile> files;
        std::unordered_map<std::uint32_t, std::shared_ptr<std::promise<winrt::Windows::Data::Json::JsonObject>>> requests;
        {
            std::scoped_lock lock(mutex_);
            if (closed_) return;
            closed_ = true;
            files.swap(pendingFiles_);
            requests.swap(requests_);
        }
        for (auto& [id, pending] : files) try { pending.Completion->set_value({}); } catch (...) { }
        for (auto& [id, completion] : requests)
            try { completion->set_exception(std::make_exception_ptr(FileWorkspaceException("closed"))); } catch (...) { }
    }
}
