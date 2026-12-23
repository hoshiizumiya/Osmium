module;

#include <windows.h>
#include <winhttp.h>

#undef GetObject

module Osmium.Core.SignalingClient;

import std;
import Osmium.Core.AppVersionInfo;
import Osmium.Core.AccountModels;
import Osmium.Core.WakeOnLan;
import winrt.Windows.Data.Json;
import Osmium.Core.DeviceIdentity;
import Osmium.Core.OsmiumSettings;
import Osmium.Core.ServiceAutoStart;

namespace Osmium::Core
{
    namespace
    {
        struct UrlParts
        {
            std::wstring host;
            INTERNET_PORT port{};
            std::wstring path;
            bool secure{};
        };

        UrlParts ParseWebSocketUrl(std::wstring_view input)
        {
            std::wstring url(input);
            if (url.starts_with(L"https://")) url.replace(0, 8, L"wss://");
            else if (url.starts_with(L"http://")) url.replace(0, 7, L"ws://");
            if (url.starts_with(L"wss://")) url.replace(0, 6, L"https://");
            else if (url.starts_with(L"ws://")) url.replace(0, 5, L"http://");
            else url = L"https://" + url;

            std::wstring host(256, L'\0');
            std::wstring path(2048, L'\0');
            std::wstring extra(2048, L'\0');
            URL_COMPONENTS parts{};
            parts.dwStructSize = sizeof(parts);
            parts.lpszHostName = host.data();
            parts.dwHostNameLength = static_cast<DWORD>(host.size());
            parts.lpszUrlPath = path.data();
            parts.dwUrlPathLength = static_cast<DWORD>(path.size());
            parts.lpszExtraInfo = extra.data();
            parts.dwExtraInfoLength = static_cast<DWORD>(extra.size());
            if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &parts) || parts.dwHostNameLength == 0 ||
                (parts.nScheme != INTERNET_SCHEME_HTTPS && parts.nScheme != INTERNET_SCHEME_HTTP))
                throw std::invalid_argument("Invalid signaling URL");
            host.resize(parts.dwHostNameLength);
            path.resize(parts.dwUrlPathLength);
            path += std::wstring_view(extra.data(), parts.dwExtraInfoLength);
            if (path.empty()) path = L"/";
            return {std::move(host), parts.nPort, std::move(path), parts.nScheme == INTERNET_SCHEME_HTTPS};
        }

        std::string Utf8(std::wstring_view value)
        {
            if (value.empty()) return {};
            const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
            if (!size) throw std::system_error(GetLastError(), std::system_category());
            std::string result(static_cast<std::size_t>(size), '\0');
            if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
                result.data(), size, nullptr, nullptr)) throw std::system_error(GetLastError(), std::system_category());
            return result;
        }

        std::wstring Wide(std::string_view value)
        {
            if (value.empty()) return {};
            const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                static_cast<int>(value.size()), nullptr, 0);
            if (!size) throw std::system_error(GetLastError(), std::system_category());
            std::wstring result(static_cast<std::size_t>(size), L'\0');
            if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
                result.data(), size)) throw std::system_error(GetLastError(), std::system_category());
            return result;
        }

        class HttpHandle final
        {
        public:
            explicit HttpHandle(HINTERNET value = nullptr) : value_(value) {}
            ~HttpHandle() { if (value_) WinHttpCloseHandle(value_); }
            HttpHandle(HttpHandle const&) = delete;
            HttpHandle& operator=(HttpHandle const&) = delete;
            HINTERNET get() const noexcept { return value_; }
        private:
            HINTERNET value_{};
        };
    }

    std::optional<ExtendedDisplaySpec> ParseExtendedDisplaySpec(
        winrt::Windows::Data::Json::JsonObject const& root, std::wstring_view property)
    {
        using namespace winrt::Windows::Data::Json;
        const auto value = root.GetNamedValue(winrt::hstring(property), nullptr);
        if (!value || value.ValueType() != JsonValueType::Object) return std::nullopt;
        const auto object = value.GetObject();
        const auto integer = [&](winrt::hstring const& name, int fallback)
        {
            const auto item = object.GetNamedValue(name, nullptr);
            if (!item || item.ValueType() != JsonValueType::Number) return fallback;
            const auto number = item.GetNumber();
            if (!std::isfinite(number) || std::trunc(number) != number ||
                number < std::numeric_limits<int>::min() || number > std::numeric_limits<int>::max()) return fallback;
            return static_cast<int>(number);
        };
        ExtendedDisplaySpec spec;
        spec.Width = std::clamp(integer(L"width", 1920), 320, OsmiumSettings::MaxStreamWidth) & ~1;
        spec.Height = std::clamp(integer(L"height", 1080), 320, OsmiumSettings::MaxStreamHeight) & ~1;
        spec.RefreshRate = std::clamp(integer(L"refreshRate", integer(L"refreshHz", 60)), 30, OsmiumSettings::MaxStreamFps);
        spec.PhysicalWidthMm = std::clamp(integer(L"physicalWidthMm", 0), 0, 1500);
        spec.PhysicalHeightMm = std::clamp(integer(L"physicalHeightMm", 0), 0, 1000);
        const auto invite = object.GetNamedValue(L"inviteId", nullptr);
        if (invite && invite.ValueType() == JsonValueType::String) spec.InviteId = invite.GetString();
        return spec;
    }

    SignalingClient::SignalingClient(LoggingService& logging) : logging_(logging)
    {
        const auto random = DeviceIdentity::GenerateDeviceSecret();
        instanceId_ = std::hash<std::wstring>{}(random);
    }

    SignalingClient::~SignalingClient() { Stop(); }

    void SignalingClient::Start(SettingsService const& settings, std::wstring_view ltoken)
    {
        Stop();
        const auto profile = settings.ReadLocalProfile();
        const auto powerProfile = CollectLocalPowerProfile(profile.hostAllowRemotePower);
        const bool interactive = settings.IsInteractiveUserSession();
        const bool files = interactive && settings.ReadSettings().AllowStandaloneFiles(profile.allowRemoteControl, profile.hostAllowInputControl);
        {
            std::lock_guard lock(mutex_);
            serverUrl_ = profile.signalingServerOverride.empty() ? L"wss://api.osmiumremote.org" :
                std::wstring(profile.signalingServerOverride);
            deviceId_ = profile.deviceId;
            deviceSecret_ = profile.deviceSecret;
            deviceName_ = profile.deviceName;
            ltoken_ = ltoken;
            m_bypassProxy = profile.bypassLocalProxy;
            allowRemote_ = profile.allowRemoteControl;
            allowInput_ = profile.hostAllowInputControl;
            interactiveUser_ = interactive;
            allowStandaloneFiles_ = files;
            allowRemotePower_ = powerProfile.allowRemotePower;
            allowQuickLaunch_ = profile.hostAllowQuickLaunch;
            wolReady_ = powerProfile.wolReady;
            wolMacs_ = powerProfile.macAddresses;
            wolBroadcasts_ = powerProfile.broadcastAddresses;
            lastRegisterDeviceId_.clear();
            previousRegisterDeviceId_.clear();
            lastRegisterLtoken_.clear();
            rejectedAuthDeviceId_.clear();
            registerInFlight_ = false;
            authUpdatePending_ = false;
            connected_ = false;
            m_guestControllerPolicy = false;
            m_accountAuthenticated = false;
        }
        worker_ = std::jthread([this](std::stop_token token) { Run(token); });
    }

    void SignalingClient::Stop()
    {
        if (worker_.joinable())
        {
            worker_.request_stop();
            worker_.join();
        }
        CloseNativeHandle(std::exchange(m_onlineMarker, nullptr));
        connected_ = false;
        m_guestControllerPolicy = false;
        m_accountAuthenticated = false;
    }

    void SignalingClient::RequestReconnect() noexcept
    {
        ++m_reconnectGeneration;
    }

    bool SignalingClient::IsConnected() const noexcept { return connected_; }

    bool SignalingClient::GuestControllerEnabled() const noexcept
    {
        return connected_.load() && m_guestControllerPolicy.load();
    }

    bool SignalingClient::IsAccountAuthenticated() const noexcept
    {
        return connected_.load() && m_accountAuthenticated.load();
    }

    bool SignalingClient::WaitForAccountAuth(std::chrono::milliseconds timeout)
    {
        std::unique_lock lock(mutex_);
        authChanged_.wait_for(lock, timeout, [this]
        {
            const bool identityRejected = !rejectedAuthDeviceId_.empty() && rejectedAuthDeviceId_ == deviceId_;
            return !connected_.load() || m_accountAuthenticated.load() || identityRejected;
        });
        return connected_.load() && m_accountAuthenticated.load();
    }

    bool SignalingClient::IsAccountAuthUpdatePending() const
    {
        std::lock_guard lock(mutex_);
        return authUpdatePending_;
    }

    bool SignalingClient::IsAccountDeviceIdentityRejected() const
    {
        std::lock_guard lock(mutex_);
        // A server reassignment invalidates the rejection for the old ID; compare against the active identity.
        // 设备 ID 重分配后，旧 ID 的拒绝记录不应阻断新 ID 的账号认证。
        return !rejectedAuthDeviceId_.empty() && rejectedAuthDeviceId_ == deviceId_;
    }

    std::pair<std::wstring, std::wstring> SignalingClient::DeviceIdentitySnapshot() const
    {
        std::lock_guard lock(mutex_);
        return { deviceId_, deviceSecret_ };
    }

    std::pair<std::wstring, std::uint16_t> SignalingClient::StunEndpoint() const
    {
        std::lock_guard lock(mutex_);
        return {stunHost_, stunPort_};
    }

    std::wstring SignalingClient::ServerUrl() const
    {
        std::lock_guard lock(mutex_);
        return serverUrl_;
    }

    void SignalingClient::SetMessageHandler(MessageHandler handler)
    {
        std::lock_guard lock(mutex_);
        messageHandlers_.clear();
        if (handler) messageHandlers_.push_back(std::move(handler));
    }

    void SignalingClient::AddMessageHandler(MessageHandler handler)
    {
        if (!handler) return;
        std::lock_guard lock(mutex_);
        messageHandlers_.push_back(std::move(handler));
    }

    void SignalingClient::SetRelayFallbackHandler(RelayFallbackHandler handler)
    {
        std::lock_guard lock(mutex_);
        relayFallbackHandlers_.clear();
        if (handler) relayFallbackHandlers_.push_back(std::move(handler));
    }

    void SignalingClient::AddRelayFallbackHandler(RelayFallbackHandler handler)
    {
        if (!handler) return;
        std::lock_guard lock(mutex_);
        relayFallbackHandlers_.push_back(std::move(handler));
    }

    void SignalingClient::SendRelayFallback(std::wstring_view sessionId, std::wstring_view channel)
    {
        if (sessionId.empty() || !connected_) return;
        using namespace winrt::Windows::Data::Json;
        JsonObject message;
        message.Insert(L"type", JsonValue::CreateStringValue(L"relay_fallback"));
        message.Insert(L"sessionId", JsonValue::CreateStringValue(sessionId));
        message.Insert(L"channel", JsonValue::CreateStringValue(channel == L"audio" ? L"audio" : L"video"));
        SendJson(message.Stringify().c_str());
    }

    void SignalingClient::SendRelayRouteStatus(RelayFallbackRoute const& route, std::wstring_view status)
    {
        if (route.RouteId.empty() || !connected_) return;
        using namespace winrt::Windows::Data::Json;
        JsonObject message;
        message.Insert(L"type", JsonValue::CreateStringValue(L"relay_route_status"));
        message.Insert(L"sessionId", JsonValue::CreateStringValue(route.SessionId));
        message.Insert(L"channel", JsonValue::CreateStringValue(route.Channel));
        message.Insert(L"routeId", JsonValue::CreateStringValue(route.RouteId));
        message.Insert(L"status", JsonValue::CreateStringValue(status));
        SendJson(message.Stringify().c_str());
    }

    bool SignalingClient::VerifyRelayProof(RelayFallbackRoute const& route, std::wstring_view proof,
        std::stop_token cancellation, std::chrono::milliseconds timeout)
    {
        auto key = route.SessionId;
        std::ranges::transform(key, key.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towupper(c)); });
        key += L"\n" + route.Channel + L"\n" + route.RouteId;
        auto completion = std::make_shared<std::promise<bool>>();
        auto result = completion->get_future();
        {
            std::scoped_lock lock(mutex_);
            if (!connected_ || relayProofChecks_.contains(key)) return false;
            relayProofChecks_.emplace(key, completion);
        }
        using namespace winrt::Windows::Data::Json;
        JsonObject request;
        request.Insert(L"type", JsonValue::CreateStringValue(L"relay_auth_verify"));
        request.Insert(L"sessionId", JsonValue::CreateStringValue(route.SessionId));
        request.Insert(L"channel", JsonValue::CreateStringValue(route.Channel));
        request.Insert(L"routeId", JsonValue::CreateStringValue(route.RouteId));
        request.Insert(L"proof", JsonValue::CreateStringValue(proof));
        if (!SendJson(request.Stringify().c_str()))
        {
            std::scoped_lock lock(mutex_);
            relayProofChecks_.erase(key);
            return false;
        }
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (result.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready)
        {
            if (cancellation.stop_requested() || !connected_ || std::chrono::steady_clock::now() >= deadline)
            {
                std::scoped_lock lock(mutex_);
                relayProofChecks_.erase(key);
                return false;
            }
        }
        return result.get();
    }

    ExtendedDisplayInviteReply SignalingClient::InviteExtendedDisplay(std::wstring_view inviteId,
        std::wstring_view targetDeviceId, std::wstring_view hostDeviceName, std::stop_token cancellation)
    {
        const auto target = DeviceIdentity::NormalizeDeviceId(targetDeviceId);
        auto key = std::wstring(inviteId);
        std::ranges::transform(key, key.begin(), [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
        const auto failure = [&](std::wstring_view code)
        {
            ExtendedDisplayInviteReply reply;
            reply.InviteId = inviteId;
            reply.TargetDeviceId = target;
            reply.Code = code;
            return reply;
        };
        if (key.empty() || target.empty()) return failure(L"INVALID_DEVICE_ID");
        if (cancellation.stop_requested()) return failure(L"CANCELLED");
        auto pending = std::make_shared<PendingDisplayInvite>();
        pending->TargetDeviceId = target;
        auto result = pending->Completion.get_future();
        {
            std::lock_guard lock(mutex_);
            if (!IsAccountAuthenticated()) return failure(L"ACCOUNT_AUTH_REQUIRED");
            if (m_displayInvites.contains(key)) return failure(L"INVITE_BUSY");
            m_displayInvites.emplace(key, pending);
        }
        const auto remove = [&]
        {
            std::lock_guard lock(mutex_);
            const auto found = m_displayInvites.find(key);
            if (found != m_displayInvites.end() && found->second == pending) m_displayInvites.erase(found);
        };
        try
        {
            using namespace winrt::Windows::Data::Json;
            JsonObject request;
            request.Insert(L"type", JsonValue::CreateStringValue(L"extended_display_invite"));
            request.Insert(L"inviteId", JsonValue::CreateStringValue(inviteId));
            request.Insert(L"targetDeviceId", JsonValue::CreateStringValue(target));
            request.Insert(L"hostDeviceName", JsonValue::CreateStringValue(hostDeviceName));
            if (!SendJson(request.Stringify().c_str()))
            {
                remove();
                return failure(L"SIGNALING_OFFLINE");
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(45);
            while (result.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready)
            {
                if (cancellation.stop_requested() || !IsAccountAuthenticated() || std::chrono::steady_clock::now() >= deadline)
                {
                    remove();
                    return failure(cancellation.stop_requested() ? L"CANCELLED" :
                        !IsAccountAuthenticated() ? L"SIGNALING_OFFLINE" : L"TIMEOUT");
                }
            }
            if (cancellation.stop_requested() || !IsAccountAuthenticated())
            {
                remove();
                return failure(cancellation.stop_requested() ? L"CANCELLED" : L"ACCOUNT_AUTH_REQUIRED");
            }
            auto reply = result.get();
            remove();
            return reply;
        }
        catch (...)
        {
            remove();
            throw;
        }
    }

    bool SignalingClient::SendConnectRequest(std::wstring_view sessionId, std::wstring_view targetDeviceId,
        std::wstring_view clientPublicKey, winrt::Windows::Data::Json::JsonArray const& candidates,
        bool enableEncryption, bool sameAccountConnect, bool viewOnly, bool relayOnly, bool fileTransferOnly)
    {
        using namespace winrt::Windows::Data::Json;
        std::wstring clientName;
        std::wstring ltoken;
        {
            std::lock_guard lock(mutex_);
            // Snapshot the client name and token together because token refresh can race this request.
            // 令牌轮换（token rotation）期间在同一锁内取得请求快照，避免并发读取可变成员。
            clientName = deviceName_;
            ltoken = ltoken_;
        }
        JsonObject request;
        request.Insert(L"type", JsonValue::CreateStringValue(L"connect_request"));
        request.Insert(L"sessionId", JsonValue::CreateStringValue(sessionId));
        request.Insert(L"targetDeviceId", JsonValue::CreateStringValue(targetDeviceId));
        request.Insert(L"clientName", JsonValue::CreateStringValue(clientName));
        request.Insert(L"clientPublicKey", JsonValue::CreateStringValue(clientPublicKey));
        request.Insert(L"localCandidates", candidates);
        request.Insert(L"boundAuth", JsonValue::CreateBooleanValue(true));
        request.Insert(L"enableEncryption", JsonValue::CreateBooleanValue(enableEncryption));
        request.Insert(L"ltoken", JsonValue::CreateStringValue(ltoken));
        request.Insert(L"sameAccountConnect", JsonValue::CreateBooleanValue(sameAccountConnect));
        request.Insert(L"viewOnly", JsonValue::CreateBooleanValue(viewOnly));
        if (fileTransferOnly)
        {
            JsonObject profile;
            profile.Insert(L"purpose", JsonValue::CreateStringValue(FileWorkspacePurpose));
            request.Insert(L"requestedProfile", profile);
        }
        request.Insert(L"relayOnly", JsonValue::CreateBooleanValue(relayOnly));
        return SendJson(request.Stringify().c_str());
    }

    // Both sides announce the capabilities of the transport actually created.
    // Advertising a separate audio route with no audio socket can strand audio on the peer.
    static winrt::Windows::Data::Json::JsonArray VideoTransportCapabilities()
    {
        using namespace winrt::Windows::Data::Json;
        auto caps = winrt::Windows::Data::Json::JsonArray{};
        for (auto const capability : {L"kcp-v1", L"community-relay-v2",
             L"community-relay-queue", L"community-relay-recovery", L"community-relay-quality-v1",
             L"community-relay-path-v1", L"community-relay-overlap-v1"})
            caps.Append(JsonValue::CreateStringValue(capability));
        return caps;
    }

    bool SignalingClient::SendConnectAuth(std::wstring_view sessionId, std::wstring_view targetDeviceId,
        std::wstring_view authTagBase64, winrt::Windows::Data::Json::JsonArray const& candidates,
        winrt::Windows::Data::Json::JsonArray const& audioCandidates, bool fileWorkspace)
    {
        using namespace winrt::Windows::Data::Json;
        JsonObject request;
        request.Insert(L"type", JsonValue::CreateStringValue(L"connect_auth"));
        request.Insert(L"sessionId", JsonValue::CreateStringValue(sessionId));
        request.Insert(L"targetDeviceId", JsonValue::CreateStringValue(targetDeviceId));
        request.Insert(L"authTag", JsonValue::CreateStringValue(authTagBase64));
        request.Insert(L"candidates", candidates);
        request.Insert(L"audioCandidates", audioCandidates);
        request.Insert(L"transportCaps", fileWorkspace ? JsonArray{} : VideoTransportCapabilities());
        return SendJson(request.Stringify().c_str());
    }

    void SignalingClient::SendConnectRejected(std::wstring_view sessionId, std::wstring_view targetDeviceId,
        std::wstring_view code, std::wstring_view messageText)
    {
        using namespace winrt::Windows::Data::Json;
        JsonObject request;
        request.Insert(L"type", JsonValue::CreateStringValue(L"connect_reject"));
        request.Insert(L"sessionId", JsonValue::CreateStringValue(sessionId));
        request.Insert(L"targetClientDeviceId", JsonValue::CreateStringValue(targetDeviceId));
        request.Insert(L"code", JsonValue::CreateStringValue(code));
        request.Insert(L"reason", JsonValue::CreateStringValue(messageText));
        SendJson(request.Stringify().c_str());
    }

    void SignalingClient::SendConnectChallenge(std::wstring_view sessionId,
        std::wstring_view targetClientDeviceId, std::wstring_view hostPublicKey,
        std::wstring_view nonce, bool enableEncryption, bool relayOnly, bool viewOnly)
    {
        using namespace winrt::Windows::Data::Json;
        JsonObject request;
        request.Insert(L"type", JsonValue::CreateStringValue(L"connect_challenge"));
        request.Insert(L"sessionId", JsonValue::CreateStringValue(sessionId));
        request.Insert(L"targetClientDeviceId", JsonValue::CreateStringValue(targetClientDeviceId));
        request.Insert(L"hostPublicKey", JsonValue::CreateStringValue(hostPublicKey));
        request.Insert(L"hostChallengeNonce", JsonValue::CreateStringValue(nonce));
        request.Insert(L"boundAuth", JsonValue::CreateBooleanValue(true));
        request.Insert(L"enableEncryption", JsonValue::CreateBooleanValue(enableEncryption));
        request.Insert(L"webrtcSupported", JsonValue::CreateBooleanValue(false));
        request.Insert(L"viewOnly", JsonValue::CreateBooleanValue(viewOnly));
        request.Insert(L"relayOnly", JsonValue::CreateBooleanValue(relayOnly));
        SendJson(request.Stringify().c_str());
    }

    void SignalingClient::SendConnectAuthVerified(std::wstring_view sessionId,
        std::wstring_view targetClientDeviceId, std::wstring_view hostVersion,
        winrt::Windows::Data::Json::JsonArray const& candidates, bool fileWorkspace)
    {
        using namespace winrt::Windows::Data::Json;
        JsonObject request;
        request.Insert(L"type", JsonValue::CreateStringValue(L"connect_auth_verified"));
        request.Insert(L"sessionId", JsonValue::CreateStringValue(sessionId));
        request.Insert(L"targetClientDeviceId", JsonValue::CreateStringValue(targetClientDeviceId));
        request.Insert(L"hostVersion", JsonValue::CreateStringValue(hostVersion));
        request.Insert(L"candidates", candidates);
        request.Insert(L"audioCandidates", JsonArray{});
        request.Insert(L"transportCaps", fileWorkspace ? JsonArray{} : VideoTransportCapabilities());
        SendJson(request.Stringify().c_str());
    }

    bool SignalingClient::SendAccountDeviceAction(std::wstring_view type, std::wstring_view targetHostDeviceId)
    {
        const auto target = DeviceIdentity::NormalizeDeviceId(targetHostDeviceId);
        if (!IsConnected() || target.empty()) return false;
        using namespace winrt::Windows::Data::Json;
        JsonObject request;
        request.Insert(L"type", JsonValue::CreateStringValue(type));
        request.Insert(L"targetHostDeviceId", JsonValue::CreateStringValue(target));
        return SendJson(request.Stringify().c_str());
    }

    bool SignalingClient::SendAccountForceDisconnect(std::wstring_view targetHostDeviceId)
    {
        return SendAccountDeviceAction(L"account_force_disconnect", targetHostDeviceId);
    }

    bool SignalingClient::SendAccountBlacklistUser(std::wstring_view targetHostDeviceId)
    {
        return SendAccountDeviceAction(L"account_blacklist_user", targetHostDeviceId);
    }

    void SignalingClient::SendSessionConfirm(std::wstring_view sessionId)
    {
        if (sessionId.empty()) return;
        {
            std::lock_guard lock(mutex_);
            if (pendingSessionEnds_.contains(std::wstring(sessionId))) return;
            liveSessions_[std::wstring(sessionId)] = {serverUrl_, deviceId_};
        }
        winrt::Windows::Data::Json::JsonObject request;
        request.Insert(L"type", winrt::Windows::Data::Json::JsonValue::CreateStringValue(L"session_confirm"));
        request.Insert(L"sessionId", winrt::Windows::Data::Json::JsonValue::CreateStringValue(sessionId));
        SendJson(request.Stringify().c_str());
    }

    void SignalingClient::SendSessionEnd(std::wstring_view sessionId, std::wstring_view targetDeviceId,
        std::wstring_view reason, std::optional<std::wstring_view> role, bool failed)
    {
        if (sessionId.empty()) return;
        const std::wstring id(sessionId);
        {
            std::lock_guard lock(mutex_);
            liveSessions_.erase(id);
            if (remotelyEndedSessions_.erase(id) != 0) return;
            if (!pendingSessionEnds_.contains(id))
            {
                pendingSessionEnds_.emplace(id, SessionEndNotice{id, std::wstring(targetDeviceId), std::wstring(reason),
                    role ? std::wstring(*role) : std::wstring{}, serverUrl_, deviceId_, GetTickCount64() + 120'000,
                    role.has_value(), failed});
            }
            if (pendingSessionEnds_.size() > 128)
            {
                const auto oldest = std::ranges::min_element(pendingSessionEnds_, std::ranges::less{},
                    [](auto const& entry) { return entry.second.Deadline; });
                if (oldest != pendingSessionEnds_.end()) pendingSessionEnds_.erase(oldest);
            }
        }
        SendSessionEndNotice(id);
    }

    void SignalingClient::UpdateAuthToken(std::wstring_view ltoken)
    {
        bool sendUpdate{};
        {
            std::lock_guard lock(mutex_);
            const bool tokenChanged = ltoken_ != ltoken;
            if (!tokenChanged && (!connected_ || m_accountAuthenticated || registerInFlight_ || authUpdatePending_)) return;
            if (tokenChanged) m_accountAuthenticated = false;
            if (ltoken.empty()) rejectedAuthDeviceId_.clear();
            ltoken_ = ltoken;
            sendUpdate = connected_ && !registerInFlight_;
            authUpdatePending_ = sendUpdate;
        }
        if (sendUpdate)
        {
            winrt::Windows::Data::Json::JsonObject message;
            message.Insert(L"type", winrt::Windows::Data::Json::JsonValue::CreateStringValue(L"auth_update"));
            message.Insert(L"ltoken", winrt::Windows::Data::Json::JsonValue::CreateStringValue(ltoken));
            if (!SendJson(message.Stringify().c_str()))
            {
                std::lock_guard lock(mutex_);
                authUpdatePending_ = false;
            }
            if (ltoken.empty()) SendStatusIfNeeded();
        }
    }

    void SignalingClient::UpdateDeviceIdentity(std::wstring_view deviceId, std::wstring_view deviceSecret)
    {
        const auto normalized = DeviceIdentity::NormalizeDeviceId(deviceId);
        if (normalized.size() < 6 || normalized.size() > 12) return;
        bool idChanged{};
        {
            std::lock_guard lock(mutex_);
            idChanged = deviceId_ != normalized;
            deviceId_ = normalized;
            if (deviceSecret.size() >= 16) deviceSecret_ = std::wstring(deviceSecret);
            if (idChanged)
            {
                m_accountAuthenticated = false;
                rejectedAuthDeviceId_.clear();
            }
        }
        if (!idChanged || !connected_) return;
        {
            std::lock_guard lock(mutex_);
            fallbackDeviceSecret_ = DeviceIdentity::GenerateDeviceSecret();
        }
        if (!SendJson(RegistrationMessage())) Log("Could not re-register the updated device identity");
    }

    void SignalingClient::SendQuickLaunchBrowseRequest(std::wstring_view requestId,
        std::wstring_view targetDeviceId, std::wstring_view path)
    {
        using namespace winrt::Windows::Data::Json;
        JsonObject message;
        message.Insert(L"type", JsonValue::CreateStringValue(L"quick_launch_browse_req"));
        message.Insert(L"requestId", JsonValue::CreateStringValue(requestId));
        message.Insert(L"targetDeviceId", JsonValue::CreateStringValue(targetDeviceId));
        message.Insert(L"path", JsonValue::CreateStringValue(path));
        SendJson(message.Stringify().c_str());
    }

    void SignalingClient::SendQuickLaunchValidateRequest(std::wstring_view requestId,
        std::wstring_view targetDeviceId, std::wstring_view path)
    {
        using namespace winrt::Windows::Data::Json;
        JsonObject message;
        message.Insert(L"type", JsonValue::CreateStringValue(L"quick_launch_validate_req"));
        message.Insert(L"requestId", JsonValue::CreateStringValue(requestId));
        message.Insert(L"targetDeviceId", JsonValue::CreateStringValue(targetDeviceId));
        message.Insert(L"path", JsonValue::CreateStringValue(path));
        SendJson(message.Stringify().c_str());
    }

    void SignalingClient::SendQuickLaunchBrowseResponse(std::wstring_view requesterDeviceId,
        QuickLaunchBrowseResult const& result)
    {
        using namespace winrt::Windows::Data::Json;
        JsonArray directories;
        JsonArray executables;
        auto appendEntries = [](JsonArray& array, std::vector<QuickLaunchBrowseEntry> const& entries)
        {
            for (auto const& entry : entries)
            {
                JsonObject item;
                item.Insert(L"name", JsonValue::CreateStringValue(entry.Name));
                item.Insert(L"path", JsonValue::CreateStringValue(entry.Path));
                array.Append(item);
            }
        };
        appendEntries(directories, result.Directories);
        appendEntries(executables, result.Executables);
        JsonObject message;
        message.Insert(L"type", JsonValue::CreateStringValue(L"quick_launch_browse_res"));
        message.Insert(L"requestId", JsonValue::CreateStringValue(result.RequestId));
        message.Insert(L"requesterDeviceId", JsonValue::CreateStringValue(requesterDeviceId));
        message.Insert(L"ok", JsonValue::CreateBooleanValue(result.Ok));
        message.Insert(L"code", JsonValue::CreateNumberValue(result.Code));
        message.Insert(L"reason", JsonValue::CreateStringValue(result.Reason));
        message.Insert(L"currentPath", JsonValue::CreateStringValue(result.CurrentPath));
        message.Insert(L"parentPath", JsonValue::CreateStringValue(result.ParentPath));
        message.Insert(L"directories", directories);
        message.Insert(L"executables", executables);
        SendJson(message.Stringify().c_str());
    }

    void SignalingClient::SendQuickLaunchValidateResponse(std::wstring_view requesterDeviceId,
        QuickLaunchValidateResult const& result)
    {
        using namespace winrt::Windows::Data::Json;
        JsonArray candidates;
        for (auto const& entry : result.Candidates)
        {
            JsonObject item;
            item.Insert(L"name", JsonValue::CreateStringValue(entry.Name));
            item.Insert(L"path", JsonValue::CreateStringValue(entry.Path));
            candidates.Append(item);
        }
        JsonObject message;
        message.Insert(L"type", JsonValue::CreateStringValue(L"quick_launch_validate_res"));
        message.Insert(L"requestId", JsonValue::CreateStringValue(result.RequestId));
        message.Insert(L"requesterDeviceId", JsonValue::CreateStringValue(requesterDeviceId));
        message.Insert(L"ok", JsonValue::CreateBooleanValue(result.Ok));
        message.Insert(L"code", JsonValue::CreateNumberValue(result.Code));
        message.Insert(L"reason", JsonValue::CreateStringValue(result.Reason));
        message.Insert(L"needsExeSelection", JsonValue::CreateBooleanValue(result.NeedsExeSelection));
        message.Insert(L"directoryPath", JsonValue::CreateStringValue(result.DirectoryPath));
        message.Insert(L"resolvedExePath", JsonValue::CreateStringValue(result.ResolvedExePath));
        message.Insert(L"suggestedName", JsonValue::CreateStringValue(result.SuggestedName));
        message.Insert(L"iconData", result.IconData ? JsonValue::CreateStringValue(*result.IconData) : JsonValue::CreateNullValue());
        message.Insert(L"candidates", candidates);
        SendJson(message.Stringify().c_str());
    }

    void SignalingClient::SendQuickLaunchStartRequest(std::wstring_view requestId, std::wstring_view targetDeviceId,
        std::wstring_view appId, std::wstring_view exePath, std::wstring_view appName)
    {
        using namespace winrt::Windows::Data::Json;
        JsonObject message;
        message.Insert(L"type", JsonValue::CreateStringValue(L"quick_launch_start_req"));
        message.Insert(L"requestId", JsonValue::CreateStringValue(requestId));
        message.Insert(L"targetDeviceId", JsonValue::CreateStringValue(targetDeviceId));
        message.Insert(L"appId", JsonValue::CreateStringValue(appId));
        message.Insert(L"exePath", JsonValue::CreateStringValue(exePath));
        message.Insert(L"appName", JsonValue::CreateStringValue(appName));
        SendJson(message.Stringify().c_str());
    }

    void SignalingClient::SendQuickLaunchStartResponse(std::wstring_view requesterDeviceId,
        QuickLaunchStartResponse const& result)
    {
        using namespace winrt::Windows::Data::Json;
        JsonObject message;
        message.Insert(L"type", JsonValue::CreateStringValue(L"quick_launch_start_res"));
        message.Insert(L"requestId", JsonValue::CreateStringValue(result.RequestId));
        message.Insert(L"requesterDeviceId", JsonValue::CreateStringValue(requesterDeviceId));
        message.Insert(L"status", JsonValue::CreateStringValue(result.Status));
        message.Insert(L"ok", JsonValue::CreateBooleanValue(result.Ok));
        message.Insert(L"code", JsonValue::CreateNumberValue(result.Code));
        message.Insert(L"reason", JsonValue::CreateStringValue(result.Reason));
        message.Insert(L"pid", JsonValue::CreateNumberValue(result.ProcessId));
        SendJson(message.Stringify().c_str());
    }

    void SignalingClient::SendQuickLaunchCancel(std::wstring_view requestId, std::wstring_view targetDeviceId)
    {
        using namespace winrt::Windows::Data::Json;
        JsonObject message;
        message.Insert(L"type", JsonValue::CreateStringValue(L"quick_launch_cancel"));
        message.Insert(L"requestId", JsonValue::CreateStringValue(requestId));
        message.Insert(L"targetDeviceId", JsonValue::CreateStringValue(targetDeviceId));
        SendJson(message.Stringify().c_str());
    }

    void SignalingClient::UpdateStatus(bool allowRemote, bool allowInput, bool allowStandaloneFiles,
        bool allowRemotePower, bool allowQuickLaunch,
        std::wstring_view deviceName, std::vector<std::wstring> wolMacs,
        std::vector<std::wstring> wolBroadcasts, bool wolReady)
    {
        {
            std::lock_guard lock(mutex_);
            allowRemote_ = allowRemote;
            allowInput_ = allowInput;
            allowStandaloneFiles_ = interactiveUser_ && allowStandaloneFiles;
            allowRemotePower_ = allowRemotePower;
            allowQuickLaunch_ = allowQuickLaunch;
            deviceName_ = deviceName;
            wolMacs_ = std::move(wolMacs);
            wolBroadcasts_ = std::move(wolBroadcasts);
            wolReady_ = wolReady;
            statusPending_ = true;
        }
        SendStatusIfNeeded();
    }

    void SignalingClient::SendStatusIfNeeded()
    {
        using namespace winrt::Windows::Data::Json;
        std::lock_guard sendLock(statusSendMutex_);
        std::optional<JsonObject> message;
        {
            std::lock_guard lock(mutex_);
            if (!connected_ || registerInFlight_) return;
            const bool files = allowStandaloneFiles_ && !ltoken_.empty() && m_accountAuthenticated;
            if (!statusPending_ && advertisedStandaloneFiles_ == files) return;
            advertisedStandaloneFiles_ = files;
            statusPending_ = false;

            // Serialize one consistent status snapshot while protected; release mutex_ before SendJson takes socketMutex_.
            // 状态快照（status snapshot）避免并发设置更新拼出混合状态，也避免锁嵌套到网络发送。
            message.emplace();
            message->Insert(L"type", JsonValue::CreateStringValue(L"update_status"));
            message->Insert(L"allowRemote", JsonValue::CreateBooleanValue(allowRemote_));
            message->Insert(L"allowInput", JsonValue::CreateBooleanValue(allowRemote_ && allowInput_));
            message->Insert(L"allowStandaloneFiles", JsonValue::CreateBooleanValue(files));
            message->Insert(L"allowQuickLaunch", JsonValue::CreateBooleanValue(allowQuickLaunch_));
            message->Insert(L"deviceName", JsonValue::CreateStringValue(deviceName_));
            JsonObject power;
            power.Insert(L"allowRemotePower", JsonValue::CreateBooleanValue(allowRemotePower_));
            JsonArray macs;
            if (allowRemotePower_)
                for (auto const& mac : wolMacs_) macs.Append(JsonValue::CreateStringValue(mac));
            JsonArray broadcasts;
            if (allowRemotePower_)
                for (auto const& address : wolBroadcasts_) broadcasts.Append(JsonValue::CreateStringValue(address));
            power.Insert(L"wolMacs", macs);
            power.Insert(L"wolBroadcasts", broadcasts);
            power.Insert(L"wolReady", JsonValue::CreateBooleanValue(allowRemotePower_ && wolReady_));
            message->Insert(L"powerProfile", power);
        }
        if (!SendJson(message->Stringify().c_str())) RequestReconnect();
    }

    std::wstring SignalingClient::RegistrationMessage()
    {
        std::lock_guard lock(mutex_);
        // Record the identity/token pair so a late registered reply can be distinguished from this registration attempt.
        // 注册请求代次（registration generation）用于识别重连时延迟到达的旧确认。
        previousRegisterDeviceId_ = std::move(lastRegisterDeviceId_);
        lastRegisterDeviceId_ = deviceId_;
        lastRegisterLtoken_ = ltoken_;
        registerInFlight_ = true;
        authUpdatePending_ = false;
        using namespace winrt::Windows::Data::Json;
        JsonObject message;
        message.Insert(L"type", JsonValue::CreateStringValue(L"register"));
        message.Insert(L"deviceId", JsonValue::CreateStringValue(deviceId_));
        message.Insert(L"deviceSecret", JsonValue::CreateStringValue(deviceSecret_));
        message.Insert(L"fallbackDeviceSecret", JsonValue::CreateStringValue(fallbackDeviceSecret_));
        message.Insert(L"instanceId", JsonValue::CreateStringValue(std::to_wstring(instanceId_)));
        message.Insert(L"supportsDeviceIdReassign", JsonValue::CreateBooleanValue(true));
        message.Insert(L"deviceName", JsonValue::CreateStringValue(deviceName_));
        message.Insert(L"allowRemote", JsonValue::CreateBooleanValue(allowRemote_));
        message.Insert(L"allowInput", JsonValue::CreateBooleanValue(allowRemote_ && allowInput_));
        advertisedStandaloneFiles_ = allowStandaloneFiles_ && !ltoken_.empty();
        statusPending_ = false;
        message.Insert(L"allowStandaloneFiles", JsonValue::CreateBooleanValue(advertisedStandaloneFiles_));
        message.Insert(L"allowQuickLaunch", JsonValue::CreateBooleanValue(allowQuickLaunch_));
        message.Insert(L"clientVersion", JsonValue::CreateStringValue(AppVersionInfo::Current()));
        message.Insert(L"osVersion", JsonValue::CreateStringValue(L"Windows"));
        message.Insert(L"ltoken", JsonValue::CreateStringValue(ltoken_));
        JsonObject power;
        power.Insert(L"allowRemotePower", JsonValue::CreateBooleanValue(allowRemotePower_));
        JsonArray macs;
        if (allowRemotePower_) for (auto const& mac : wolMacs_) macs.Append(JsonValue::CreateStringValue(mac));
        JsonArray broadcasts;
        if (allowRemotePower_) for (auto const& address : wolBroadcasts_) broadcasts.Append(JsonValue::CreateStringValue(address));
        power.Insert(L"wolMacs", macs);
        power.Insert(L"wolBroadcasts", broadcasts);
        power.Insert(L"wolReady", JsonValue::CreateBooleanValue(allowRemotePower_ && wolReady_));
        message.Insert(L"powerProfile", power);
        return std::wstring(message.Stringify());
    }

    bool SignalingClient::SendJson(std::wstring const& message)
    {
        const auto bytes = Utf8(message);
        std::lock_guard lock(socketMutex_);
        if (!socket_) return false;
        const auto result = WinHttpWebSocketSend(static_cast<HINTERNET>(socket_), WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
            const_cast<char*>(bytes.data()), static_cast<DWORD>(bytes.size()));
        if (result != NO_ERROR) Log("Failed to send signaling message");
        return result == NO_ERROR;
    }

    std::vector<std::wstring> SignalingClient::GetLiveSessionIds()
    {
        std::vector<std::wstring> result;
        std::lock_guard lock(mutex_);
        std::erase_if(liveSessions_, [this](auto const& entry)
        {
            return entry.second.first != serverUrl_ || entry.second.second != deviceId_;
        });
        result.reserve(std::min<std::size_t>(liveSessions_.size(), 64));
        for (auto const& entry : liveSessions_)
        {
            if (result.size() == 64) break;
            result.push_back(entry.first);
        }
        return result;
    }

    void SignalingClient::SendSessionEndNotice(std::wstring const& sessionId)
    {
        SessionEndNotice notice;
        {
            std::lock_guard lock(mutex_);
            const auto found = pendingSessionEnds_.find(sessionId);
            if (found == pendingSessionEnds_.end() || found->second.Server != serverUrl_ ||
                found->second.Device != deviceId_ || !connected_) return;
            notice = found->second;
        }
        using namespace winrt::Windows::Data::Json;
        JsonObject message;
        message.Insert(L"type", JsonValue::CreateStringValue(L"session_end"));
        message.Insert(L"sessionId", JsonValue::CreateStringValue(notice.SessionId));
        message.Insert(L"targetDeviceId", JsonValue::CreateStringValue(notice.TargetDeviceId));
        message.Insert(L"reason", JsonValue::CreateStringValue(notice.Reason));
        message.Insert(L"role", notice.HasRole ? JsonValue::CreateStringValue(notice.Role) : JsonValue::CreateNullValue());
        message.Insert(L"failed", JsonValue::CreateBooleanValue(notice.Failed));
        message.Insert(L"ack", JsonValue::CreateBooleanValue(supportsSessionEndAck_));
        if (SendJson(message.Stringify().c_str()) && !supportsSessionEndAck_)
        {
            std::lock_guard lock(mutex_);
            pendingSessionEnds_.erase(sessionId);
        }
    }

    void SignalingClient::FlushSessionEnds()
    {
        std::vector<std::wstring> ids;
        const auto now = GetTickCount64();
        {
            std::lock_guard lock(mutex_);
            for (auto it = pendingSessionEnds_.begin(); it != pendingSessionEnds_.end();)
            {
                if (it->second.Deadline <= now || it->second.Server != serverUrl_ || it->second.Device != deviceId_)
                    it = pendingSessionEnds_.erase(it);
                else { ids.push_back(it->first); ++it; }
            }
        }
        for (auto const& id : ids) SendSessionEndNotice(id);
    }

    void SignalingClient::RestoreSessionState()
    {
        FlushSessionEnds();
        if (!connected_) return;
        const auto ids = GetLiveSessionIds();
        using namespace winrt::Windows::Data::Json;
        JsonObject message;
        JsonArray sessions;
        for (auto const& id : ids) sessions.Append(JsonValue::CreateStringValue(id));
        message.Insert(L"type", JsonValue::CreateStringValue(L"ping"));
        message.Insert(L"sessionIds", sessions);
        SendJson(message.Stringify().c_str());
    }

    void SignalingClient::Log(std::string const& message) { logging_.Info(message); }

    void SignalingClient::Run(std::stop_token stopToken)
    {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        while (!stopToken.stop_requested())
        {
            const auto generation = m_reconnectGeneration.load();
            try
            {
                UrlParts url;
                std::wstring currentUrl;
                {
                    std::lock_guard lock(mutex_);
                    currentUrl = serverUrl_;
                }
                url = ParseWebSocketUrl(currentUrl);
                bool bypassProxy = true;
                { std::lock_guard lock(mutex_); bypassProxy = m_bypassProxy; }
                const auto access = bypassProxy || !url.secure ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
                HttpHandle session(WinHttpOpen(L"Osmium", access, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
                if (!session.get()) throw std::system_error(GetLastError(), std::system_category());
                HttpHandle connection(WinHttpConnect(session.get(), url.host.c_str(), url.port, 0));
                if (!connection.get()) throw std::system_error(GetLastError(), std::system_category());
                HttpHandle request(WinHttpOpenRequest(connection.get(), L"GET", url.path.c_str(), nullptr,
                    WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                    url.secure ? WINHTTP_FLAG_SECURE : 0));
                if (!request.get()) throw std::system_error(GetLastError(), std::system_category());
                DWORD timeoutMs = 1000;
                WinHttpSetTimeouts(request.get(), timeoutMs, timeoutMs, timeoutMs, timeoutMs);
                if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) ||
                    !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                        WINHTTP_NO_REQUEST_DATA, 0, 0, 0) || !WinHttpReceiveResponse(request.get(), nullptr))
                    throw std::system_error(GetLastError(), std::system_category());
                HttpHandle webSocket(WinHttpWebSocketCompleteUpgrade(request.get(), 0));
                if (!webSocket.get()) throw std::system_error(GetLastError(), std::system_category());
                {
                    std::lock_guard lock(socketMutex_);
                    socket_ = webSocket.get();
                }
                connected_ = false;
                m_guestControllerPolicy = false;
                m_accountAuthenticated = false;
                {
                    std::lock_guard lock(mutex_);
                    authUpdatePending_ = false;
                    fallbackDeviceSecret_ = DeviceIdentity::GenerateDeviceSecret();
                }
                const auto registration = Utf8(RegistrationMessage());
                DWORD sent = 0;
                if (WinHttpWebSocketSend(webSocket.get(), WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                    const_cast<char*>(registration.data()), static_cast<DWORD>(registration.size())) != NO_ERROR)
                    throw std::system_error(GetLastError(), std::system_category());
                (void)sent;
                Log("Signaling WebSocket connected; register message sent");
                std::jthread heartbeat([this](std::stop_token heartbeatStop)
                {
                    while (!heartbeatStop.stop_requested())
                    {
                        for (int step = 0; step < 150 && !heartbeatStop.stop_requested(); ++step)
                            std::this_thread::sleep_for(std::chrono::milliseconds(100));
                        if (heartbeatStop.stop_requested()) break;
                        if (!connected_) continue;
                        RestoreSessionState();
                    }
                });
                std::array<char, 16 * 1024> buffer{};
                std::string message;
                while (!stopToken.stop_requested() && generation == m_reconnectGeneration.load())
                {
                    DWORD received = 0;
                    WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
                    const auto status = WinHttpWebSocketReceive(webSocket.get(), buffer.data(),
                        static_cast<DWORD>(buffer.size()), &received, &type);
                    if (generation != m_reconnectGeneration.load()) break;
                    if (status == ERROR_WINHTTP_TIMEOUT) continue;
                    if (status != NO_ERROR || type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) break;
                    if (type != WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE &&
                        type != WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) continue;
                    message.append(buffer.data(), received);
                    if (type != WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) continue;
                    try
                    {
                        const auto json = winrt::Windows::Data::Json::JsonObject::Parse(winrt::to_hstring(message));
                        const auto kind = json.GetNamedString(L"type", L"");
                        bool suppressHandlers{};
                        if (kind == L"registered")
                        {
                            const auto assignedId = DeviceIdentity::NormalizeDeviceId(json.GetNamedString(L"deviceId", L""));
                            const bool deviceIdReassigned = json.GetNamedBoolean(L"deviceIdReassigned", false);
                            const bool useFallbackSecret = json.GetNamedBoolean(L"useFallbackSecret", false);
                            const bool accountAuthenticated = json.GetNamedBoolean(L"accountAuthenticated", false);
                            std::wstring tokenChangedInFlight;
                            bool hasTokenChangedInFlight{};
                            bool serverReassigned{};
                            bool staleAcknowledgement{};
                            {
                                std::lock_guard lock(mutex_);
                                const auto& requestedId = lastRegisterDeviceId_;
                                staleAcknowledgement = !deviceIdReassigned && assignedId.size() >= 6 && assignedId.size() <= 12 &&
                                    assignedId != deviceId_ && assignedId != requestedId && assignedId == previousRegisterDeviceId_;
                                if (!staleAcknowledgement)
                                {
                                    serverReassigned = assignedId.size() >= 6 && assignedId.size() <= 12 &&
                                        (deviceIdReassigned || (!requestedId.empty() && assignedId != requestedId));
                                    if (serverReassigned)
                                    {
                                        // Adopt only the server-acknowledged identity; a fallback secret rotates with that identity.
                                        // 同步服务器分配的 ID 与回退密钥，否则该设备会在账户设备列表中继续显示离线。
                                        if (!requestedId.empty() && !lastRegisterLtoken_.empty() && !accountAuthenticated)
                                            rejectedAuthDeviceId_ = requestedId;
                                        deviceId_ = assignedId;
                                        if (useFallbackSecret && fallbackDeviceSecret_.size() >= 16)
                                            deviceSecret_ = fallbackDeviceSecret_;
                                    }
                                    if (accountAuthenticated)
                                    {
                                        rejectedAuthDeviceId_.clear();
                                    }
                                    authUpdatePending_ = false;
                                    registerInFlight_ = false;
                                    hasTokenChangedInFlight = ltoken_ != lastRegisterLtoken_;
                                    if (hasTokenChangedInFlight) tokenChangedInFlight = ltoken_;
                                }
                            }
                            if (staleAcknowledgement)
                            {
                                suppressHandlers = true;
                                Log("Ignored stale signaling registration acknowledgement");
                            }
                            else
                            {
                                m_guestControllerPolicy = json.GetNamedBoolean(L"guestControllerEnabled", false);
                                m_accountAuthenticated = accountAuthenticated;
                                connected_ = true;
                                CloseNativeHandle(std::exchange(m_onlineMarker, nullptr));
                                std::wstring secret;
                                {
                                    const std::scoped_lock lock(mutex_);
                                    secret = deviceSecret_;
                                }
                                m_onlineMarker = CreateDeviceOnlineMarker(secret);
                                SecureZeroMemory(secret.data(), secret.size() * sizeof(wchar_t));
                                supportsSessionEndAck_ = json.GetNamedBoolean(L"sessionEndAck", false);
                                const auto stunHost = json.GetNamedString(L"stunHost", L"");
                                const auto stunPort = json.GetNamedNumber(L"stunPort", 3478);
                                {
                                    std::lock_guard lock(mutex_);
                                    stunHost_ = stunHost;
                                    stunPort_ = static_cast<std::uint16_t>(std::clamp(stunPort, 1.0, 65535.0));
                                }
                                if (serverReassigned) Log("Signaling server assigned a new device identity");
                                Log("Registered with signaling server");
                                SendStatusIfNeeded();
                                RestoreSessionState();
                                if (hasTokenChangedInFlight)
                                {
                                    // The acknowledgement is for the ltoken captured by RegistrationMessage, not the newer token.
                                    // The same-account auth handshake needs a fresh auth_updated response for this token.
                                    m_accountAuthenticated = false;
                                    UpdateAuthToken(tokenChangedInFlight);
                                }
                                authChanged_.notify_all();
                            }
                        }
                        else if (kind == L"service_policy")
                        {
                            m_guestControllerPolicy = json.GetNamedBoolean(L"guestControllerEnabled", false);
                        }
                        else if (kind == L"extended_display_invite_reply")
                        {
                            ExtendedDisplayInviteReply reply;
                            reply.InviteId = json.GetNamedString(L"inviteId", L"");
                            reply.TargetDeviceId = DeviceIdentity::NormalizeDeviceId(json.GetNamedString(L"targetDeviceId", L""));
                            reply.TargetDeviceName = json.GetNamedString(L"targetDeviceName", L"");
                            reply.Accepted = json.GetNamedBoolean(L"accepted", false);
                            const auto code = json.GetNamedValue(L"code", nullptr);
                            if (code && code.ValueType() == winrt::Windows::Data::Json::JsonValueType::String) reply.Code = code.GetString();
                            else if (code && code.ValueType() == winrt::Windows::Data::Json::JsonValueType::Number)
                                reply.Code = std::wstring(code.Stringify());
                            reply.Reason = json.GetNamedString(L"reason", L"");
                            reply.DisplaySpec = ParseExtendedDisplaySpec(json, L"displaySpec");
                            auto key = reply.InviteId;
                            std::ranges::transform(key, key.begin(), [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
                            std::shared_ptr<PendingDisplayInvite> pending;
                            {
                                std::lock_guard lock(mutex_);
                                const auto found = m_displayInvites.find(key);
                                if (found != m_displayInvites.end() &&
                                    (reply.TargetDeviceId == found->second->TargetDeviceId || (!reply.Accepted && reply.TargetDeviceId.empty())))
                                {
                                    pending = found->second;
                                    m_displayInvites.erase(found);
                                }
                            }
                            if (pending) pending->Completion.set_value(std::move(reply));
                        }
                        else if (kind == L"relay_fallback" || kind == L"relay_queue")
                        {
                            RelayFallbackRoute route;
                            route.RouteId = json.GetNamedString(L"routeId", L"");
                            route.SessionId = json.GetNamedString(L"sessionId", L"");
                            route.Channel = json.GetNamedString(L"channel", L"video");
                            if (route.Channel != L"audio") route.Channel = L"video";
                            route.RelayToken = json.GetNamedString(L"relayToken", L"");
                            route.RelayPath = json.GetNamedString(L"relayPath", L"/relay");
                            route.AudioRelayToken = json.GetNamedString(L"audioRelayToken", L"");
                            route.AudioRelayPath = json.GetNamedString(L"audioRelayPath", L"/relay-audio");
                            route.FromDeviceId = json.GetNamedString(L"fromDeviceId", L"");
                            route.Unavailable = json.GetNamedBoolean(L"unavailable", false);
                            route.Queued = kind == L"relay_queue";
                            if (route.Queued)
                            {
                                route.QueuePosition = static_cast<int>(json.GetNamedNumber(L"position", 0));
                                route.QueueTotal = static_cast<int>(json.GetNamedNumber(L"total", 0));
                            }
                            route.Replacement = json.GetNamedBoolean(L"replacement", false);
                            if (json.HasKey(L"bitrateKbps") &&
                                json.GetNamedValue(L"bitrateKbps").ValueType() == winrt::Windows::Data::Json::JsonValueType::Number)
                            {
                                const double bitrate = json.GetNamedNumber(L"bitrateKbps");
                                if (std::isfinite(bitrate) && bitrate >= 1 && bitrate <= 100'000 && std::trunc(bitrate) == bitrate)
                                    route.InitialBitrateKbps = static_cast<int>(bitrate);
                            }
                            if (json.HasKey(L"relayNode") &&
                                json.GetNamedValue(L"relayNode").ValueType() == winrt::Windows::Data::Json::JsonValueType::Object)
                            {
                                const auto node = json.GetNamedObject(L"relayNode");
                                RelayNodeInfo info;
                                info.Label = node.GetNamedString(L"label", L"");
                                info.Isp = node.GetNamedString(L"isp", L"");
                                info.Address = node.GetNamedString(L"address", L"");
                                const auto region = node.GetNamedString(L"region", L"");
                                const auto city = node.GetNamedString(L"city", L"");
                                info.Location = !region.empty() && !city.empty() ? region + L" · " + city
                                    : !city.empty() ? city : !region.empty() ? region : node.GetNamedString(L"country", L"");
                                route.Node = std::move(info);
                            }
                            std::vector<RelayFallbackHandler> relayHandlers;
                            { std::lock_guard lock(mutex_); relayHandlers = relayFallbackHandlers_; }
                            for (auto const& handler : relayHandlers)
                            {
                                try { handler(route); }
                                catch (...) { Log("Relay fallback handler failed"); }
                            }
                        }
                        else if (kind == L"relay_auth_result")
                        {
                            auto sessionId = std::wstring(json.GetNamedString(L"sessionId", L""));
                            std::ranges::transform(sessionId, sessionId.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towupper(c)); });
                            const auto key = sessionId + L"\n" + std::wstring(json.GetNamedString(L"channel", L"")) +
                                L"\n" + std::wstring(json.GetNamedString(L"routeId", L""));
                            std::shared_ptr<std::promise<bool>> completion;
                            {
                                std::scoped_lock lock(mutex_);
                                if (auto found = relayProofChecks_.find(key); found != relayProofChecks_.end())
                                {
                                    completion = found->second;
                                    relayProofChecks_.erase(found);
                                }
                            }
                            if (completion) completion->set_value(json.GetNamedBoolean(L"ok", false));
                        }
                        else if (kind == L"session_end_ack")
                        {
                            const auto id = json.GetNamedString(L"sessionId", L"");
                            std::lock_guard lock(mutex_);
                            pendingSessionEnds_.erase(std::wstring(id));
                        }
                        else if (kind == L"session_end")
                        {
                            const auto id = std::wstring(json.GetNamedString(L"sessionId", L""));
                            if (!id.empty())
                            {
                                std::lock_guard lock(mutex_);
                                liveSessions_.erase(id);
                                pendingSessionEnds_.erase(id);
                                remotelyEndedSessions_.insert(id);
                                if (remotelyEndedSessions_.size() > 128) remotelyEndedSessions_.erase(remotelyEndedSessions_.begin());
                            }
                        }
                        else if (kind == L"session_confirm")
                        {
                            const auto id = std::wstring(json.GetNamedString(L"sessionId", L""));
                            if (!id.empty())
                            {
                                std::lock_guard lock(mutex_);
                                if (!pendingSessionEnds_.contains(id)) liveSessions_[id] = {serverUrl_, deviceId_};
                            }
                        }
                        else if (kind == L"auth_updated")
                        {
                            const bool accountAuthenticated = json.GetNamedBoolean(L"accountAuthenticated", false);
                            m_accountAuthenticated = accountAuthenticated;
                            {
                                std::lock_guard lock(mutex_);
                                authUpdatePending_ = false;
                                if (accountAuthenticated) rejectedAuthDeviceId_.clear();
                            }
                            authChanged_.notify_all();
                            SendStatusIfNeeded();
                            Log("Signaling account authentication updated");
                        }
                        else if (kind == L"account_devices_sync")
                        {
                            bool hasAccountToken{};
                            {
                                std::lock_guard lock(mutex_);
                                hasAccountToken = !ltoken_.empty();
                            }
                            if (hasAccountToken)
                            {
                                m_accountAuthenticated = true;
                                std::lock_guard lock(mutex_);
                                rejectedAuthDeviceId_.clear();
                                authUpdatePending_ = false;
                            }
                            authChanged_.notify_all();
                            SendStatusIfNeeded();
                        }
                        else if (kind == L"account_revoked")
                        {
                            m_accountAuthenticated = false;
                            {
                                std::lock_guard lock(mutex_);
                                if (!ltoken_.empty()) SecureZeroMemory(ltoken_.data(), ltoken_.size() * sizeof(wchar_t));
                                ltoken_.clear();
                                authUpdatePending_ = false;
                                rejectedAuthDeviceId_.clear();
                            }
                            authChanged_.notify_all();
                            SendStatusIfNeeded();
                            Log("Signaling server revoked the account session");
                        }
                        else if (kind == L"error")
                        {
                            Log("Signaling server returned an error");
                        }
                        std::vector<MessageHandler> handlers;
                        {
                            std::lock_guard lock(mutex_);
                            handlers = messageHandlers_;
                        }
                        if (!suppressHandlers)
                            for (auto const& handler : handlers)
                            {
                                try { handler(json); }
                                catch (...) { Log("Signaling message handler failed"); }
                            }
                    }
                    catch (winrt::hresult_error const&) {}
                    message.clear();
                }
                heartbeat.request_stop();
                heartbeat.join();
                connected_ = false;
                m_guestControllerPolicy = false;
                m_accountAuthenticated = false;
                {
                    std::lock_guard lock(mutex_);
                    authUpdatePending_ = false;
                }
                authChanged_.notify_all();
                {
                    std::lock_guard lock(socketMutex_);
                    socket_ = nullptr;
                }
                WinHttpWebSocketClose(webSocket.get(), WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
            }
            catch (std::exception const& error)
            {
                connected_ = false;
                m_guestControllerPolicy = false;
                m_accountAuthenticated = false;
                {
                    std::lock_guard lock(mutex_);
                    authUpdatePending_ = false;
                }
                authChanged_.notify_all();
                {
                    std::lock_guard lock(socketMutex_);
                    socket_ = nullptr;
                }
                Log(std::string("Signaling reconnect: ") + error.what());
            }
            CloseNativeHandle(std::exchange(m_onlineMarker, nullptr));
            for (int i = 0; i < 20 && !stopToken.stop_requested() && generation == m_reconnectGeneration.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}
