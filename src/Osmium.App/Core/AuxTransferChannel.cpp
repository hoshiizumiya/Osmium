module;
#include <windows.h>
#include <objbase.h>

module Osmium.Core.AuxTransferChannel;

import std;
import winrt_base;
import winrt.Windows.Data.Json;
import Osmium.Core.AuxTransferTypes;
import Osmium.Core.OsmiumSettings;
import Osmium.Core.FileWorkspacePaths;
import Osmium.Core.ClipboardService;

namespace Osmium::Core
{
    namespace
    {
        constexpr auto StartRetry = std::chrono::milliseconds(180);
        constexpr auto ChunkRetry = std::chrono::milliseconds(130);
        constexpr auto StartTimeout = std::chrono::seconds(8);
        constexpr auto IdleTimeout = std::chrono::seconds(18);
        constexpr std::uint64_t MaximumTransferBytes = 8ull * 1024 * 1024 * 1024;

        std::filesystem::path MakeTransferPath()
        {
            auto directory = std::filesystem::temp_directory_path() / L"OsmiumTransfers";
            std::filesystem::create_directories(directory);
            GUID id{};
            if (FAILED(CoCreateGuid(&id))) throw std::runtime_error("Unable to allocate transfer staging path");
            wchar_t text[40]{};
            if (!StringFromGUID2(id, text, static_cast<int>(std::size(text)))) throw std::runtime_error("Unable to allocate transfer staging path");
            return directory / (std::wstring(text) + L".part");
        }

        std::vector<std::byte> ToUtf8(std::wstring_view value)
        {
            if (value.empty()) return {};
            auto encoded = winrt::to_string(winrt::hstring(value));
            std::vector<std::byte> result(encoded.size());
            std::ranges::transform(encoded, result.begin(), [](char ch)
                                   {
                                       return static_cast<std::byte>(static_cast<unsigned char>(ch));
                                   });
            return result;
        }

        std::wstring FromUtf8(std::span<std::byte const> value)
        {
            std::string encoded(value.size(), '\0');
            std::ranges::transform(value, encoded.begin(), [](std::byte ch)
                                   {
                                       return static_cast<char>(std::to_integer<unsigned char>(ch));
                                   });
            if (encoded.empty()) return {};
            const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, encoded.data(),
                                                   static_cast<int>(encoded.size()), nullptr, 0);
            if (length <= 0) return {};
            std::wstring result(static_cast<std::size_t>(length), L'\0');
            if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, encoded.data(), static_cast<int>(encoded.size()),
                                     result.data(), length)) return {};
            return result;
        }

        bool CanReceive(AuxFeatureConfig const& config, bool isController)
        {
            if (config.Direction == FileTransferDirection::Bidirectional) return true;
            return isController ? config.Direction == FileTransferDirection::HostToControllerOnly
                : config.Direction == FileTransferDirection::ControllerToHostOnly;
        }

        bool IsFilePayload(AuxTransferType type) noexcept
        {
            return type == AuxTransferType::FileBatch ||
                type == AuxTransferType::FileWorkspaceData || type == AuxTransferType::DesktopWallpaper;
        }

        bool IsClipboardPayload(AuxTransferType type) noexcept
        {
            return type == AuxTransferType::ClipboardText || type == AuxTransferType::ClipboardImage ||
                type == AuxTransferType::ClipboardRaw || type == AuxTransferType::FileClipboard;
        }

        struct ChunkState final
        {
            std::vector<std::byte> Payload;
            std::chrono::steady_clock::time_point LastSent{};
            std::uint32_t Retries{};
        };
    }

    struct AuxTransferChannel::OutgoingTransfer final
    {
        std::uint32_t Id{};
        AuxTransferType Type{};
        std::filesystem::path Source;
        std::ifstream Input;
        std::shared_ptr<std::vector<std::byte> const> Memory;
        std::vector<std::byte> Summary;
        std::int64_t TotalBytes{};
        std::uint64_t TotalChunks{};
        std::int32_t ItemCount{};
        std::uint32_t WorkspaceGrant{};
        std::uint32_t ClipboardRequestId{};
        std::uint64_t NextSequence{};
        std::uint64_t AcknowledgedBytes{};
        std::map<std::uint32_t, ChunkState> InFlight;
        std::function<void(std::int64_t)> Progress;
        std::chrono::steady_clock::time_point Created{ std::chrono::steady_clock::now() };
        std::chrono::steady_clock::time_point LastStart{};
        std::chrono::steady_clock::time_point LastActivity{ Created };
        bool Accepted{};
        bool RemoveSourceWhenDone{};
        bool DirectUpload{};

        ~OutgoingTransfer()
        {
            Input.close();
            if (RemoveSourceWhenDone)
            {
                std::error_code ignored;
                std::filesystem::remove(Source, ignored);
            }
        }
    };

    struct AuxTransferChannel::IncomingTransfer final
    {
        AuxTransferStartPacket Start;
        std::filesystem::path StagingPath;
        std::ofstream Output;
        std::optional<std::uint32_t> ClipboardSequenceAtStart;
        std::uint64_t BaseSequence{};
        std::uint64_t ReceivedBytes{};
        std::map<std::uint64_t, std::vector<std::byte>> OutOfOrder;
    };

    AuxTransferChannel::AuxTransferChannel(bool isController, SendRaw sendRaw, Mode mode)
        : isController_(isController), workspaceOnly_(mode == Mode::StandaloneWorkspace),
          sendRaw_(std::move(sendRaw)), nextTransferId_(isController ? 1u : 2u)
    {
        if (!sendRaw_) throw std::invalid_argument("Aux transfer channel needs a packet sender");
        if (workspaceOnly_)
        {
            localConfig_.FileTransferEnabled = true;
            localConfig_.MaxFileTransferMb = 8192;
            remoteConfig_ = localConfig_;
            hostAllowsFileTransfer_ = true;
        }
        // Start the worker only after every member, including stopped_, is initialized.
        pump_ = std::jthread([this](std::stop_token token)
                             {
                                 Pump(token);
                             });
    }

    AuxTransferChannel::~AuxTransferChannel()
    {
        Stop();
    }
    void AuxTransferChannel::SetReceivedHandler(Received handler)
    {
        std::scoped_lock lock(mutex_); received_ = std::move(handler);
    }
    void AuxTransferChannel::SetSmallPacketReceivedHandler(SmallPacketReceived handler)
    {
        std::scoped_lock lock(mutex_); smallPacketReceived_ = std::move(handler);
    }
    void AuxTransferChannel::SetRawClipboardReceivedHandler(RawClipboardReceived handler)
    {
        std::scoped_lock lock(mutex_);
        rawClipboardReceived_ = std::move(handler);
    }

    void AuxTransferChannel::EnableVirtualClipboardFiles(std::function<void()> policyChanged)
    {
        std::scoped_lock lock(mutex_);
        nativeClipboardFiles_ = true;
        clipboardPolicyChanged_ = std::move(policyChanged);
    }

    void AuxTransferChannel::ReportClipboardProgress(AuxTransferProgress progress)
    {
        progress.IsClipboardOperation = true;
        RaiseProgress(std::move(progress));
    }

    std::optional<AuxClipboardPeer> AuxTransferChannel::LocalClipboardLocked() const
    {
        if (!rawClipboardReceived_ && !nativeClipboardFiles_) return {};
        return AuxClipboardPeer{ClipboardService::SourceIdentity(),
            static_cast<std::uint8_t>(8 | (nativeClipboardFiles_ ? 64 : 0)),
            static_cast<std::uint8_t>(nativeClipboardFiles_ && localConfig_.SharedClipboardEnabled ? 10 : 8), localConfig_.MaxClipboardMb};
    }

    void AuxTransferChannel::ApplyClipboardPeerLocked(std::optional<AuxClipboardPeer> const& peer)
    {
        if (!peer || peer->Source == ClipboardService::SourceIdentity() ||
            (clipboardPeer_ && clipboardPeer_->Source != peer->Source))
        {
            if (clipboardPeer_) clipboardPeer_->Features &= 0xFD; // A missing range capability cannot renew file access.
            return;
        }
        clipboardPeer_ = peer;
    }

    void AuxTransferChannel::SetIncomingFileStartedHandler(IncomingFileStarted handler)
    {
        std::scoped_lock lock(mutex_); incomingFileStarted_ = std::move(handler);
    }
    void AuxTransferChannel::SetIncomingClipboardSequenceHandler(IncomingClipboardSequence handler)
    {
        std::scoped_lock lock(mutex_);
        incomingClipboardSequence_ = std::move(handler);
    }
    void AuxTransferChannel::SetProgressHandler(ProgressChanged handler)
    {
        std::scoped_lock lock(mutex_); progressChanged_ = std::move(handler);
    }
    void AuxTransferChannel::SetHostFileTransferPolicy(bool allowed)
    {
        {
            std::scoped_lock lock(mutex_);
            if (hostAllowsFileTransfer_ == allowed) return;
            hostAllowsFileTransfer_ = allowed;
        }
        RefreshClipboardFilePolicy(true);
    }

    void AuxTransferChannel::RefreshClipboardFilePolicy(bool updateAck)
    {
        std::vector<std::uint32_t> cancelled;
        std::function<void()> notify;
        std::vector<std::byte> ack;
        {
            std::scoped_lock lock(mutex_);
            if (stopped_) return;
            const auto features = ReadFeaturesLocked();
            for (auto const& [id, transfer] : outgoing_)
                if (transfer->Type == AuxTransferType::FileClipboard &&
                    (!transfer->Memory || !features.AllowsClipboardFrame(true, *transfer->Memory))) cancelled.push_back(id);
            for (auto const& [id, transfer] : incoming_)
                if (transfer->Start.Type == AuxTransferType::FileClipboard &&
                    !features.AcceptsClipboardStart(transfer->Start.ItemCount, transfer->Start.TotalBytes)) cancelled.push_back(id);
            notify = clipboardPolicyChanged_;
            if (updateAck && !isController_ && lastRemoteConfigSequence_)
                ack = EncodeAuxFeatureConfigAckPacket(lastRemoteConfigSequence_, hostAllowsFileTransfer_, LocalClipboardLocked());
        }
        for (auto id : cancelled) Cancel(id, AuxTransferRejectReason::Disabled);
        if (notify) notify();
        if (!ack.empty()) SendPacket(ack);
    }

    AuxFeatureState AuxTransferChannel::ReadFeaturesLocked() const
    {
        if (workspaceOnly_)
            return {localConfig_, remoteConfig_, 0, isController_, stopped_, hostAllowsFileTransfer_, true};
        return { localConfig_, remoteConfig_, pendingConfigSequence_, isController_, stopped_,
            isController_ ? remoteHostFileTransferAllowed_ : hostAllowsFileTransfer_,
            pendingConfigSequence_ != 0 && ackedConfigSequence_ == pendingConfigSequence_, clipboardPeer_, nativeClipboardFiles_ };
    }

    AuxFeatureState AuxTransferChannel::ReadFeatures() const
    {
        std::scoped_lock lock(mutex_);
        return ReadFeaturesLocked();
    }

    bool AuxTransferChannel::HasActiveOutgoingFileTransfer() const
    {
        std::scoped_lock lock(mutex_);
        return std::ranges::any_of(outgoing_, [](auto const& entry)
                                   {
                                       return entry.second && entry.second->Type == AuxTransferType::FileBatch;
                                   });
    }

    bool AuxTransferChannel::HasIncomingFileRequest(std::uint32_t requestId) const
    {
        if (!requestId) return false;
        std::scoped_lock lock(mutex_);
        return std::ranges::any_of(incoming_, [requestId](auto const& entry)
                                   {
                                       return entry.second && entry.second->Start.Type == AuxTransferType::FileBatch &&
                                           entry.second->Start.ClipboardRequestId == requestId;
                                   });
    }

    bool AuxTransferChannel::CanSendPayloadLocked(AuxTransferType type) const
    {
        if (stopped_) return false;
        if (workspaceOnly_)
            return hostAllowsFileTransfer_ &&
                (type == AuxTransferType::FileWorkspaceControl || type == AuxTransferType::FileWorkspaceData);
        if (type == AuxTransferType::DesktopWallpaper && isController_) return false;
        const auto features = ReadFeaturesLocked();
        if (type == AuxTransferType::ClipboardRaw) return features.CanExchangeRawClipboard();
        if (type == AuxTransferType::FileClipboard) return false; // Only direction-checked memory frames are valid.
        if (IsClipboardPayload(type)) return features.CanSendClipboard();
        if (IsFilePayload(type)) return features.CanSendFiles();
        return true;
    }

    void AuxTransferChannel::SendFeatureConfig(AuxFeatureConfig config)
    {
        if (workspaceOnly_) return;
        config.MaxFileTransferMb = std::clamp(config.MaxFileTransferMb, 1, 4096);
        config.MaxClipboardMb = std::clamp(config.MaxClipboardMb, 1, 64);
        std::uint32_t sequence;
        std::optional<AuxClipboardPeer> clipboard;
        std::vector<std::uint32_t> cancelled;
        {
            std::scoped_lock lock(mutex_);
            if (stopped_ || (pendingConfigSequence_ != 0 && localConfig_ == config)) return;
            const auto previous = localConfig_;
            localConfig_ = config;
            clipboard = LocalClipboardLocked();
            sequence = ++nextConfigSequence_;
            if (sequence == 0) sequence = ++nextConfigSequence_;
            pendingConfigSequence_ = sequence;
            configLastSent_ = {};
            const bool cancelFiles = previous.FileTransferEnabled && !config.FileTransferEnabled;
            const bool cancelClipboard = previous.SharedClipboardEnabled && !config.SharedClipboardEnabled;
            for (auto const& [id, transfer] : outgoing_)
                if ((cancelFiles && IsFilePayload(transfer->Type)) || (cancelClipboard && IsClipboardPayload(transfer->Type)))
                    cancelled.push_back(id);
            for (auto const& [id, transfer] : incoming_)
                if ((cancelFiles && IsFilePayload(transfer->Start.Type)) || (cancelClipboard && IsClipboardPayload(transfer->Start.Type)))
                    cancelled.push_back(id);
        }
        for (auto id : cancelled) Cancel(id, AuxTransferRejectReason::Disabled);
        RefreshClipboardFilePolicy(true);
        SendPacket(EncodeAuxFeatureConfigPacket(sequence, config, clipboard));
        changed_.notify_all();
    }

    std::uint32_t AuxTransferChannel::SendStream(AuxTransferType type, std::filesystem::path source,
                                                 std::int64_t totalBytes, std::int32_t itemCount, std::wstring summaryName, std::uint32_t workspaceGrant,
                                                 std::function<void(std::int64_t)> progress)
    {
        if (totalBytes < 0 || static_cast<std::uint64_t>(totalBytes) > MaximumTransferBytes || itemCount < 0)
            throw std::invalid_argument("Invalid transfer size or item count");
        if (type == AuxTransferType::FileWorkspaceData)
        {
            std::scoped_lock lock(mutex_);
            if (!CanSendPayloadLocked(type)) throw std::runtime_error("File transfer is disabled");
        }
        auto transfer = std::make_unique<OutgoingTransfer>();
        transfer->Type = type;
        transfer->Source = std::move(source);
        transfer->Input.open(transfer->Source, std::ios::binary);
        if (!transfer->Input || std::filesystem::file_size(transfer->Source) != static_cast<std::uint64_t>(totalBytes))
            throw std::runtime_error("Transfer source is unavailable or changed");
        transfer->TotalBytes = totalBytes;
        transfer->TotalChunks = AuxTransferChunkCount(static_cast<std::uint64_t>(totalBytes));
        if (transfer->TotalChunks > std::numeric_limits<std::uint32_t>::max()) throw std::invalid_argument("Transfer has too many chunks");
        transfer->Summary = ToUtf8(summaryName);
        if (transfer->Summary.size() > 200) throw std::invalid_argument("Transfer summary is too long");
        transfer->ItemCount = itemCount;
        transfer->WorkspaceGrant = workspaceGrant;
        transfer->Progress = std::move(progress);
        {
            std::scoped_lock lock(mutex_);
            if (!CanSendPayloadLocked(transfer->Type)) throw std::runtime_error("Transfer channel is stopped or the feature is disabled");
            transfer->Id = nextTransferId_;
            nextTransferId_ += 2;
            if (nextTransferId_ == 0) nextTransferId_ = isController_ ? 1u : 2u;
            const auto id = transfer->Id;
            outgoing_.emplace(id, std::move(transfer));
            changed_.notify_all();
            return id;
        }
    }

    std::uint32_t AuxTransferChannel::SendMemory(AuxTransferType type, std::span<std::byte const> bytes,
                                                 std::int32_t itemCount, std::wstring summaryName)
    {
        if (bytes.size() > MaximumTransferBytes || itemCount < 0) throw std::invalid_argument("Invalid transfer size or item count");
        auto transfer = std::make_unique<OutgoingTransfer>();
        transfer->Type = type;
        transfer->Memory = std::make_shared<std::vector<std::byte>>(bytes.begin(), bytes.end());
        transfer->TotalBytes = static_cast<std::int64_t>(bytes.size());
        transfer->TotalChunks = AuxTransferChunkCount(bytes.size());
        transfer->Summary = ToUtf8(summaryName);
        if (transfer->Summary.size() > 200) throw std::invalid_argument("Transfer summary is too long");
        transfer->ItemCount = itemCount;
        std::scoped_lock lock(mutex_);
        if (type == AuxTransferType::FileClipboard ? !ReadFeaturesLocked().AllowsClipboardFrame(true, bytes)
                                                   : !CanSendPayloadLocked(type))
            throw std::runtime_error("Transfer channel is stopped or the feature is disabled");
        transfer->Id = nextTransferId_;
        nextTransferId_ += 2;
        if (nextTransferId_ == 0) nextTransferId_ = isController_ ? 1u : 2u;
        const auto id = transfer->Id;
        outgoing_.emplace(id, std::move(transfer));
        changed_.notify_all();
        return id;
    }

    bool AuxTransferChannel::SendDesktopWallpaper(std::span<std::uint8_t const> imageBytes)
    {
        if (imageBytes.empty() || imageBytes.size() > MaxDesktopWallpaperBytes) return false;
        try
        {
            SendMemory(AuxTransferType::DesktopWallpaper, std::as_bytes(imageBytes), 1, L"wallpaper.jpg");
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    std::uint32_t AuxTransferChannel::SendPortPacket(std::span<std::byte const> packet)
    {
        if (packet.size() < 5 || packet.size() > MaxPortPacketBytes) throw std::invalid_argument("Invalid port mapping packet");
        return SendMemory(AuxTransferType::PortMapping, packet, 1, L"Port mapping");
    }

    std::uint32_t AuxTransferChannel::SendWorkspaceControl(std::span<std::byte const> packet)
    {
        if (packet.size() < 5 || packet.size() > MaxPortPacketBytes) throw std::invalid_argument("Invalid workspace control packet");
        return SendMemory(AuxTransferType::FileWorkspaceControl, packet, 1, L"File workspace");
    }

    std::uint32_t AuxTransferChannel::SendFileClipboard(std::span<std::byte const> message)
    {
        if (message.size() < 9 || message.size() > 4 * 1024 * 1024 + 41)
            throw std::invalid_argument("Invalid file clipboard message");
        return SendMemory(AuxTransferType::FileClipboard, message, message[0] == std::byte{1} ? 1 : 0, L"");
    }

    std::uint32_t AuxTransferChannel::SendFileBatch(std::span<std::filesystem::path const> sources,
                                                    std::int64_t maxTotalBytes)
    {
        return SendFileBatch(sources, maxTotalBytes, 0, true);
    }

    std::uint32_t AuxTransferChannel::SendFileBatch(std::span<std::filesystem::path const> sources,
                                                    std::int64_t maxTotalBytes, std::uint32_t clipboardRequestId, bool directUpload)
    {
        if (sources.empty() || maxTotalBytes < 0 || (clipboardRequestId && directUpload))
            throw std::invalid_argument("Invalid file batch");
        {
            std::scoped_lock lock(mutex_);
            if (!CanSendPayloadLocked(AuxTransferType::FileBatch)) throw std::runtime_error("File transfer is disabled");
            maxTotalBytes = std::min(maxTotalBytes, static_cast<std::int64_t>(std::min(localConfig_.MaxFileTransferMb, remoteConfig_->MaxFileTransferMb)) * 1024 * 1024);
        }
        using namespace winrt::Windows::Data::Json;
        JsonArray roots;
        JsonArray items;
        std::vector<std::pair<std::filesystem::path, std::uint64_t>> files;
        std::unordered_set<std::wstring> usedRoots;
        std::uint64_t totalBytes{};
        std::wstring firstName;
        int rootCount{};

        auto uniqueRoot = [&usedRoots](std::wstring name)
            {
                std::wstring folded = name;
                std::ranges::transform(folded, folded.begin(), [](wchar_t c)
                                       {
                                           return static_cast<wchar_t>(std::towupper(c));
                                       });
                if (usedRoots.insert(folded).second) return name;
                const auto extension = std::filesystem::path(name).extension().native();
                const auto stem = std::filesystem::path(name).stem().native();
                for (int suffix = 2; suffix < 10000; ++suffix)
                {
                    auto candidate = stem + L" (" + std::to_wstring(suffix) + L")" + extension;
                    folded = candidate;
                    std::ranges::transform(folded, folded.begin(), [](wchar_t c)
                                           {
                                               return static_cast<wchar_t>(std::towupper(c));
                                           });
                    if (usedRoots.insert(folded).second && IsPortableWorkspaceName(candidate)) return candidate;
                }
                throw std::runtime_error("Too many duplicate file batch names");
            };
        auto appendItem = [&items](std::wstring const& relative, std::uint64_t size, bool directory)
            {
                winrt::Windows::Data::Json::JsonObject item;
                item.Insert(L"rel", JsonValue::CreateStringValue(relative));
                item.Insert(L"size", JsonValue::CreateNumberValue(static_cast<double>(size)));
                item.Insert(L"dir", JsonValue::CreateBooleanValue(directory));
                items.Append(item);
            };

        for (auto const& rawSource : sources)
        {
            auto source = std::filesystem::weakly_canonical(rawSource);
            const auto attributes = GetFileAttributesW(source.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) != 0)
                throw std::runtime_error("File batch source is unavailable or unsafe");
            auto rootName = uniqueRoot(source.filename().native());
            if (!IsPortableWorkspaceName(rootName)) throw std::runtime_error("File batch contains an invalid name");
            roots.Append(JsonValue::CreateStringValue(rootName));
            ++rootCount;
            if (firstName.empty()) firstName = rootName;
            if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
            {
                const auto size = std::filesystem::file_size(source);
                if (size > static_cast<std::uint64_t>(maxTotalBytes) - std::min(totalBytes, static_cast<std::uint64_t>(maxTotalBytes)))
                    throw std::runtime_error("File batch exceeds the transfer size limit");
                totalBytes += size;
                appendItem(rootName, size, false);
                files.emplace_back(std::move(source), size);
                continue;
            }

            appendItem(rootName, 0, true);
            std::vector<std::pair<std::filesystem::path, std::wstring>> directories{ { source, rootName } };
            while (!directories.empty())
            {
                auto [current, prefix] = std::move(directories.back());
                directories.pop_back();
                std::error_code error;
                for (std::filesystem::directory_iterator iterator(current, error), end; iterator != end; iterator.increment(error))
                {
                    if (error) throw std::runtime_error("File batch directory enumeration failed");
                    const auto child = iterator->path();
                    const auto childAttributes = GetFileAttributesW(child.c_str());
                    if (childAttributes == INVALID_FILE_ATTRIBUTES ||
                        (childAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) != 0) continue;
                    const auto leaf = child.filename().native();
                    if (!IsPortableWorkspaceName(leaf)) throw std::runtime_error("File batch contains an invalid path");
                    const auto relative = prefix + L"/" + leaf;
                    if ((childAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                    {
                        appendItem(relative, 0, true);
                        directories.emplace_back(child, relative);
                    }
                    else
                    {
                        const auto size = iterator->file_size(error);
                        if (error || size > static_cast<std::uint64_t>(maxTotalBytes) -
                            std::min(totalBytes, static_cast<std::uint64_t>(maxTotalBytes)))
                            throw std::runtime_error("File batch exceeds the transfer size limit");
                        totalBytes += size;
                        appendItem(relative, size, false);
                        files.emplace_back(child, size);
                    }
                }
                if (error) throw std::runtime_error("File batch directory enumeration failed");
            }
        }

        if (items.Size() == 0) throw std::runtime_error("File batch is empty");
        JsonObject manifest;
        manifest.Insert(L"roots", roots);
        manifest.Insert(L"items", items);
        auto manifestUtf8 = winrt::to_string(manifest.Stringify());
        if (manifestUtf8.size() > 4 * 1024 * 1024) throw std::runtime_error("File batch manifest is too large");
        const auto totalLength = 4ull + manifestUtf8.size() + totalBytes;
        if (totalLength > MaximumTransferBytes)
            throw std::runtime_error("File batch exceeds the transfer size limit");

        auto batchPath = MakeTransferPath();
        try
        {
            std::ofstream output(batchPath, std::ios::binary | std::ios::trunc);
            if (!output) throw std::runtime_error("Unable to create file batch staging data");
            const auto manifestLength = static_cast<std::uint32_t>(manifestUtf8.size());
            for (unsigned shift = 0; shift < 32; shift += 8)
                output.put(static_cast<char>((manifestLength >> shift) & 0xff));
            output.write(manifestUtf8.data(), static_cast<std::streamsize>(manifestUtf8.size()));
            std::array<char, 128 * 1024> buffer{};
            for (auto const& [path, size] : files)
            {
                std::ifstream input(path, std::ios::binary);
                if (!input) throw std::runtime_error("Unable to reopen a file batch source");
                std::uint64_t remaining = size;
                while (remaining)
                {
                    const auto request = static_cast<std::streamsize>(std::min<std::uint64_t>(remaining, buffer.size()));
                    input.read(buffer.data(), request);
                    if (input.gcount() != request) throw std::runtime_error("A file batch source changed while sending");
                    output.write(buffer.data(), request);
                    if (!output) throw std::runtime_error("Unable to stage file batch data");
                    remaining -= static_cast<std::uint64_t>(request);
                }
                if (std::filesystem::file_size(path) != size) throw std::runtime_error("A file batch source changed while sending");
            }
            output.flush();
            if (!output) throw std::runtime_error("Unable to finish file batch staging data");
        }
        catch (...)
        {
            std::error_code ignored;
            std::filesystem::remove(batchPath, ignored);
            throw;
        }

        auto transfer = std::make_unique<OutgoingTransfer>();
        transfer->Type = AuxTransferType::FileBatch;
        transfer->Source = batchPath;
        transfer->Input.open(batchPath, std::ios::binary);
        if (!transfer->Input)
        {
            std::filesystem::remove(batchPath); throw std::runtime_error("Unable to open staged file batch");
        }
        transfer->RemoveSourceWhenDone = true;
        transfer->TotalBytes = static_cast<std::int64_t>(totalLength);
        transfer->TotalChunks = AuxTransferChunkCount(totalLength);
        transfer->Summary = ToUtf8(rootCount == 1 ? firstName : firstName + L" (+" + std::to_wstring(rootCount - 1) + L")");
        transfer->ItemCount = rootCount;
        transfer->ClipboardRequestId = clipboardRequestId;
        transfer->DirectUpload = directUpload;
        {
            std::scoped_lock lock(mutex_);
            if (!CanSendPayloadLocked(transfer->Type)) throw std::runtime_error("Transfer channel is stopped or the feature is disabled");
            transfer->Id = nextTransferId_;
            nextTransferId_ += 2;
            if (nextTransferId_ == 0) nextTransferId_ = isController_ ? 1u : 2u;
            const auto id = transfer->Id;
            outgoing_.emplace(id, std::move(transfer));
            changed_.notify_all();
            return id;
        }
    }

    bool AuxTransferChannel::SendPacket(std::vector<std::byte> const& packet) noexcept
    {
        try
        {
            return sendRaw_ && sendRaw_(packet);
        }
        catch (...)
        {
            return false;
        }
    }

    void AuxTransferChannel::HandleIncomingPacket(std::span<std::byte const> bytes)
    {
        auto message = DecodeAuxTransferPacket(bytes);
        if (!message) return;
        if (workspaceOnly_ &&
            (std::holds_alternative<AuxFeatureConfigPacket>(*message) ||
             std::holds_alternative<AuxFeatureConfigAckPacket>(*message))) return;
        Receive(*message);
    }

    std::optional<AuxTransferState> AuxTransferChannel::TakeTransferResult(std::uint32_t transferId)
    {
        std::scoped_lock lock(mutex_);
        if (outgoing_.contains(transferId)) return std::nullopt;
        auto receipt = completedOutgoing_.extract(transferId);
        return receipt ? receipt.mapped().first : AuxTransferState::Failed;
    }

    bool AuxTransferChannel::WaitForTransfer(std::uint32_t transferId, std::stop_token cancellation,
                                             std::chrono::milliseconds timeout)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        std::unique_lock lock(mutex_);
        for (;;)
        {
            if (auto completed = completedOutgoing_.find(transferId); completed != completedOutgoing_.end())
            {
                const bool succeeded = completed->second.first == AuxTransferState::Completed;
                completedOutgoing_.erase(completed);
                return succeeded;
            }
            if (cancellation.stop_requested() || stopped_ || !outgoing_.contains(transferId) ||
                std::chrono::steady_clock::now() >= deadline) return false;
            changed_.wait_until(lock, std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(50)));
        }
    }

    void AuxTransferChannel::Receive(AuxTransferMessage const& message)
    {
        if (auto configPacket = std::get_if<AuxFeatureConfigPacket>(&message))
        {
            bool accept;
            std::optional<AuxClipboardPeer> reply;
            {
                std::scoped_lock lock(mutex_);
                if (configPacket->Sequence == 0 || configPacket->Sequence < lastRemoteConfigSequence_) return;
                if (configPacket->Sequence > lastRemoteConfigSequence_)
                {
                    lastRemoteConfigSequence_ = configPacket->Sequence;
                    remoteConfig_ = configPacket->Config;
                }
                ApplyClipboardPeerLocked(configPacket->Clipboard);
                accept = isController_ || hostAllowsFileTransfer_;
                reply = LocalClipboardLocked();
            }
            RefreshClipboardFilePolicy();
            SendPacket(EncodeAuxFeatureConfigAckPacket(configPacket->Sequence, accept, reply));
        }
        else if (auto configAck = std::get_if<AuxFeatureConfigAckPacket>(&message))
        {
            {
                std::scoped_lock lock(mutex_);
                if (!pendingConfigSequence_ || configAck->Sequence != pendingConfigSequence_) return;
                ackedConfigSequence_ = configAck->Sequence;
                ApplyClipboardPeerLocked(configAck->Clipboard);
                if (isController_) remoteHostFileTransferAllowed_ = configAck->HostAllowsFileTransfer;
            }
            RefreshClipboardFilePolicy();
        }
        else if (auto startPacket = std::get_if<AuxTransferStartPacket>(&message)) ReceiveStart(*startPacket);
        else if (auto chunkPacket = std::get_if<AuxTransferChunkPacket>(&message)) ReceiveChunk(*chunkPacket);
        else if (auto startAck = std::get_if<AuxTransferStartAckPacket>(&message))
        {
            std::optional<AuxTransferProgress> progress;
            {
                std::scoped_lock lock(mutex_);
                auto found = outgoing_.find(startAck->TransferId);
                if (found == outgoing_.end()) return;
                if (!startAck->Accepted)
                {
                    progress = AuxTransferProgress{ true, found->second->Type, FromUtf8(found->second->Summary),
                        found->second->ItemCount, 0, found->second->TotalBytes, AuxTransferState::Rejected, startAck->Reason };
                    completedOutgoing_[startAck->TransferId] = { AuxTransferState::Rejected, std::chrono::steady_clock::now() };
                    outgoing_.erase(found);
                }
                else
                {
                    found->second->Accepted = true;
                    found->second->LastActivity = std::chrono::steady_clock::now();
                }
            }
            changed_.notify_all();
            if (progress) RaiseProgress(std::move(*progress));
        }
        else if (auto ack = std::get_if<AuxTransferAckPacket>(&message))
        {
            std::optional<AuxTransferProgress> progress;
            const bool completed = ack->Complete;
            std::function<void(std::int64_t)> fileProgress;
            std::int64_t progressBytes{};
            {
                std::scoped_lock lock(mutex_);
                auto found = outgoing_.find(ack->TransferId);
                if (found == outgoing_.end()) return;
                auto& transfer = *found->second;
                transfer.LastActivity = std::chrono::steady_clock::now();
                fileProgress = transfer.Progress;
                for (auto it = transfer.InFlight.begin(); it != transfer.InFlight.end();)
                {
                    bool acked = it->first < ack->BaseSequence;
                    if (!acked && it->first > ack->BaseSequence && it->first <= ack->BaseSequence + 64)
                        acked = (ack->SackMask & (1ull << (it->first - ack->BaseSequence - 1))) != 0;
                    if (acked)
                    {
                        const auto begin = static_cast<std::uint64_t>(it->first) * AuxTransferChunkPayloadSize;
                        transfer.AcknowledgedBytes += std::min<std::uint64_t>(it->second.Payload.size(),
                                                                              static_cast<std::uint64_t>(transfer.TotalBytes) - std::min(begin, static_cast<std::uint64_t>(transfer.TotalBytes)));
                        it = transfer.InFlight.erase(it);
                    }
                    else ++it;
                }
                progressBytes = completed ? transfer.TotalBytes : static_cast<std::int64_t>(transfer.AcknowledgedBytes);
                if (ack->Complete)
                {
                    const bool superseded = ack->Superseded && (transfer.Type == AuxTransferType::FileClipboard ||
                        transfer.Type == AuxTransferType::ClipboardRaw);
                    progress = AuxTransferProgress{ true, transfer.Type, FromUtf8(transfer.Summary), transfer.ItemCount,
                        transfer.TotalBytes, transfer.TotalBytes, superseded ? AuxTransferState::Cancelled : AuxTransferState::Completed };
                    outgoing_.erase(found);
                    completedOutgoing_[ack->TransferId] = { progress->State, std::chrono::steady_clock::now() };
                    changed_.notify_all();
                }
                else progress = AuxTransferProgress{ true, transfer.Type, FromUtf8(transfer.Summary), transfer.ItemCount,
                    static_cast<std::int64_t>(transfer.AcknowledgedBytes), transfer.TotalBytes, AuxTransferState::Progress };
            }
            if (progress) RaiseProgress(std::move(*progress));
            if (fileProgress) fileProgress(progressBytes);
            if (!completed) changed_.notify_all();
        }
        else if (auto cancelPacket = std::get_if<AuxTransferCancelPacket>(&message))
        {
            std::optional<AuxTransferProgress> progress;
            {
                std::scoped_lock lock(mutex_);
                if (auto outgoing = outgoing_.find(cancelPacket->TransferId); outgoing != outgoing_.end())
                {
                    progress = AuxTransferProgress{ true, outgoing->second->Type, FromUtf8(outgoing->second->Summary),
                        outgoing->second->ItemCount, 0, outgoing->second->TotalBytes, AuxTransferState::Cancelled, cancelPacket->Reason };
                    completedOutgoing_[cancelPacket->TransferId] = { AuxTransferState::Cancelled, std::chrono::steady_clock::now() };
                    outgoing_.erase(outgoing);
                }
                if (auto incoming = incoming_.find(cancelPacket->TransferId); incoming != incoming_.end())
                {
                    std::error_code ignored;
                    incoming->second->Output.close();
                    std::filesystem::remove(incoming->second->StagingPath, ignored);
                    incoming_.erase(incoming);
                }
            }
            changed_.notify_all();
            if (progress) RaiseProgress(std::move(*progress));
        }
    }

    void AuxTransferChannel::ReceiveStart(AuxTransferStartPacket const& packet)
    {
        if (workspaceOnly_ && packet.Type != AuxTransferType::FileWorkspaceControl &&
            packet.Type != AuxTransferType::FileWorkspaceData)
        {
            SendPacket(EncodeAuxTransferStartAckPacket(packet.TransferId, false, AuxTransferRejectReason::Disabled));
            return;
        }
        auto reject = AuxTransferRejectReason::None;
        const auto count = packet.TotalBytes < 0 ? 0 : AuxTransferChunkCount(static_cast<std::uint64_t>(packet.TotalBytes));
        if (packet.TransferId == 0 || packet.TotalBytes < 0 || packet.ItemCount < 0 ||
            static_cast<std::uint64_t>(packet.TotalBytes) > MaximumTransferBytes ||
            count != packet.TotalChunks || count > std::numeric_limits<std::uint32_t>::max()) reject = AuxTransferRejectReason::IoError;

        IncomingClipboardSequence sequenceHandler;
        {
            std::scoped_lock lock(mutex_);
            sequenceHandler = incomingClipboardSequence_;
        }

        if (reject == AuxTransferRejectReason::None && packet.Type == AuxTransferType::FileBatch && packet.ClipboardRequestId)
            reject = AuxTransferRejectReason::Cancelled;

        std::optional<std::uint32_t> clipboardSequence;
        const bool clipboardRelated = (IsClipboardPayload(packet.Type) && packet.Type != AuxTransferType::FileClipboard) ||
            (packet.Type == AuxTransferType::FileClipboard && packet.ItemCount == 1) || packet.Type == AuxTransferType::FileBatch;
        if (reject == AuxTransferRejectReason::None && clipboardRelated)
        {
            try
            {
                clipboardSequence = sequenceHandler ? sequenceHandler() :
                    std::optional<std::uint32_t>{ ClipboardService::SequenceNumber() };
                if (IsClipboardPayload(packet.Type) && !clipboardSequence)
                    reject = AuxTransferRejectReason::Cancelled;
            }
            catch (...)
            {
                reject = AuxTransferRejectReason::Cancelled;
            }
        }

        bool duplicate{};
        std::optional<IncomingReceipt> receipt;
        {
            std::scoped_lock lock(mutex_);
            if (stopped_) reject = AuxTransferRejectReason::Cancelled;
            else if (packet.Type == AuxTransferType::DesktopWallpaper && !isController_)
                reject = AuxTransferRejectReason::DirectionNotAllowed;
            else if (packet.Type == AuxTransferType::DesktopWallpaper && packet.TotalBytes > static_cast<std::int64_t>(MaxDesktopWallpaperBytes))
                reject = AuxTransferRejectReason::TooLarge;
            else if ((packet.Type == AuxTransferType::ClipboardText || packet.Type == AuxTransferType::ClipboardImage) &&
                     (!localConfig_.SharedClipboardEnabled || packet.TotalBytes > static_cast<std::int64_t>(localConfig_.MaxClipboardMb) * 1024 * 1024))
                reject = AuxTransferRejectReason::Disabled;
            else if ((packet.Type == AuxTransferType::FileBatch ||
                      packet.Type == AuxTransferType::DesktopWallpaper || packet.Type == AuxTransferType::FileWorkspaceData) &&
                     (!localConfig_.FileTransferEnabled || !CanReceive(localConfig_, isController_) ||
                      (!isController_ && !hostAllowsFileTransfer_) ||
                      packet.TotalBytes > static_cast<std::int64_t>(localConfig_.MaxFileTransferMb) * 1024 * 1024))
                reject = AuxTransferRejectReason::DirectionNotAllowed;
            else if ((packet.Type == AuxTransferType::PortMapping || packet.Type == AuxTransferType::FileWorkspaceControl) &&
                     packet.TotalBytes > MaxPortPacketBytes) reject = AuxTransferRejectReason::TooLarge;
            else if (packet.Type == AuxTransferType::ClipboardRaw &&
                     (!rawClipboardReceived_ || !ReadFeaturesLocked().CanExchangeRawClipboard() ||
                      packet.TotalBytes <= 36 || packet.TotalBytes > static_cast<std::int64_t>(ReadFeaturesLocked().ClipboardLimit()) + 32804))
                reject = AuxTransferRejectReason::TooLarge;
            else if (packet.Type == AuxTransferType::FileClipboard &&
                     (!ReadFeaturesLocked().AcceptsClipboardStart(packet.ItemCount, packet.TotalBytes) ||
                      packet.TotalBytes < 9 || packet.TotalBytes > 4 * 1024 * 1024 + 41))
                reject = AuxTransferRejectReason::Disabled;
            else if ((packet.Type == AuxTransferType::ClipboardRaw || packet.Type == AuxTransferType::FileClipboard) &&
                     !incoming_.contains(packet.TransferId) &&
                     std::ranges::count_if(incoming_, [&](auto const& entry) { return entry.second->Start.Type == packet.Type; }) >=
                         (packet.Type == AuxTransferType::ClipboardRaw ? 3 : 8))
                reject = AuxTransferRejectReason::Cancelled;
            else if (packet.Type == AuxTransferType::FileWorkspaceData && packet.WorkspaceGrant == 0)
                reject = AuxTransferRejectReason::Cancelled;
            duplicate = incoming_.contains(packet.TransferId);
            if (auto done = completedIncoming_.find(packet.TransferId); done != completedIncoming_.end())
                receipt = done->second;
            if (reject == AuxTransferRejectReason::None && packet.Type == AuxTransferType::ClipboardRaw &&
                (!latestIncomingClipboard_ || static_cast<std::int32_t>(packet.TransferId - latestIncomingClipboard_) > 0))
                latestIncomingClipboard_ = packet.TransferId;
        }
        if (receipt)
        {
            SendPacket(EncodeAuxTransferStartAckPacket(packet.TransferId, !receipt->Failed,
                receipt->Failed ? AuxTransferRejectReason::IoError : AuxTransferRejectReason::None));
            if (!receipt->Failed)
                SendPacket(EncodeAuxTransferAckPacket(packet.TransferId, static_cast<std::uint32_t>(receipt->Chunks),
                    0, true, receipt->Superseded));
            return;
        }
        if (duplicate)
        {
            SendPacket(EncodeAuxTransferStartAckPacket(packet.TransferId, true, AuxTransferRejectReason::None)); return;
        }
        if (reject != AuxTransferRejectReason::None)
        {
            SendPacket(EncodeAuxTransferStartAckPacket(packet.TransferId, false, reject));
            RaiseProgress({ false, packet.Type, FromUtf8(packet.SummaryUtf8), packet.ItemCount, 0,
                packet.TotalBytes, AuxTransferState::Rejected, reject });
            return;
        }
        if (packet.Type == AuxTransferType::FileWorkspaceData)
        {
            IncomingFileStarted handler;
            {
                std::scoped_lock lock(mutex_); handler = incomingFileStarted_;
            }
            if (!handler || !handler(packet.WorkspaceGrant, packet.TotalBytes))
            {
                SendPacket(EncodeAuxTransferStartAckPacket(packet.TransferId, false, AuxTransferRejectReason::Cancelled));
                return;
            }
        }
        auto incoming = std::make_unique<IncomingTransfer>();
        incoming->Start = packet;
        incoming->ClipboardSequenceAtStart = clipboardSequence;
        std::filesystem::path stagingPath;
        const auto discardStaging = [&]
        {
            if (incoming) incoming->Output.close();
            if (!stagingPath.empty())
            {
                std::error_code ignored;
                std::filesystem::remove(stagingPath, ignored);
            }
        };
        try
        {
            stagingPath = MakeTransferPath();
            incoming->StagingPath = stagingPath;
            incoming->Output.open(stagingPath, std::ios::binary | std::ios::trunc);
            if (!incoming->Output) throw std::runtime_error("Could not open transfer staging file");
        }
        catch (...)
        {
            discardStaging();
            SendPacket(EncodeAuxTransferStartAckPacket(packet.TransferId, false, AuxTransferRejectReason::IoError));
            return;
        }
        bool stored{};
        {
            std::scoped_lock lock(mutex_);
            stored = !stopped_ && incoming_.emplace(packet.TransferId, std::move(incoming)).second;
        }
        if (!stored)
        {
            discardStaging();
            SendPacket(EncodeAuxTransferStartAckPacket(packet.TransferId, false, AuxTransferRejectReason::Cancelled));
            return;
        }
        SendPacket(EncodeAuxTransferStartAckPacket(packet.TransferId, true, AuxTransferRejectReason::None));
        RaiseProgress({ false, packet.Type, FromUtf8(packet.SummaryUtf8), packet.ItemCount, 0,
            packet.TotalBytes, AuxTransferState::Started });
        if (packet.TotalChunks == 0)
        {
            std::filesystem::path path;
            Received handler;
            {
                std::scoped_lock lock(mutex_);
                auto found = incoming_.find(packet.TransferId);
                if (found == incoming_.end()) return;
                found->second->Output.close();
                path = found->second->StagingPath;
                incoming_.erase(found);
                handler = received_;
            }
            bool delivered{};
            try
            {
                delivered = handler && handler(packet.Type, path, FromUtf8(packet.SummaryUtf8), packet.ItemCount,
                                               packet.WorkspaceGrant, packet.ClipboardRequestId, packet.DirectUpload, clipboardSequence);
            }
            catch (...)
            {
            }
            if (delivered)
            {
                {
                    std::scoped_lock lock(mutex_); completedIncoming_[packet.TransferId] = { 0, std::chrono::steady_clock::now() };
                }
                SendPacket(EncodeAuxTransferAckPacket(packet.TransferId, 0, 0, true));
                RaiseProgress({ false, packet.Type, FromUtf8(packet.SummaryUtf8), packet.ItemCount, 0,
                    packet.TotalBytes, AuxTransferState::Completed });
            }
            else
            {
                std::error_code ignored;
                std::filesystem::remove(path, ignored);
                SendPacket(EncodeAuxTransferCancelPacket(packet.TransferId, AuxTransferRejectReason::IoError));
            }
        }
    }

    void AuxTransferChannel::ReceiveChunk(AuxTransferChunkPacket const& packet)
    {
        if (AuxTransferCrc32(packet.Payload) != packet.Crc32) return;
        std::optional<IncomingReceipt> receipt;
        {
            std::scoped_lock lock(mutex_);
            if (auto done = completedIncoming_.find(packet.TransferId); done != completedIncoming_.end())
                receipt = done->second;
        }
        if (receipt)
        {
            if (receipt->Failed) SendPacket(EncodeAuxTransferCancelPacket(packet.TransferId, AuxTransferRejectReason::IoError));
            else SendPacket(EncodeAuxTransferAckPacket(packet.TransferId, static_cast<std::uint32_t>(receipt->Chunks),
                0, true, receipt->Superseded));
            return;
        }
        std::optional<AuxTransferProgress> progress;
        bool complete{};
        std::filesystem::path completedPath;
        AuxTransferType completedType{};
        std::wstring completedSummary;
        std::int32_t completedCount{};
        std::int64_t completedTotalBytes{};
        bool deliverAsSmallPacket{};
        std::uint32_t completedGrant{};
        std::uint32_t completedClipboardRequestId{};
        bool completedDirectUpload{};
        std::optional<std::uint32_t> completedClipboardSequence;
        std::uint32_t ackBase{};
        std::uint64_t sack{};
        {
            std::scoped_lock lock(mutex_);
            auto found = incoming_.find(packet.TransferId);
            if (found == incoming_.end()) return;
            auto& transfer = *found->second;
            const auto index = ExpandAuxTransferChunkIndex(packet.Sequence, static_cast<std::int64_t>(transfer.BaseSequence));
            if (index < 0 || static_cast<std::uint64_t>(index) >= transfer.Start.TotalChunks) return;
            const auto expectedSize = std::min<std::uint64_t>(AuxTransferChunkPayloadSize,
                                                              static_cast<std::uint64_t>(transfer.Start.TotalBytes) - static_cast<std::uint64_t>(index) * AuxTransferChunkPayloadSize);
            if (packet.Payload.size() != expectedSize)
            {
                SendPacket(EncodeAuxTransferCancelPacket(packet.TransferId, AuxTransferRejectReason::IoError));
                return;
            }
            if (static_cast<std::uint64_t>(index) < transfer.BaseSequence)
            {
                SendPacket(EncodeAuxTransferAckPacket(packet.TransferId, static_cast<std::uint32_t>(transfer.BaseSequence), 0, false));
                return;
            }
            if (static_cast<std::uint64_t>(index) == transfer.BaseSequence)
            {
                transfer.Output.write(reinterpret_cast<char const*>(packet.Payload.data()), static_cast<std::streamsize>(packet.Payload.size()));
                if (!transfer.Output)
                {
                    SendPacket(EncodeAuxTransferCancelPacket(packet.TransferId, AuxTransferRejectReason::IoError)); return;
                }
                transfer.ReceivedBytes += packet.Payload.size();
                ++transfer.BaseSequence;
                for (;;)
                {
                    auto next = transfer.OutOfOrder.find(transfer.BaseSequence);
                    if (next == transfer.OutOfOrder.end()) break;
                    transfer.Output.write(reinterpret_cast<char const*>(next->second.data()), static_cast<std::streamsize>(next->second.size()));
                    if (!transfer.Output)
                    {
                        SendPacket(EncodeAuxTransferCancelPacket(packet.TransferId, AuxTransferRejectReason::IoError)); return;
                    }
                    transfer.ReceivedBytes += next->second.size();
                    transfer.OutOfOrder.erase(next);
                    ++transfer.BaseSequence;
                }
            }
            else if (static_cast<std::uint64_t>(index) - transfer.BaseSequence < 64)
                transfer.OutOfOrder.try_emplace(static_cast<std::uint64_t>(index), packet.Payload);
            for (auto const& [sequence, payload] : transfer.OutOfOrder)
                if (sequence > transfer.BaseSequence && sequence <= transfer.BaseSequence + 64)
                    sack |= 1ull << (sequence - transfer.BaseSequence - 1);
            complete = transfer.BaseSequence == transfer.Start.TotalChunks;
            ackBase = static_cast<std::uint32_t>(complete ? transfer.Start.TotalChunks : transfer.BaseSequence);
            if (complete)
            {
                transfer.Output.flush();
                transfer.Output.close();
                if (transfer.ReceivedBytes != static_cast<std::uint64_t>(transfer.Start.TotalBytes))
                {
                    SendPacket(EncodeAuxTransferCancelPacket(packet.TransferId, AuxTransferRejectReason::IoError));
                    return;
                }
                completedPath = transfer.StagingPath;
                completedType = transfer.Start.Type;
                completedSummary = FromUtf8(transfer.Start.SummaryUtf8);
                completedCount = transfer.Start.ItemCount;
                completedTotalBytes = transfer.Start.TotalBytes;
                completedGrant = transfer.Start.WorkspaceGrant;
                completedClipboardRequestId = transfer.Start.ClipboardRequestId;
                completedDirectUpload = transfer.Start.DirectUpload;
                completedClipboardSequence = transfer.ClipboardSequenceAtStart;
                deliverAsSmallPacket = transfer.Start.Type == AuxTransferType::PortMapping ||
                    transfer.Start.Type == AuxTransferType::FileWorkspaceControl || transfer.Start.Type == AuxTransferType::FileClipboard ||
                    transfer.Start.Type == AuxTransferType::ClipboardRaw;
                incoming_.erase(found);
            }
            else progress = AuxTransferProgress{ false, transfer.Start.Type, FromUtf8(transfer.Start.SummaryUtf8),
                transfer.Start.ItemCount, static_cast<std::int64_t>(transfer.ReceivedBytes), transfer.Start.TotalBytes,
                AuxTransferState::Progress };
        }
        if (!complete)
        {
            SendPacket(EncodeAuxTransferAckPacket(packet.TransferId, ackBase, sack, false));
            if (progress) RaiseProgress(std::move(*progress));
            return;
        }

        Received handler;
        SmallPacketReceived smallHandler;
        RawClipboardReceived rawHandler;
        bool superseded{};
        {
            std::scoped_lock lock(mutex_);
            if (completedType == AuxTransferType::ClipboardRaw)
            {
                rawHandler = rawClipboardReceived_;
                superseded = packet.TransferId != latestIncomingClipboard_;
            }
            else if (deliverAsSmallPacket) smallHandler = smallPacketReceived_;
            else handler = received_;
        }
        bool delivered = true;
        auto deliver = [&]
            {
                try
                {
                    if (deliverAsSmallPacket)
                    {
                        const auto size = std::filesystem::file_size(completedPath);
                        const auto limit = completedType == AuxTransferType::FileClipboard ? 4 * 1024 * 1024 + 41 :
                            completedType == AuxTransferType::ClipboardRaw ? 64 * 1024 * 1024 + 32804 : MaxPortPacketBytes;
                        if (size > limit || (!smallHandler && !rawHandler)) return false;
                        std::ifstream input(completedPath, std::ios::binary);
                        std::vector<std::byte> payload(static_cast<std::size_t>(size));
                        input.read(reinterpret_cast<char*>(payload.data()), static_cast<std::streamsize>(payload.size()));
                        if (input.gcount() != static_cast<std::streamsize>(payload.size())) return false;
                        if (rawHandler)
                        {
                            if (superseded || !completedClipboardSequence) { superseded = true; return true; }
                            const auto result = rawHandler(payload, *completedClipboardSequence);
                            superseded = result == AuxTransferState::Cancelled;
                            return superseded || result == AuxTransferState::Completed;
                        }
                        if (completedType == AuxTransferType::FileClipboard && !ReadFeatures().AllowsClipboardFrame(false, payload)) return false;
                        return smallHandler(completedType, std::move(payload), completedClipboardSequence);
                    }
                    return handler && handler(completedType, completedPath, completedSummary, completedCount, completedGrant,
                                              completedClipboardRequestId, completedDirectUpload, completedClipboardSequence);
                }
                catch (...)
                {
                    return false;
                }
            };
        const bool requireDeliveryBeforeAck = completedType == AuxTransferType::FileWorkspaceData ||
            completedType == AuxTransferType::ClipboardRaw || completedType == AuxTransferType::FileClipboard;
        if (requireDeliveryBeforeAck) delivered = deliver();
        if (delivered)
        {
            {
                std::scoped_lock lock(mutex_);
                completedIncoming_[packet.TransferId] = { ackBase, std::chrono::steady_clock::now(), superseded, false };
            }
            SendPacket(EncodeAuxTransferAckPacket(packet.TransferId, ackBase, 0, true, superseded));
            if (!requireDeliveryBeforeAck) delivered = deliver();
        }
        else
        {
            {
                std::scoped_lock lock(mutex_);
                completedIncoming_[packet.TransferId] = { ackBase, std::chrono::steady_clock::now(), false, true };
            }
            SendPacket(EncodeAuxTransferCancelPacket(packet.TransferId, AuxTransferRejectReason::IoError));
        }
        if (deliverAsSmallPacket || !delivered)
        {
            std::error_code ignored;
            std::filesystem::remove(completedPath, ignored);
        }
        if (delivered)
            RaiseProgress({ false, completedType, completedSummary, completedCount, completedTotalBytes,
                completedTotalBytes, superseded ? AuxTransferState::Cancelled : AuxTransferState::Completed });
        else RaiseProgress({ false, completedType, completedSummary, completedCount, 0, 0,
            AuxTransferState::Failed, AuxTransferRejectReason::IoError });
    }

    void AuxTransferChannel::Pump(std::stop_token stopToken)
    {
        while (!stopToken.stop_requested())
        {
            std::vector<std::vector<std::byte>> packets;
            std::vector<std::pair<std::uint32_t, std::vector<std::byte>>> clipboardPackets;
            std::vector<AuxTransferProgress> failed;
            const auto now = std::chrono::steady_clock::now();
            {
                std::unique_lock lock(mutex_);
                changed_.wait_for(lock, stopToken, std::chrono::milliseconds(15), [this]
                                  {
                                      return stopped_;
                                  });
                if (stopped_ || stopToken.stop_requested()) return;
                std::erase_if(completedIncoming_, [now](auto const& entry)
                              {
                                  return now - entry.second.Time >= IdleTimeout;
                              });
                std::erase_if(completedOutgoing_, [now](auto const& entry)
                              {
                                  return now - entry.second.second >= IdleTimeout;
                              });
                if (pendingConfigSequence_ != 0 && ackedConfigSequence_ != pendingConfigSequence_ &&
                    (configLastSent_.time_since_epoch().count() == 0 || now - configLastSent_ >= std::chrono::milliseconds(600)))
                {
                    packets.push_back(EncodeAuxFeatureConfigPacket(pendingConfigSequence_, localConfig_, LocalClipboardLocked()));
                    configLastSent_ = now;
                }
                for (auto it = outgoing_.begin(); it != outgoing_.end();)
                {
                    auto& transfer = *it->second;
                    if ((!transfer.Accepted && now - transfer.Created >= StartTimeout) ||
                        (transfer.Accepted && now - transfer.LastActivity >= IdleTimeout))
                    {
                        failed.push_back({ true, transfer.Type, FromUtf8(transfer.Summary), transfer.ItemCount,
                            static_cast<std::int64_t>(transfer.AcknowledgedBytes), transfer.TotalBytes, AuxTransferState::Failed,
                            AuxTransferRejectReason::IoError, L"transfer timeout" });
                        packets.push_back(EncodeAuxTransferCancelPacket(transfer.Id, AuxTransferRejectReason::IoError));
                        completedOutgoing_[transfer.Id] = { AuxTransferState::Failed, now };
                        it = outgoing_.erase(it);
                        continue;
                    }
                    const auto queuePacket = [&](std::vector<std::byte> packet)
                    {
                        if (transfer.Type == AuxTransferType::FileClipboard)
                            clipboardPackets.emplace_back(transfer.Id, std::move(packet));
                        else packets.push_back(std::move(packet));
                    };
                    if (!transfer.Accepted)
                    {
                        if (transfer.LastStart.time_since_epoch().count() == 0 || now - transfer.LastStart >= StartRetry)
                        {
                            AuxTransferStartPacket start{ transfer.Id, transfer.Type, transfer.TotalBytes,
                                static_cast<std::uint32_t>(transfer.TotalChunks), transfer.ItemCount, transfer.Summary,
                                transfer.ClipboardRequestId, transfer.WorkspaceGrant, transfer.DirectUpload };
                            queuePacket(EncodeAuxTransferStartPacket(start));
                            transfer.LastStart = now;
                        }
                        ++it;
                        continue;
                    }
                    const auto window = transfer.Type == AuxTransferType::FileWorkspaceData ? 1024u : IsClipboardPayload(transfer.Type) ? 64u : 256u;
                    while (transfer.NextSequence < transfer.TotalChunks && transfer.InFlight.size() < window)
                    {
                        const auto sequence = static_cast<std::uint32_t>(transfer.NextSequence++);
                        const auto offset = static_cast<std::uint64_t>(sequence) * AuxTransferChunkPayloadSize;
                        const auto size = static_cast<std::size_t>(std::min<std::uint64_t>(AuxTransferChunkPayloadSize,
                                                                                           static_cast<std::uint64_t>(transfer.TotalBytes) - offset));
                        ChunkState chunk;
                        chunk.Payload.resize(size);
                        if (transfer.Memory) std::ranges::copy(std::span(*transfer.Memory).subspan(static_cast<std::size_t>(offset), size), chunk.Payload.begin());
                        else
                        {
                            transfer.Input.clear();
                            transfer.Input.seekg(static_cast<std::streamoff>(offset));
                            transfer.Input.read(reinterpret_cast<char*>(chunk.Payload.data()), static_cast<std::streamsize>(size));
                            if (transfer.Input.gcount() != static_cast<std::streamsize>(size))
                            {
                                packets.push_back(EncodeAuxTransferCancelPacket(transfer.Id, AuxTransferRejectReason::IoError));
                                transfer.NextSequence = transfer.TotalChunks;
                                transfer.LastActivity = now - IdleTimeout;
                                break;
                            }
                        }
                        chunk.LastSent = now;
                        queuePacket(EncodeAuxTransferChunkPacket(transfer.Id, sequence, chunk.Payload));
                        transfer.InFlight.emplace(sequence, std::move(chunk));
                    }
                    for (auto& [sequence, chunk] : transfer.InFlight)
                    {
                        if (now - chunk.LastSent < ChunkRetry) continue;
                        queuePacket(EncodeAuxTransferChunkPacket(transfer.Id, sequence, chunk.Payload));
                        chunk.LastSent = now;
                        ++chunk.Retries;
                    }
                    ++it;
                }
            }
            for (auto const& packet : packets) SendPacket(packet);
            for (auto const& [id, packet] : clipboardPackets)
            {
                {
                    std::scoped_lock lock(mutex_);
                    const auto found = outgoing_.find(id);
                    if (found == outgoing_.end() || !found->second->Memory ||
                        !ReadFeaturesLocked().AllowsClipboardFrame(true, *found->second->Memory)) continue;
                }
                SendPacket(packet);
            }
            for (auto& progress : failed) RaiseProgress(std::move(progress));
            changed_.notify_all();
        }
    }

    void AuxTransferChannel::RaiseProgress(AuxTransferProgress progress)
    {
        ProgressChanged handler;
        {
            std::scoped_lock lock(mutex_); handler = progressChanged_;
        }
        if (handler) handler(progress);
    }

    void AuxTransferChannel::Cancel(std::uint32_t id, AuxTransferRejectReason reason)
    {
        std::optional<AuxTransferProgress> progress;
        {
            std::scoped_lock lock(mutex_);
            if (auto out = outgoing_.find(id); out != outgoing_.end())
            {
                progress = AuxTransferProgress{ true, out->second->Type, FromUtf8(out->second->Summary), out->second->ItemCount,
                    static_cast<std::int64_t>(out->second->AcknowledgedBytes), out->second->TotalBytes,
                    AuxTransferState::Cancelled, reason };
                completedOutgoing_[id] = { AuxTransferState::Cancelled, std::chrono::steady_clock::now() };
                outgoing_.erase(out);
            }
            if (auto in = incoming_.find(id); in != incoming_.end())
            {
                std::error_code ignored;
                in->second->Output.close();
                std::filesystem::remove(in->second->StagingPath, ignored);
                incoming_.erase(in);
            }
        }
        changed_.notify_all();
        SendPacket(EncodeAuxTransferCancelPacket(id, reason));
        if (progress) RaiseProgress(std::move(*progress));
    }

    void AuxTransferChannel::Stop() noexcept
    {
        {
            std::scoped_lock lock(mutex_);
            if (stopped_) return;
            stopped_ = true;
            for (auto const& [id, transfer] : outgoing_)
                completedOutgoing_[id] = { AuxTransferState::Cancelled, std::chrono::steady_clock::now() };
            for (auto const& [id, transfer] : incoming_)
            {
                std::error_code ignored;
                transfer->Output.close();
                std::filesystem::remove(transfer->StagingPath, ignored);
            }
            incoming_.clear();
            outgoing_.clear();
        }
        changed_.notify_all();
        pump_.request_stop();
        if (pump_.joinable()) pump_.join();
    }
}
