module;

#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <wil/resource.h>

module Osmium.Core.RemoteSessionCoordinator;

import std;
import Osmium.Core.AppVersionInfo;
import winrt_base;
import winrt.Windows.Data.Json;
import Osmium.Core.DeviceIdentity;
import Osmium.Core.LocalizationService;
import Osmium.Core.OsmiumSettings;
import Osmium.Core.AuxTransferTypes;
import Osmium.Core.ClipboardService;
import Osmium.Core.FileWorkspaceHost;
import Osmium.Core.FileWorkspaceClient;
import Osmium.Core.FileWorkspaceStorage;
import Osmium.Core.WindowsFileClipboardService;
import Osmium.Core.DirectRelayRecovery;
import Osmium.Core.CloudRelayTransport;
import Osmium.Core.WindowsWallpaper;
import Osmium.Core.WindowsCompatibility;
import Osmium.Core.WindowsPowerManagement;
import Osmium.Core.NativeEngineApi;
import Osmium.Core.AccountModels;
import Osmium.Core.LanMediaOffer;
import Osmium.Core.LanNetwork;
import Osmium.Core.LanProtocol;
import Osmium.Core.SessionCrypto;

namespace Osmium::Core
{
    namespace
    {
        constexpr std::uint8_t StandaloneFilePacketType = 0x40;
        constexpr std::array<std::byte, 1> StandaloneFileClose{ std::byte{} };

        std::wstring_view WorkspaceConnectionErrorKey(std::wstring_view code)
        {
            if (code == L"FILE_TRANSFER_P2P_REQUIRED") return L"FileTransfer_P2pRequired";
            if (code == L"AUTH_TIMEOUT") return L"Conn_AuthTimeout";
            if (code == L"BRIDGE_TIMEOUT") return L"Conn_BridgeTimeout";
            if (code == L"HOST_BUSY") return L"Peer_RemoteUpdateBusy";
            if (code == L"FILE_TRANSFER_NOT_ALLOWED" || code == L"FILE_TRANSFER_DISABLED")
                return L"FileTransfer_StandaloneDenied";
            return L"FileTransfer_ChannelUnavailable";
        }

        bool IsFileWorkspaceP2p(Engine const& engine, Engine::Transport const& transport)
        {
            const auto route = engine.TransportRoute(transport);
            return route >= 1 && route <= 3;
        }

        bool ConnectFileWorkspace(Engine& engine, Engine::Transport const& transport, std::span<std::uint8_t const> token,
                                  int role, std::wstring_view candidates, OsmiumSettings const& settings,
                                  std::stop_token cancellation)
        {
            for (int i = 0; i < settings.EffectiveP2pMaxAttempts() && !cancellation.stop_requested(); ++i)
            {
                if (engine.ConnectPeer(transport, token, role, candidates, settings.EffectiveP2pPunchTimeoutMs()))
                    return IsFileWorkspaceP2p(engine, transport);
            }
            return false;
        }

        void PollStandaloneFilePackets(Engine const& engine, Engine::Transport const& transport,
                                       AuxTransferChannel& aux,
                                       std::function<bool()> const& allowed, std::function<void()> const& peerReady)
        {
            using namespace std::chrono;
            std::array<std::byte, 1240> buffer;
            auto lastReceived = steady_clock::now();
            auto nextKeepalive = lastReceived;
            bool ready{};
            while (allowed() && IsFileWorkspaceP2p(engine, transport))
            {
                const auto now = steady_clock::now();
                if (now - lastReceived >= seconds(20)) break;
                if (now >= nextKeepalive)
                {
                    engine.SendTransportPacket(transport, StandaloneFilePacketType, {});
                    nextKeepalive = now + seconds(2);
                }
                std::uint8_t type{};
                std::int32_t size{};
                const auto status = engine.ReceiveTransportPacket(transport, type, buffer, 100, size);
                if (status == -2 || status == 0) continue;
                if (status < 0 || !allowed()) break;
                if (type != StandaloneFilePacketType) continue;
                if (size == 1 && buffer[0] == StandaloneFileClose.front()) return;
                lastReceived = steady_clock::now();
                if (!ready)
                {
                    ready = true;
                    peerReady();
                }
                if (size > 0 && static_cast<std::size_t>(size) <= buffer.size())
                    aux.HandleIncomingPacket(std::span{buffer}.first(static_cast<std::size_t>(size)));
            }
            if (IsFileWorkspaceP2p(engine, transport))
                engine.SendTransportPacket(transport, StandaloneFilePacketType, StandaloneFileClose);
        }

        template<class Workspace, class Control>
        void SetStandaloneFileHandlers(AuxTransferChannel& channel,
                                       std::shared_ptr<Workspace> const& workspace, Control control)
        {
            const std::weak_ptr<Workspace> weak = workspace;
            channel.SetSmallPacketReceivedHandler([weak, control](AuxTransferType type, std::vector<std::byte> packet,
                                                                 std::optional<std::uint32_t>)
            {
                if (type != AuxTransferType::FileWorkspaceControl) return false;
                const auto attached = weak.lock();
                if (!attached) return false;
                std::invoke(control, *attached, packet);
                return true;
            });
            channel.SetIncomingFileStartedHandler([weak](std::uint32_t grant, std::int64_t size)
            {
                if (const auto attached = weak.lock()) return attached->OpenIncomingFile(grant, size);
                return false;
            });
            channel.SetReceivedHandler([weak](AuxTransferType type, std::filesystem::path const& path,
                                               std::wstring_view, std::int32_t, std::uint32_t grant,
                                               std::uint32_t, bool, std::optional<std::uint32_t>)
            {
                if (type != AuxTransferType::FileWorkspaceData) return false;
                const auto attached = weak.lock();
                if (!attached) return false;
                std::error_code error;
                const auto size = std::filesystem::file_size(path, error);
                return !error && size <= static_cast<std::uintmax_t>(std::numeric_limits<std::int64_t>::max()) &&
                    attached->HandleIncomingFile(grant, path, static_cast<std::int64_t>(size));
            });
        }

        std::filesystem::path ClipboardStagingDirectory(std::wstring_view role, std::wstring_view sessionId)
        {
            std::wstring safeName;
            safeName.reserve(sessionId.size());
            for (const wchar_t value : sessionId)
            {
                const bool asciiAlphaNumeric = (value >= L'a' && value <= L'z') || (value >= L'A' && value <= L'Z') ||
                    (value >= L'0' && value <= L'9');
                safeName.push_back(asciiAlphaNumeric || value == L'-' || value == L'_' ? value : L'_');
            }
            if (safeName.empty() || safeName == L"." || safeName == L"..") safeName = L"session";
            return ClipboardService::StagingRootDirectory() / role / safeName;
        }

        std::array<std::uint8_t, 16> CreateSessionToken()
        {
            std::array<std::uint8_t, 16> token{};
            if (BCryptGenRandom(nullptr, token.data(), static_cast<ULONG>(token.size()),
                                BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) winrt::throw_last_error();
            return token;
        }

        std::wstring ToHex(std::span<std::uint8_t const> bytes)
        {
            constexpr wchar_t digits[] = L"0123456789ABCDEF";
            std::wstring result;
            result.reserve(bytes.size() * 2);
            for (auto byte : bytes)
            {
                result.push_back(digits[byte >> 4]);
                result.push_back(digits[byte & 15]);
            }
            return result;
        }

        std::wstring FormatLanAddress(LanIPv4Address const& address)
        {
            return std::format(L"{}.{}.{}.{}", static_cast<unsigned>(address[0]),
                               static_cast<unsigned>(address[1]), static_cast<unsigned>(address[2]),
                               static_cast<unsigned>(address[3]));
        }

        std::vector<std::uint8_t> FromHex(std::wstring_view text)
        {
            if (text.size() != 32) throw std::invalid_argument("Invalid session token");
            auto digit = [](wchar_t value)
                {
                    if (value >= L'0' && value <= L'9') return static_cast<int>(value - L'0');
                    if (value >= L'A' && value <= L'F') return static_cast<int>(value - L'A' + 10);
                    if (value >= L'a' && value <= L'f') return static_cast<int>(value - L'a' + 10);
                    return -1;
                };
            std::vector<std::uint8_t> result(16);
            for (std::size_t i = 0; i < result.size(); ++i)
            {
                const int high = digit(text[2 * i]);
                const int low = digit(text[2 * i + 1]);
                if (high < 0 || low < 0) throw std::invalid_argument("Invalid session token");
                result[i] = static_cast<std::uint8_t>((high << 4) | low);
            }
            return result;
        }

        bool ConstantTimeEquals(std::span<std::uint8_t const> left, std::span<std::uint8_t const> right)
        {
            if (left.size() != right.size()) return false;
            std::uint8_t difference = 0;
            for (std::size_t i = 0; i < left.size(); ++i) difference |= left[i] ^ right[i];
            return difference == 0;
        }

        std::wstring JsonString(winrt::Windows::Data::Json::JsonObject const& object, wchar_t const* name)
        {
            if (!object.HasKey(name)) return {};
            const auto value = object.GetNamedValue(name);
            return value.ValueType() == winrt::Windows::Data::Json::JsonValueType::String
                ? std::wstring(value.GetString()) : std::wstring{};
        }

        bool JsonBool(winrt::Windows::Data::Json::JsonObject const& object, wchar_t const* name, bool fallback)
        {
            if (!object.HasKey(name)) return fallback;
            const auto value = object.GetNamedValue(name);
            return value.ValueType() == winrt::Windows::Data::Json::JsonValueType::Boolean
                ? value.GetBoolean() : fallback;
        }

        void SendSessionWallpaper(std::stop_token stop, std::weak_ptr<AuxTransferChannel> weakChannel)
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline)
            {
                const auto channel = weakChannel.lock();
                if (!channel) return;
                const auto features = channel->ReadFeatures();
                if (features.Stopped || !features.Local.FileTransferEnabled) return;
                if (features.Remote)
                {
                    if (!features.CanSendFiles()) return;
                    try
                    {
                        winrt::init_apartment(winrt::apartment_type::multi_threaded);
                        const auto jpeg = WindowsWallpaper::TryGetCompressedWallpaperJpeg();
                        winrt::uninit_apartment();
                        if (!stop.stop_requested()) channel->SendDesktopWallpaper(jpeg);
                    }
                    catch (winrt::hresult_error const&)
                    {
                    }
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }

        Engine::ClientProfile BuildClientProfile(OsmiumSettings const& preferences, std::wstring_view targetDeviceId)
        {
            Engine::ClientProfile profile;
            const bool customResolution = preferences.TargetWidth > 0 && preferences.TargetHeight > 0;
            profile.targetWidth = customResolution ? preferences.TargetWidth : 0;
            profile.targetHeight = customResolution ? preferences.TargetHeight : 0;
            profile.fps = OsmiumSettings::ResolveStreamFps(preferences.Fps);
            profile.bitrateKbps = preferences.AutoAdjustBitrate
                ? OsmiumSettings::GetDefaultBitrateKbps(profile.targetWidth, profile.targetHeight, profile.fps,
                                                        preferences.EnableYuv444)
                : preferences.BitrateKbps;
            profile.windowMode = static_cast<int>(preferences.WindowMode);
            profile.codecPreference = static_cast<int>(preferences.VideoCodec);
            profile.decoderPreference = static_cast<int>(preferences.VideoDecoderMode);
            profile.captureSysKeysMode = static_cast<int>(preferences.CaptureSysKeys);
            profile.enableVsync = preferences.EnableVsync;
            profile.enableHdr = preferences.EnableHdr;
            profile.enableYuv444 = preferences.EnableYuv444;
            profile.showPerformanceOverlay = preferences.ShowPerformanceOverlay;
            profile.absoluteMouseMode = preferences.AbsoluteMouseMode;
            profile.mouseMode = static_cast<int>(preferences.PreferredMouseMode);
            profile.absoluteTouchMode = preferences.AbsoluteTouchMode;
            profile.swapMouseButtons = preferences.SwapMouseButtons;
            profile.reverseScrollDirection = preferences.ReverseScrollDirection;
            profile.multiController = preferences.MultiController;
            profile.swapFaceButtons = preferences.SwapFaceButtons;
            profile.gamepadMouse = preferences.GamepadMouse;
            profile.backgroundGamepad = preferences.BackgroundGamepad;
            profile.keepAwake = preferences.KeepAwake;
            profile.muteOnFocusLoss = preferences.MuteOnFocusLoss;
            profile.localMicDeviceId = winrt::to_string(preferences.PreferredLocalMicDeviceId);
            profile.preferredDecoderGpuId = winrt::to_string(preferences.PreferredDecoderGpuId);
            if (const auto saved = preferences.RemoteSessionProfiles.find(targetDeviceId);
                saved != preferences.RemoteSessionProfiles.end())
            {
                const auto& perDevice = saved->second;
                const bool perDeviceResolution = perDevice.TargetWidth > 0 && perDevice.TargetHeight > 0;
                profile.targetWidth = perDeviceResolution ? perDevice.TargetWidth : 0;
                profile.targetHeight = perDeviceResolution ? perDevice.TargetHeight : 0;
                if (perDevice.Fps != 0) profile.fps = OsmiumSettings::ResolveStreamFps(perDevice.Fps);
                if (perDevice.AutoAdjustBitrate)
                    profile.bitrateKbps = OsmiumSettings::GetDefaultBitrateKbps(profile.targetWidth,
                                                                                profile.targetHeight, profile.fps, perDevice.EnableYuv444);
                else if (perDevice.BitrateKbps > 0) profile.bitrateKbps = perDevice.BitrateKbps;
                profile.enableHdr = perDevice.EnableHdr;
                profile.enableYuv444 = perDevice.EnableYuv444;
                profile.enableVsync = perDevice.EnableVsync;
                if (perDevice.MouseMode) profile.mouseMode = static_cast<int>(*perDevice.MouseMode);
                profile.enableVirtualSpeaker = perDevice.VirtualSpeaker;
                profile.enableVirtualMic = perDevice.VirtualMic;
                if (!perDevice.LocalMicDeviceId.empty()) profile.localMicDeviceId = winrt::to_string(perDevice.LocalMicDeviceId);
            }
            return profile;
        }

        LanRejection RejectionForLanError(LanRemoteException const& error) noexcept
        {
            const auto& key = error.ResourceKey();
            if (key == L"Lan_ErrorBusy") return LanRejection::Busy;
            if (key == L"Lan_ErrorNotPaired") return LanRejection::NotPaired;
            if (key == L"Lan_ErrorPairDeclined") return LanRejection::Declined;
            if (key == L"Lan_ErrorPairingClosed") return LanRejection::PairingClosed;
            if (key == L"Lan_ErrorTrustFull") return LanRejection::TrustListFull;
            return LanRejection::Unavailable;
        }
    }

    // Per-session resource bundle for one outbound connection. The coordinator map and active
    // worker/event handlers retain this record as needed; transport, relay, embedded rendering,
    // Aux transfer, file workspace, and port mapping state never route through another session's slot.
    // 会话资源归属（session ownership）由这条记录明确绑定到 session ID。
    struct RemoteSessionCoordinator::PendingSession
    {
        std::wstring id;
        std::wstring targetDeviceId;
        std::wstring accessCode;
        std::wstring fileOwnerAccount;
        // The request mode comes from its UI/API entry point; being signed in alone does not make a manual-code request same-account.
        // 连接模式必须由入口显式决定，不能仅根据本机是否登录来推断。
        bool sameAccountConnect{};
        // Matches the C# 16 Mbps fallback; both route ID and quota are protected by coordinator mutex_.
        // 每个会话单独维护中继路线和配额，避免不同窗口共用限速状态。
        std::wstring relayBitrateRouteId;
        int relayBitrateLimitKbps{ 16000 };
        std::array<std::uint8_t, 16> token{};
        std::optional<EcdhKeyPair> keyPair;
        Engine::Transport transport;
        std::vector<std::uint8_t> publicKey;
        std::vector<std::uint8_t> sessionKey;
        std::array<std::uint8_t, 32> authTag{};
        std::uint32_t lastRemoteClipboardSequence{}; // protected by coordinator mutex
        bool encryptionEnabled{ true };
        bool fileTransferOnly{};
        bool relayOnly{};
        bool viewOnly{};
        bool bridgeStarted{}; // protected by coordinator mutex
        bool fileAuthSent{}; // protected by coordinator mutex
        std::chrono::steady_clock::time_point fileHandshakeDeadline{};
        bool isLan{};
        std::atomic_bool cancelled{};
        std::stop_source cancellation;
        std::shared_ptr<std::atomic_bool> automaticRelayFallback{ std::make_shared<std::atomic_bool>(true) };
        std::shared_ptr<EmbeddedClientSession> embedded; // protected by coordinator mutex
        std::shared_ptr<AuxTransferChannel> aux;
        std::shared_ptr<WindowsFileClipboardService> fileClipboard;
        std::shared_ptr<PortMappingBridge> portMapping;
        std::shared_ptr<FileWorkspaceClient> fileWorkspace;
        std::shared_ptr<DirectRelayRecovery> relay;
    };

    struct RemoteSessionCoordinator::PendingHostSession
    {
        std::wstring id;
        std::wstring clientDeviceId;
        std::wstring clientName;
        bool sameAccount{};
        bool fileTransferOnly{};
        std::wstring controllerUserId;
        bool virtualDisplayGranted{}; // protected by coordinator mutex
        std::chrono::steady_clock::time_point startedAt;
        std::vector<std::uint8_t> token;
        std::vector<std::uint8_t> clientPublicKey;
        EcdhKeyPair keyPair;
        std::vector<std::uint8_t> publicKey;
        std::array<std::uint8_t, 16> nonce{};
        std::array<std::uint8_t, 32> temporaryTag{};
        std::array<std::uint8_t, 32> fixedTag{};
        std::vector<std::uint8_t> sessionKey;
        Engine::Transport transport;
        bool established{}; // protected by coordinator mutex; set only after peer confirmation/ LAN Ready
        std::optional<std::uint32_t> hostDisplayBehaviorSlot; // protected by coordinator mutex
        // Published by the signaling reader under mutex_. An empty candidate list is
        // a valid relay-only bridge and must be distinguishable from no bridge yet.
        std::optional<std::wstring> bridgeCandidates;
        std::condition_variable_any bridgeReady;
        bool hasFixedCode{};
        bool encryptionEnabled{ true };
        bool relayOnly{};
        bool viewOnly{};
        bool webClient{};
        bool isLan{};
        bool setupInProgress{}; // protected by coordinator mutex
        std::atomic_bool cancelled{};
        std::atomic_bool finished{};
        std::stop_source cancellation;
        std::atomic<void*> nativeHost{};
        RemoteSessionCoordinator::DriverApprovalHandler driverApprovalHandler;
        std::shared_ptr<AuxTransferChannel> aux;
        std::shared_ptr<WindowsFileClipboardService> fileClipboard;
        std::shared_ptr<PortMappingBridge> portMapping;
        std::shared_ptr<FileWorkspaceHost> fileWorkspace;
        std::shared_ptr<DirectRelayRecovery> relay;
        std::unique_ptr<WindowsEnergySaverSession> energySaver; // protected by coordinator mutex
        std::jthread wallpaperSender;
    };

    struct RemoteSessionCoordinator::ExtendedDisplaySession
    {
        std::wstring id, clientId, clientName, accountId, secret, clientKey, inviteId;
        std::array<std::uint8_t, 16> token{};
        std::optional<ExtendedDisplaySpec> spec;
        bool relayOnly{};
        // Signaling carries the two handshake messages independently.
        winrt::Windows::Data::Json::JsonObject auth{ nullptr }, bridge{ nullptr };
        DirectRelayRecovery* relay{}; // borrowed while holding the coordinator mutex
        std::optional<ActiveExtendedDisplay> active;
        Engine::Transport transport;
        bool peerEnded{}; // protected by coordinator mutex
        std::stop_source cancel;
        std::condition_variable_any changed;
        std::atomic_bool nativeEnded{};
        std::atomic_bool finished{};
        std::atomic_bool notifyPeer{ true };
        std::jthread worker;
    };

    std::int32_t RemoteSessionCoordinator::ConfirmDriverAction(void* context, std::int32_t actionType) noexcept
    {
        auto* session = static_cast<PendingHostSession*>(context);
        if (!session || session->cancelled || (actionType != 1 && actionType != 2)) return 0;
        try
        {
            return session->driverApprovalHandler &&
                session->driverApprovalHandler(session->clientName, actionType == 1, session->cancellation.get_token())
                ? 1 : 0;
        }
        catch (...)
        {
            return 0;
        }
    }

    RemoteSessionCoordinator::RemoteSessionCoordinator(Engine& engine, SignalingClient& signaling,
                                                       AccountService& account, SettingsService const& settings, LoggingService& logging,
                                                       DeviceWallpaperStore& wallpapers)
        : engine_(engine), signaling_(signaling), account_(account), profile_(settings.ReadLocalProfile()),
        appSettings_(settings.ReadSettings()), settingsService_(settings), dataDirectory_(settings.DataDirectory()),
        logging_(logging), wallpapers_(wallpapers)
    {
        if (!engine_.ApplyAdvancedTuning(appSettings_))
            logging_.Warn("Could not apply native advanced settings during coordinator initialization");
        CloudRelayTransport::ConfigureAdvancedTuning(appSettings_.EffectiveRelayMaxVideoQueueKb(),
            appSettings_.EffectiveRelaySendWindowMaxKb(), appSettings_.EffectiveRelaySilenceTimeoutMs());
        engine_.SetAuxDataHandler([this](std::span<std::uint8_t const> data)
                                  {
                                      HandleAuxData(data);
                                  });
        signaling_.SetRelayFallbackHandler([this](RelayFallbackRoute const& route)
                                           {
                                               HandleRelayFallback(route);
                                           });
        signaling_.AddMessageHandler([this](winrt::Windows::Data::Json::JsonObject const& message)
                                     {
                                         OnMessage(message);
                                     });
    }

    RemoteSessionCoordinator::~RemoteSessionCoordinator()
    {
        {
            std::lock_guard lock(mutex_); stopping_ = true;
        }
        try
        {
            StopClientSessions();
        }
        catch (...)
        {
        }
        try
        {
            StopHostSessions();
        }
        catch (...)
        {
        }
        // Join the signaling reader before destroying any state captured by its handlers.
        signaling_.Stop();
        engine_.SetAuxDataHandler({});
        signaling_.SetRelayFallbackHandler({});
        std::vector<std::jthread> workers;
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
            for (auto& worker : workers_) worker.request_stop();
            workers.swap(workers_);
            activeHostAux_.reset();
        }
        workers.clear();
        decltype(m_extendedDisplays) displays;
        {
            std::lock_guard lock(mutex_);
            displays.swap(m_extendedDisplays);
        }
        displays.clear();
        {
            std::lock_guard lock(mutex_);
            for (auto& [id, session] : sessions_)
            {
                if (session->relay) session->relay->Stop();
                if (session->fileWorkspace) session->fileWorkspace->Close();
                if (session->portMapping) session->portMapping->Stop();
                if (session->fileClipboard) session->fileClipboard->Stop();
                if (session->aux) session->aux->Stop();
                engine_.DestroyTransport(session->transport);
            }
            sessions_.clear();
            for (auto& [id, session] : hostSessions_)
            {
                if (session->relay) session->relay->Stop();
                if (session->fileWorkspace) session->fileWorkspace->Close();
                if (session->fileClipboard) session->fileClipboard->Stop();
                if (session->aux) session->aux->Stop();
                if (session->portMapping) session->portMapping->Stop();
                engine_.StopHostSession(session->nativeHost);
                engine_.DestroyTransport(session->transport);
            }
            hostSessions_.clear();
        }
    }

    RemoteConnectResult RemoteSessionCoordinator::Connect(std::wstring_view targetDeviceId,
                                                          std::wstring_view accessCode, bool viewOnly, bool relayOnly,
                                                          bool sameAccountConnect, bool fileTransferOnly)
    {
        sameAccountConnect = sameAccountConnect || fileTransferOnly;
        const auto target = DeviceIdentity::NormalizeDeviceId(targetDeviceId);
        if (target.size() < 6 || target.size() > 12) return { false,{}, L"Invalid device ID" };
        const bool hasAccessCode = std::ranges::any_of(accessCode, [](wchar_t character)
        {
            return !std::iswspace(character);
        });
        if (!sameAccountConnect && !hasAccessCode)
            return { false,{}, LocalizationService::GetString(L"Conn_InvalidCode") };
        if (!signaling_.IsConnected()) return { false,{}, L"Signaling is not connected" };
        if (!account_.IsLoggedIn() && !signaling_.GuestControllerEnabled())
            return { false,{}, LocalizationService::GetString(L"Conn_AccountRequired") };
        if (sameAccountConnect && !account_.IsLoggedIn())
            return { false,{}, LocalizationService::GetString(L"Conn_AccountRequired") };
        if (account_.IsLoggedIn())
        {
            // C# refreshes an expiring ltoken or repairs a stale signaling auth before it sends
            // a connect request; the 3-second wait lets the server bind this socket to the account.
            // ltoken（登录令牌）有效并不代表信令 WebSocket 已完成同账户认证。
            if (account_.IsLtokenExpiringSoon() || !signaling_.IsAccountAuthenticated())
            {
                if (signaling_.IsAccountDeviceIdentityRejected())
                    return { false,{}, LocalizationService::GetString(L"Acc_ErrAuthRequired") };

                const auto refreshed = account_.RefreshLtoken();
                const auto token = account_.CurrentLtoken();
                if (refreshed.ok && !token.empty())
                {
                    signaling_.UpdateAuthToken(token);
                    if (signaling_.IsConnected() && !signaling_.IsAccountAuthenticated())
                        static_cast<void>(signaling_.WaitForAccountAuth(std::chrono::seconds(3)));
                }
            }

            if (!account_.IsLoggedIn() || account_.CurrentLtoken().empty() ||
                (signaling_.IsAccountDeviceIdentityRejected() && !signaling_.IsAccountAuthenticated()))
                return { false,{}, LocalizationService::GetString(L"Acc_ErrAuthRequired") };
        }
        if (account_.IsLocked()) return { false,{}, LocalizationService::GetString(L"Acc_ErrLocked") };
        std::wstring fileOwnerAccount;
        if (fileTransferOnly)
        {
            if (!signaling_.IsAccountAuthenticated())
                return { false,{}, LocalizationService::GetString(L"Conn_AccountRequired") };
            std::lock_guard lock(mutex_);
            fileOwnerAccount = m_virtualDisplayAccountId;
            if (fileOwnerAccount.empty()) return { false,{}, LocalizationService::GetString(L"Conn_AccountRequired") };
        }
        if (const auto remaining = fileTransferOnly ? 0 : RemainingConnectCooldownMs(); remaining > 0)
            return { false,{}, L"Connection cooldown: " + std::to_wstring((static_cast<std::int64_t>(remaining) + 999) / 1000) + L" s" };
        enum class Conflict
        {
            None,
            AlreadyControlling,
            ReverseSession
        };
        // Called only while mutex_ is held. A duplicate target is rejected, while a distinct target
        // may establish another client session; hosting a different peer remains independent.
        // 按设备 ID 判断冲突，避免把“已有任意会话”误当成全局互斥。
        const auto findConflict = [&]
            {
                if (std::ranges::any_of(sessions_, [&](auto const& entry)
                                        {
                                            return entry.second && !entry.second->cancelled.load() &&
                                                entry.second->fileTransferOnly == fileTransferOnly && entry.second->targetDeviceId == target;
                                        }))
                    return Conflict::AlreadyControlling;
                if (fileTransferOnly) return Conflict::None;
                if (std::ranges::any_of(hostSessions_, [&](auto const& entry)
                                        {
                                            return entry.second && !entry.second->cancelled.load() &&
                                                !entry.second->fileTransferOnly && DeviceIdentity::NormalizeDeviceId(entry.second->clientDeviceId) == target;
                                        }))
                    return Conflict::ReverseSession;
                if (std::ranges::any_of(pendingIncomingHosts_, [&](auto const& entry)
                                        {
                                            return entry.second == target;
                                        }))
                    return Conflict::ReverseSession;
                if (std::ranges::any_of(m_extendedDisplays, [&](auto const& entry)
                                        {
                                            return entry.second && !entry.second->finished && entry.second->clientId == target;
                                        }))
                    return Conflict::ReverseSession;
                return Conflict::None;
            };
        const auto conflictResult = [](Conflict conflict)
            {
                if (conflict == Conflict::AlreadyControlling)
                    return RemoteConnectResult{ false,{}, LocalizationService::GetString(L"Conn_AlreadyControlling") };
                if (conflict == Conflict::ReverseSession)
                    return RemoteConnectResult{ false,{}, LocalizationService::GetString(L"Conn_ReverseSession") };
                return RemoteConnectResult{};
            };
        try
        {
            OsmiumSettings preferences;
            {
                std::lock_guard lock(profileMutex_); preferences = appSettings_;
            }
            relayOnly = !fileTransferOnly && (relayOnly || preferences.ConnectionMode == RemoteConnectionMode::RelayOnly);
            bool stopping{};
            Conflict conflict{ Conflict::None };
            {
                std::lock_guard lock(mutex_);
                stopping = stopping_;
                if (!stopping) conflict = findConflict();
            }
            if (stopping) return { false,{}, L"Session coordinator is stopping" };
            if (conflict != Conflict::None) return conflictResult(conflict);
            auto session = std::make_shared<PendingSession>();
            session->keyPair.emplace();
            session->token = CreateSessionToken();
            session->id = ToHex(session->token);
            session->targetDeviceId = target;
            session->accessCode = accessCode;
            session->sameAccountConnect = sameAccountConnect;
            session->viewOnly = viewOnly;
            session->fileTransferOnly = fileTransferOnly;
            session->fileOwnerAccount = std::move(fileOwnerAccount);
            if (!fileTransferOnly)
                session->automaticRelayFallback->store(preferences.AutomaticRelayFallback, std::memory_order_relaxed);
            session->relayOnly = relayOnly;
            session->encryptionEnabled = fileTransferOnly || preferences.EnableEncryption;
            session->publicKey = session->keyPair->PublicKeySubjectPublicKeyInfo();
            auto [stunHost, stunPort] = signaling_.StunEndpoint();
            if (stunHost.empty())
            {
                stunHost = L"stun.l.google.com";
                stunPort = 19302;
            }
            session->transport = engine_.CreateTransportWithProbeTimeout(
                stunHost, stunPort, preferences.EffectiveStunProbeTimeoutMs(),
                !fileTransferOnly && (relayOnly || preferences.ConnectionMode == RemoteConnectionMode::DirectOnly));
            if (!session->transport.handle) return { false, session->id, L"Could not create a local transport" };
            auto releaseUnpublished = wil::scope_exit([this, &session] noexcept
            {
                session->relay.reset();
                engine_.DestroyTransport(session->transport);
            });
            if (!fileTransferOnly)
            {
                engine_.SetAutomaticRelayFallback(session->transport, preferences.AutomaticRelayFallback);
                session->relay = std::make_shared<DirectRelayRecovery>(engine_, signaling_, logging_, session->transport,
                    session->id, session->token, 1, preferences, session->automaticRelayFallback);
            }
            const auto candidates = winrt::Windows::Data::Json::JsonArray::Parse(session->transport.candidatesJson);
            bool inserted{};
            // Transport creation is deliberately outside mutex_. Recheck the target conflict here
            // before publishing the session so concurrent Connect calls cannot reserve the same peer.
            // 先做轻量预检，再在发布前复核，避免持锁调用引擎或信令代码。
            {
                std::lock_guard lock(mutex_);
                stopping = stopping_;
                if (!stopping) conflict = findConflict();
                if (!stopping && conflict == Conflict::None)
                {
                    if (fileTransferOnly)
                        session->fileHandshakeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
                    inserted = sessions_.emplace(session->id, session).second;
                }
            }
            if (stopping || conflict != Conflict::None || !inserted)
            {
                if (stopping) return { false,{}, L"Session coordinator is stopping" };
                if (conflict != Conflict::None) return conflictResult(conflict);
                return { false,{}, L"Could not reserve a remote session" };
            }
            releaseUnpublished.release();
            try
            {
                const bool sent = signaling_.SendConnectRequest(session->id, target, winrt::to_hstring(Base64Encode(session->publicKey)),
                                                               candidates, session->encryptionEnabled, sameAccountConnect, viewOnly,
                                                               relayOnly, fileTransferOnly);
                if (fileTransferOnly && !sent)
                {
                    Cancel(session->id);
                    return { false,{}, LocalizationService::GetString(L"FileTransfer_ChannelUnavailable") };
                }
                if (!fileTransferOnly) SetState(L"Connection request sent");
            }
            catch (...)
            {
                Cancel(session->id);
                throw;
            }
            return { true, session->id, L"Connection request sent" };
        }
        catch (winrt::hresult_error const& error)
        {
            logging_.Warn("Could not start a remote session: " + winrt::to_string(error.message()));
            return { false,{}, L"Could not start a remote session" };
        }
        catch (std::exception const& error)
        {
            logging_.Warn(std::string("Could not start remote session: ") + error.what());
            return { false,{}, L"Could not start a remote session" };
        }
    }

    void RemoteSessionCoordinator::Cancel(std::wstring_view sessionId, std::wstring const& error)
    {
        CancelClient(sessionId, error, false);
    }

    void RemoteSessionCoordinator::ExpireWorkspaceHandshake(std::wstring_view sessionId)
    {
        CancelClient(sessionId, {}, true);
    }

    void RemoteSessionCoordinator::CancelClient(std::wstring_view sessionId, std::wstring const& error, bool expiredWorkspaceOnly)
    {
        std::shared_ptr<PendingSession> session;
        std::shared_ptr<EmbeddedClientSession> embedded;
        bool workerOwnsTransport{};
        {
            std::lock_guard lock(mutex_);
            const auto found = sessions_.find(sessionId);
            if (found == sessions_.end()) return;
            session = found->second;
            // Race bridge_ready under the same lock. Once the direct worker takes over,
            // only its transport deadlines and explicit cancellation apply.
            if (expiredWorkspaceOnly && (!session->fileTransferOnly || session->bridgeStarted ||
                std::chrono::steady_clock::now() < session->fileHandshakeDeadline)) return;
            if (session->cancelled.exchange(true)) return;
            workerOwnsTransport = session->bridgeStarted;
            session->cancellation.request_stop();
            embedded = session->embedded;
            if (!workerOwnsTransport) sessions_.erase(found);
        }
        if (embedded) embedded->RequestStop();
        if (session->relay) session->relay->Cancel();
        if (!workerOwnsTransport)
        {
            if (session->relay) session->relay->Stop();
            engine_.DestroyTransport(session->transport);
        }
        if (!session->isLan)
        {
            try
            {
                signaling_.SendSessionEnd(session->id, session->targetDeviceId, L"CONNECTION_ENDED", L"client", false);
            }
            catch (...)
            {
            }
        }
        if (!session->fileTransferOnly) SetState(L"Connection cancelled");
        if (!workerOwnsTransport)
            NotifyClientFinished(session->id, expiredWorkspaceOnly
                ? LocalizationService::GetString(session->fileAuthSent ? L"Conn_BridgeTimeout" : L"Conn_AuthTimeout") : error);
    }

    void RemoteSessionCoordinator::FinishLanClientSession(std::shared_ptr<PendingSession> const& session) noexcept
    {
        if (!session) return;
        session->cancelled.store(true, std::memory_order_release);
        session->cancellation.request_stop();
        if (session->embedded)
        {
            session->embedded->RequestStop();
            try
            {
                session->embedded->WaitUntilFinished();
            }
            catch (...)
            {
            }
            session->embedded->Unregister();
        }
        if (session->fileClipboard) session->fileClipboard->Stop();
        if (session->aux) session->aux->Stop();
        if (session->portMapping) session->portMapping->Stop();
        if (session->fileWorkspace) session->fileWorkspace->Close();
        engine_.DestroyTransport(session->transport);
        {
            std::lock_guard lock(mutex_);
            const auto found = sessions_.find(session->id);
            if (found != sessions_.end() && found->second == session) sessions_.erase(found);
        }
        try
        {
            NotifyClientFinished(session->id);
        }
        catch (...)
        {
        }
        try
        {
            SetState(L"LAN remote session ended");
        }
        catch (...)
        {
        }
    }

    void RemoteSessionCoordinator::RunLanController(LanChannel channel, LanIdentityStore& identities,
                                                    std::wstring hostName, std::stop_token cancellation)
    {
        const auto fingerprint = channel.PeerFingerprint();
        const auto targetDeviceId = L"lan:" + fingerprint;
        if (!identities.Find(fingerprint, false)) throw LanRemoteException(L"Lan_ErrorNotPaired");

        auto session = std::make_shared<PendingSession>();
        session->token = CreateSessionToken();
        session->id = L"lan:" + ToHex(session->token);
        session->targetDeviceId = targetDeviceId;
        session->isLan = true;
        session->automaticRelayFallback->store(false, std::memory_order_relaxed);

        std::stop_source operationSource;
        auto propagateStop = [&operationSource]
            {
                operationSource.request_stop();
            };
        std::stop_callback callerStop(cancellation, propagateStop);
        std::stop_callback sessionStop(session->cancellation.get_token(), propagateStop);
        const auto operation = operationSource.get_token();
        const auto setupDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(45);

        std::uint16_t localPort{};
        const auto localEndpoint = channel.Local();
        session->transport = engine_.CreateLanTransport(LanIPv4Number(localEndpoint.Address), localPort);
        if (!session->transport.handle || localPort == 0) throw LanRemoteException(L"Lan_ErrorMedia");

        try
        {
            std::lock_guard lock(mutex_);
            const auto lanClientCount = static_cast<std::size_t>(std::ranges::count_if(sessions_, [](auto const& entry)
                                                                                       {
                                                                                           return entry.second && entry.second->isLan;
                                                                                       }));
            const bool duplicateTarget = std::ranges::any_of(sessions_, [&](auto const& entry)
                                                             {
                                                                 return entry.second && entry.second->targetDeviceId == targetDeviceId;
                                                             });
            const bool duplicateHost = std::ranges::any_of(hostSessions_, [&](auto const& entry)
                                                           {
                                                               return entry.second && entry.second->clientDeviceId == targetDeviceId;
                                                           });
            const bool pendingHost = std::ranges::any_of(pendingIncomingHosts_, [&](auto const& entry)
                                                         {
                                                             return entry.second == targetDeviceId;
                                                         });
            if (stopping_ || lanClientCount >= MaxLanClientSessions || duplicateTarget || duplicateHost || pendingHost)
                throw LanRemoteException(L"Lan_ErrorBusy");
            session->bridgeStarted = true;
            if (!sessions_.emplace(session->id, session).second)
                throw LanRemoteException(L"Lan_ErrorBusy");
        }
        catch (...)
        {
            engine_.DestroyTransport(session->transport);
            throw;
        }

        struct LanControlState final
        {
            std::mutex Gate;
            std::condition_variable_any Changed;
            std::exception_ptr Failure;
            bool Established{};
            bool PeerClosed{};
        } control;
        std::stop_source monitorStop;
        std::stop_callback stopMonitor(operation, [&monitorStop]
                                       {
                                           monitorStop.request_stop();
                                       });
        std::shared_ptr<EmbeddedClientSession> embedded;
        std::jthread monitor;

        try
        {
            std::array<std::byte, 2> request{
                static_cast<std::byte>(localPort >> 8), static_cast<std::byte>(localPort & 0xFF) };
            channel.Send(LanMessage::Connect, request, operation, setupDeadline);
            OsmiumSettings preferences;
            {
                std::lock_guard lock(profileMutex_);
                preferences = appSettings_;
            }
            auto profile = BuildClientProfile(preferences, targetDeviceId);
            profile.windowTitle = winrt::to_string(winrt::hstring(L"Osmium - " + hostName));
            {
                auto offer = LanMediaOffer::Decode(
                    channel.Expect(LanMessage::MediaOffer, LanMediaOffer::Size, operation, setupDeadline));
                const auto remoteEndpoint = channel.Remote();
                if (!engine_.ConnectLanTransport(session->transport, LanIPv4Number(remoteEndpoint.Address),
                                                 offer.Port(), 1, offer.Key()))
                    throw LanRemoteException(L"Lan_ErrorMedia");
                if (engine_.AuthenticateClient(session->transport, offer.AuthTag(), profile, 4000) != Engine::AuthResult::Accepted)
                    throw LanRemoteException(L"Lan_ErrorMedia");
            }
            if (!identities.Find(fingerprint, false)) throw LanRemoteException(L"Lan_ErrorNotPaired");
            if (operation.stop_requested()) throw std::system_error(
                std::make_error_code(std::errc::operation_canceled), "LAN client session cancelled");

            embedded = std::make_shared<EmbeddedClientSession>(engine_, session->id, targetDeviceId,
                                                               session->transport, profile, preferences, false, session->automaticRelayFallback, hostName);
            if (!embedded->Register()) throw LanRemoteException(L"Lan_ErrorBusy");
            {
                std::lock_guard lock(mutex_);
                if (stopping_ || session->cancelled || operation.stop_requested())
                {
                    embedded->RequestStop();
                    throw std::system_error(std::make_error_code(std::errc::operation_canceled),
                                            "LAN client session cancelled");
                }
                session->embedded = embedded;
            }

            std::function<bool(std::wstring const&)> launchWindow;
            {
                std::lock_guard lock(mutex_);
                launchWindow = clientWindowHandler_;
            }
            if (!launchWindow || !launchWindow(session->id)) throw LanRemoteException(L"Lan_ErrorUnavailable");

            monitor = std::jthread([&channel, &control, &monitorStop, session, embedded, setupDeadline]
            (std::stop_token threadStop)
                                   {
                                       std::stop_callback localStop(threadStop, [&monitorStop]
                                                                    {
                                                                        monitorStop.request_stop();
                                                                    });
                                       try
                                       {
                                           channel.Expect(LanMessage::Established, 0, monitorStop.get_token(), setupDeadline);
                                           {
                                               std::lock_guard lock(control.Gate);
                                               control.Established = true;
                                           }
                                           control.Changed.notify_all();
                                           channel.WaitForClose(monitorStop.get_token());
                                           {
                                               std::lock_guard lock(control.Gate);
                                               control.PeerClosed = true;
                                           }
                                           control.Changed.notify_all();
                                           embedded->RequestStop();
                                       }
                                       catch (...)
                                       {
                                           if (!monitorStop.stop_requested())
                                           {
                                               {
                                                   std::lock_guard lock(control.Gate);
                                                   control.Failure = std::current_exception();
                                               }
                                               control.Changed.notify_all();
                                               session->cancelled.store(true, std::memory_order_release);
                                               session->cancellation.request_stop();
                                           }
                                       }
                                   });

            if (!embedded->WaitForFirstFrame(operation, setupDeadline))
            {
                std::exception_ptr failure;
                {
                    std::lock_guard lock(control.Gate);
                    failure = control.Failure;
                }
                if (failure) std::rethrow_exception(failure);
                if (operation.stop_requested()) throw std::system_error(
                    std::make_error_code(std::errc::operation_canceled), "LAN client session cancelled");
                throw LanRemoteException(L"Lan_ErrorTimeout");
            }

            channel.Send(LanMessage::Ready, operation, setupDeadline);
            {
                std::unique_lock lock(control.Gate);
                const bool completed = control.Changed.wait_until(lock, operation, setupDeadline, [&]
                                                                  {
                                                                      return control.Established || control.Failure || control.PeerClosed;
                                                                  });
                if (control.Failure) std::rethrow_exception(control.Failure);
                if (!completed || !control.Established) throw LanRemoteException(L"Lan_ErrorTimeout");
            }

            SetState(L"LAN remote desktop connected to " + hostName);
            embedded->WaitUntilFinished(operation);
            if (operation.stop_requested()) embedded->RequestStop();
            monitorStop.request_stop();
            monitor.request_stop();
            if (monitor.joinable()) monitor.join();
        }
        catch (...)
        {
            monitorStop.request_stop();
            monitor.request_stop();
            if (monitor.joinable()) monitor.join();
            if (embedded)
            {
                embedded->RequestStop();
                try
                {
                    embedded->WaitUntilFinished();
                }
                catch (...)
                {
                }
                embedded->Unregister();
            }
            FinishLanClientSession(session);
            throw;
        }

        FinishLanClientSession(session);
    }

    void RemoteSessionCoordinator::RunLanHost(LanChannel channel, std::vector<std::byte> request,
                                              LanIdentityStore& identities, std::wstring controllerName, std::stop_token cancellation)
    {
        if (request.size() != 2)
        {
            channel.Reject(LanRejection::Unavailable, cancellation);
            return;
        }
        const auto peerPort = static_cast<std::uint16_t>((std::to_integer<std::uint8_t>(request[0]) << 8) |
                                                         std::to_integer<std::uint8_t>(request[1]));
        const auto fingerprint = channel.PeerFingerprint();
        if (!peerPort)
        {
            channel.Reject(LanRejection::Unavailable, cancellation);
            return;
        }
        const auto trust = identities.Find(fingerprint, true);
        if (!trust)
        {
            channel.Reject(LanRejection::NotPaired, cancellation);
            return;
        }
        if (!EffectiveAllowRemoteControl())
        {
            channel.Reject(LanRejection::Unavailable, cancellation);
            return;
        }

        auto session = std::make_shared<PendingHostSession>();
        const auto token = CreateSessionToken();
        session->id = L"lan:" + ToHex(token);
        session->token.assign(token.begin(), token.end());
        session->clientDeviceId = L"lan:" + fingerprint;
        session->clientName = std::move(controllerName);
        session->isLan = true;
        session->startedAt = std::chrono::steady_clock::now();

        bool reserved{};
        {
            std::lock_guard lock(mutex_);
            const bool duplicateClient = std::ranges::any_of(sessions_, [&](auto const& entry)
                                                             {
                                                                 return entry.second && entry.second->targetDeviceId == session->clientDeviceId;
                                                             });
            const bool remoteHostOccupied = std::ranges::any_of(hostSessions_,
                [](auto const& entry) { return !entry.second->fileTransferOnly; });
            reserved = !stopping_ && !duplicateClient && !remoteHostOccupied && pendingIncomingHosts_.empty();
            if (reserved)
            {
                session->setupInProgress = true;
                reserved = hostSessions_.emplace(session->id, session).second;
            }
        }
        if (!reserved)
        {
            channel.Reject(LanRejection::Busy, cancellation);
            return;
        }

        std::stop_source operationSource;
        auto propagateStop = [&operationSource]
            {
                operationSource.request_stop();
            };
        std::stop_callback callerStop(cancellation, propagateStop);
        std::stop_callback sessionStop(session->cancellation.get_token(), propagateStop);
        const auto operation = operationSource.get_token();
        const auto setupDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(45);
        bool established{};
        try
        {
            const auto localEndpoint = channel.Local();
            const auto remoteEndpoint = channel.Remote();
            std::uint16_t localPort{};
            session->transport = engine_.CreateLanTransport(LanIPv4Number(localEndpoint.Address), localPort);
            if (!session->transport.handle || !localPort) throw LanRemoteException(L"Lan_ErrorMedia");

            OsmiumClientConfig negotiated{};
            {
                auto offer = LanMediaOffer::Create(localPort);
                offer.Send(channel, operation, setupDeadline);
                if (!engine_.ConnectLanTransport(session->transport, LanIPv4Number(remoteEndpoint.Address),
                                                 peerPort, 2, offer.Key()))
                    throw LanRemoteException(L"Lan_ErrorMedia");
                if (engine_.WaitClientAuthHost(session->transport, offer.AuthTag(), offer.AuthTag(), false,
                                                4000, negotiated) != Engine::AuthResult::Accepted)
                    throw LanRemoteException(L"Lan_ErrorMedia");
            }
            if (!identities.Find(fingerprint, true)) throw LanRemoteException(L"Lan_ErrorNotPaired");

            LocalProfile hostProfile;
            OsmiumSettings preferences;
            std::optional<OsmiumVirtualDisplayInfo> displayBehavior;
            {
                std::lock_guard lock(profileMutex_);
                hostProfile = profile_;
                preferences = appSettings_;
            }
            if (!hostProfile.allowRemoteControl) throw LanRemoteException(L"Lan_ErrorUnavailable");
            if (hostProfile.AccessMode() == HostAccessMode::Approval)
            {
                LanAccessApprovalHandler approval;
                {
                    std::lock_guard lock(mutex_);
                    approval = lanAccessApprovalHandler_;
                }
                if (!approval || !approval(session->clientName, FormatLanAddress(remoteEndpoint.Address),
                                           setupDeadline, operation))
                    throw LanRemoteException(L"Lan_ErrorPairDeclined");
            }
            if (operation.stop_requested()) throw std::system_error(
                std::make_error_code(std::errc::operation_canceled), "LAN host session cancelled");
            if (!identities.Find(fingerprint, true)) throw LanRemoteException(L"Lan_ErrorNotPaired");
            if (!EffectiveAllowRemoteControl()) throw LanRemoteException(L"Lan_ErrorUnavailable");
            if (RequiresHostVirtualDisplay(preferences.HostDisplayBehaviorMode))
            {
                if (!SupportsVirtualDisplay() || !engine_.EnsureVirtualDisplayDriverInstalled())
                    throw LanRemoteException(L"Lan_ErrorUnavailable");
                if (operation.stop_requested()) throw std::system_error(
                    std::make_error_code(std::errc::operation_canceled), "LAN host session cancelled");
                displayBehavior = engine_.BeginHostDisplayBehavior(preferences.HostDisplayBehaviorMode, negotiated);
                if (!displayBehavior) throw LanRemoteException(L"Lan_ErrorUnavailable");
                std::lock_guard lock(mutex_);
                session->hostDisplayBehaviorSlot = displayBehavior->slotId;
            }
            if (operation.stop_requested()) throw std::system_error(
                std::make_error_code(std::errc::operation_canceled), "LAN host session cancelled");

            const auto onEnded = [](void* context, std::int32_t, char const*) noexcept
                {
                    auto& host = *static_cast<PendingHostSession*>(context);
                    host.cancelled.store(true, std::memory_order_release);
                    host.cancellation.request_stop();
                };
            void* nativeHost = engine_.StartLanHostSession(session->transport, hostProfile, preferences,
                                                           negotiated, !hostProfile.hostAllowInputControl, onEnded, session.get(),
                                                           displayBehavior ? &*displayBehavior : nullptr);
            if (!nativeHost) throw LanRemoteException(L"Lan_ErrorMedia");
            {
                std::lock_guard lock(mutex_);
                session->nativeHost.store(nativeHost, std::memory_order_release);
                session->setupInProgress = false;
                session->startedAt = std::chrono::steady_clock::now();
            }
            if (preferences.HostFixedFrameRate) engine_.EnableHostFixedFrameRate(nativeHost);
            engine_.SetHostPrivacyScreen(nativeHost, hostProfile, dataDirectory_);
            SetState(L"Hosting an authenticated LAN session with " + session->clientName);

            channel.Expect(LanMessage::Ready, 0, operation, setupDeadline);
            if (!EffectiveAllowRemoteControl() || !identities.Find(fingerprint, true))
                throw LanRemoteException(L"Lan_ErrorNotPaired");
            BeginHostEnergySaver(session);
            // The LAN peer has authenticated, sent Ready, and passed the current access checks.
            // Record the established state before announcing it, matching the cloud mutual-confirmation boundary.
            // 已完成配对会话确认后，正常断开才触发锁屏策略。
            {
                std::lock_guard lock(mutex_);
                if (session->cancelled.load(std::memory_order_acquire) || operation.stop_requested())
                    throw std::system_error(std::make_error_code(std::errc::operation_canceled), "LAN host session cancelled");
                session->established = true;
                session->startedAt = std::chrono::steady_clock::now();
            }
            channel.Send(LanMessage::Established, operation, setupDeadline);
            established = true;
            channel.WaitForClose(operation);
        }
        catch (LanRemoteException const& error)
        {
            if (!operation.stop_requested() && !established)
            {
                logging_.Warn("LAN host session rejected: " + winrt::to_string(error.ResourceKey()));
                try
                {
                    channel.Reject(RejectionForLanError(error), operation,
                                   std::chrono::steady_clock::now() + std::chrono::seconds(2));
                }
                catch (...)
                {
                }
            }
        }
        catch (std::exception const& error)
        {
            if (!operation.stop_requested() && !established)
            {
                logging_.Warn(std::string("LAN host session failed: ") + error.what());
                try
                {
                    channel.Reject(LanRejection::Unavailable, operation,
                                   std::chrono::steady_clock::now() + std::chrono::seconds(2));
                }
                catch (...)
                {
                }
            }
        }
        catch (...)
        {
            if (!operation.stop_requested() && !established)
                try
                {
                    channel.Reject(LanRejection::Unavailable, operation,
                                   std::chrono::steady_clock::now() + std::chrono::seconds(2));
                }
                catch (...)
                {
                }
        }
        FinishHostSession(session);
    }

    bool RemoteSessionCoordinator::HasClientSession(std::wstring_view id) const
    {
        std::lock_guard lock(mutex_);
        return sessions_.contains(id);
    }

    void RemoteSessionCoordinator::SetClientFinishedHandler(std::function<void(std::wstring const&, std::wstring const&)> handler)
    {
        std::lock_guard lock(mutex_);
        clientFinishedHandler_ = std::move(handler);
    }

    void RemoteSessionCoordinator::NotifyClientFinished(std::wstring const& id, std::wstring const& error)
    {
        std::function<void(std::wstring const&, std::wstring const&)> handler;
        {
            std::lock_guard lock(mutex_); handler = clientFinishedHandler_;
        }
        if (handler) handler(id, error);
    }

    void RemoteSessionCoordinator::SetClientWindowHandler(std::function<bool(std::wstring const&)> handler)
    {
        std::lock_guard lock(mutex_);
        clientWindowHandler_ = std::move(handler);
    }

    void RemoteSessionCoordinator::StopClientSessions()
    {
        std::vector<std::wstring> ids;
        {
            std::lock_guard lock(mutex_);
            for (auto const& [id, session] : sessions_) ids.push_back(id);
        }
        for (auto const& id : ids) Cancel(id);
    }

    std::wstring RemoteSessionCoordinator::LastState() const
    {
        std::lock_guard lock(mutex_);
        return lastState_;
    }

    void RemoteSessionCoordinator::SetStateHandler(std::function<void(std::wstring const&)> handler)
    {
        std::lock_guard lock(mutex_);
        stateHandler_ = std::move(handler);
    }

    void RemoteSessionCoordinator::UpdateProfile(LocalProfile profile)
    {
        std::lock_guard lock(profileMutex_);
        profile_ = std::move(profile);
    }

    void RemoteSessionCoordinator::UpdateSessionVirtualDisplayAccount(std::wstring_view userId)
    {
        std::lock_guard lock(mutex_);
        if (m_virtualDisplayAccountId == userId) return;
        m_virtualDisplayAccountId = userId;
        m_extendedDisplayInvites.clear();
        m_startingExtendedDisplayClients.clear();
        for (auto const& [id, display] : m_extendedDisplays)
            if (display->accountId != userId) display->cancel.request_stop();
        for (auto const& [id, session] : hostSessions_)
        {
            if (!session->virtualDisplayGranted || session->controllerUserId == userId) continue;
            if (const auto host = session->nativeHost.load())
                engine_.SetHostSessionVirtualDisplayPermission(host, false);
            session->virtualDisplayGranted = false;
        }
    }

    void RemoteSessionCoordinator::UpdateSettings(OsmiumSettings settings)
    {
        if (!engine_.ApplyAdvancedTuning(settings))
            logging_.Warn("Could not apply native advanced settings");
        CloudRelayTransport::ConfigureAdvancedTuning(settings.EffectiveRelayMaxVideoQueueKb(),
            settings.EffectiveRelaySendWindowMaxKb(), settings.EffectiveRelaySilenceTimeoutMs());
        {
            std::lock_guard lock(profileMutex_);
            appSettings_ = settings;
        }
        // Copy the live session objects while holding the coordinator lock, then call their APIs
        // after releasing it. Relay and Aux methods can block or invoke other components.
        // 锁只保护会话表快照，不跨模块调用持锁，降低重入和锁顺序死锁风险。
        std::vector<std::shared_ptr<DirectRelayRecovery>> relays;
        std::vector<std::pair<std::shared_ptr<AuxTransferChannel>, bool>> channels;
        {
            std::lock_guard lock(mutex_);
            for (auto const& entry : sessions_)
            {
                const auto& session = entry.second;
                session->automaticRelayFallback->store(settings.AutomaticRelayFallback, std::memory_order_release);
                if (session->relay) relays.push_back(session->relay);
                if (session->aux) channels.emplace_back(session->aux, true);
            }
            for (auto const& entry : hostSessions_)
            {
                const auto& session = entry.second;
                if (session->relay) relays.push_back(session->relay);
                if (session->aux) channels.emplace_back(session->aux, false);
            }
        }
        for (auto const& relay : relays)
        {
            relay->UpdateSettings(settings);
            relay->SetAutomaticRelayFallback(settings.AutomaticRelayFallback);
        }
        for (auto const& [channel, isController] : channels)
        {
            if (channel->IsStandaloneWorkspace()) continue;
            auto state = channel->ReadFeatures();
            auto config = state.Local;
            config.Direction = settings.FileTransferDirection;
            config.MaxFileTransferMb = settings.FileTransferMaxSizeMb;
            config.MaxClipboardMb = settings.SharedClipboardMaxSizeMb;
            if (!isController)
            {
                channel->SetHostFileTransferPolicy(settings.HostAllowFileTransfer);
                config.SharedClipboardEnabled = settings.EnableSharedClipboard;
                config.FileTransferEnabled = settings.EnableFileTransfer && settings.HostAllowFileTransfer;
            }
            channel->SendFeatureConfig(config);
        }
        if (!settings.AllowStandaloneFiles(settings.AllowRemoteControl, settings.HostAllowInputControl))
        {
            std::vector<std::wstring> revoked;
            {
                std::lock_guard lock(mutex_);
                for (auto const& [id, session] : hostSessions_)
                    if (session->fileTransferOnly) revoked.push_back(id);
            }
            for (auto const& id : revoked) CloseHostSession(id);
        }
    }

    void RemoteSessionCoordinator::SetApprovalHandler(ApprovalHandler handler)
    {
        std::lock_guard lock(mutex_);
        approvalHandler_ = std::move(handler);
    }

    void RemoteSessionCoordinator::UpdateAdvancedSettings(OsmiumSettings settings)
    {
        if (!engine_.ApplyAdvancedTuning(settings))
            logging_.Warn("Could not apply native advanced settings");
        CloudRelayTransport::ConfigureAdvancedTuning(settings.EffectiveRelayMaxVideoQueueKb(),
            settings.EffectiveRelaySendWindowMaxKb(), settings.EffectiveRelaySilenceTimeoutMs());
        {
            std::lock_guard lock(profileMutex_);
            appSettings_ = settings;
        }

        // Advanced edits can affect a later relay reconnect. They do not change clipboard or transfer policy,
        // so only refresh the relay snapshots instead of sending unrelated feature configuration.
        // 高级项只更新传输快照，不重发剪贴板、文件传输等无关会话配置。
        std::vector<std::shared_ptr<DirectRelayRecovery>> relays;
        {
            std::lock_guard lock(mutex_);
            for (auto const& entry : sessions_)
                if (entry.second && entry.second->relay) relays.push_back(entry.second->relay);
            for (auto const& entry : hostSessions_)
                if (entry.second && entry.second->relay) relays.push_back(entry.second->relay);
        }
        for (auto const& relay : relays) relay->UpdateSettings(settings);
    }

    void RemoteSessionCoordinator::SetPortMappingApprovalHandler(PortMappingApprovalHandler handler)
    {
        std::lock_guard lock(mutex_);
        portMappingApprovalHandler_ = std::move(handler);
    }

    void RemoteSessionCoordinator::SetShellApprovalHandler(ShellApprovalHandler handler)
    {
        std::lock_guard lock(mutex_);
        shellApprovalHandler_ = std::move(handler);
    }

    void RemoteSessionCoordinator::SetDriverApprovalHandler(DriverApprovalHandler handler)
    {
        std::lock_guard lock(mutex_);
        driverApprovalHandler_ = std::move(handler);
    }

    void RemoteSessionCoordinator::SetTemporaryAccessCodeChangedHandler(TemporaryAccessCodeChangedHandler handler)
    {
        std::lock_guard lock(mutex_);
        temporaryAccessCodeChangedHandler_ = std::move(handler);
    }

    void RemoteSessionCoordinator::SetLanAccessApprovalHandler(LanAccessApprovalHandler handler)
    {
        std::lock_guard lock(mutex_);
        lanAccessApprovalHandler_ = std::move(handler);
    }

    bool RemoteSessionCoordinator::EffectiveAllowRemoteControl() const
    {
        std::lock_guard lock(profileMutex_);
        return profile_.allowRemoteControl;
    }

    bool RemoteSessionCoordinator::HasActiveHostPipeline() const
    {
        std::lock_guard lock(mutex_);
        return stopping_ || std::ranges::any_of(hostSessions_,
            [](auto const& entry) { return !entry.second->fileTransferOnly; });
    }

    void RemoteSessionCoordinator::SetState(std::wstring state)
    {
        std::function<void(std::wstring const&)> handler;
        {
            std::lock_guard lock(mutex_);
            lastState_ = std::move(state);
            handler = stateHandler_;
            state = lastState_;
        }
        if (handler) handler(state);
    }

    void RemoteSessionCoordinator::HandleHostSessionConfirmed(std::wstring_view sessionId)
    {
        std::shared_ptr<PendingHostSession> session;
        bool sameAccount{};
        {
            std::lock_guard lock(mutex_);
            const auto found = hostSessions_.find(sessionId);
            if (found == hostSessions_.end() || !found->second->nativeHost.load() ||
                found->second->cancelled || found->second->finished || found->second->established) return;
            session = found->second;
            session->established = true;
            session->startedAt = std::chrono::steady_clock::now();
            sameAccount = session->sameAccount;
        }

        // Rotate only after peer confirmation and only for external sessions configured for
        // AfterEachSession. Failed challenges, declined prompts, and same-account sessions retain the code.
        if (sameAccount) return;
        try
        {
            auto profile = settingsService_.ReadLocalProfile();
            if (profile.refreshPolicy != L"AfterEachSession") return;
            profile.temporaryAccessCode = winrt::hstring(settingsService_.RegenerateTemporaryAccessCode());
            {
                std::lock_guard lock(profileMutex_);
                profile_ = profile;
            }

            TemporaryAccessCodeChangedHandler handler;
            {
                std::lock_guard lock(mutex_);
                handler = temporaryAccessCodeChangedHandler_;
            }
            if (handler)
            {
                try
                {
                    handler(profile);
                }
                catch (std::exception const& error)
                {
                    logging_.Warn(std::string("Could not publish the refreshed temporary access code: ") + error.what());
                }
                catch (...)
                {
                    logging_.Warn("Could not publish the refreshed temporary access code");
                }
            }
            logging_.Info("Temporary access code rotated after an externally verified host session");
        }
        catch (std::exception const& error)
        {
            logging_.Warn(std::string("Could not rotate the temporary access code after host confirmation: ") + error.what());
        }
        catch (...)
        {
            logging_.Warn("Could not rotate the temporary access code after host confirmation");
        }
    }

    void RemoteSessionCoordinator::OnMessage(winrt::Windows::Data::Json::JsonObject const& message)
    {
        {
            std::lock_guard lock(mutex_); if (stopping_) return;
        }
        const auto type = JsonString(message, L"type");
        if (type == L"registered" || type == L"connect_cooldown" || type == L"connect_reject" || type == L"session_end")
        {
            using namespace winrt::Windows::Data::Json;
            const auto readRemaining = [&](wchar_t const* name) -> std::optional<double>
                {
                    if (!message.HasKey(name)) return std::nullopt;
                    const auto value = message.GetNamedValue(name);
                    if (value.ValueType() != JsonValueType::Number) return std::nullopt;
                    const auto number = value.GetNumber();
                    return std::isfinite(number) ? std::optional<double>{number} : std::nullopt;
                };
            const auto remaining = type == L"registered" ? readRemaining(L"cooldownRemainingMs").value_or(0)
                : readRemaining(L"remainingMs").value_or(readRemaining(L"cooldownMs").value_or(0));
            auto reason = type == L"registered" ? std::wstring(L"REGISTERED") : JsonString(message, L"reason");
            for (auto& ch : reason)
                if (ch >= L'a' && ch <= L'z') ch -= L'a' - L'A';
            if (remaining > 0)
                connectCooldownUntil_.store(GetTickCount64() + static_cast<std::uint64_t>(
                    std::min(remaining, static_cast<double>(std::numeric_limits<int>::max()))));
            else if (type == L"registered" || (type == L"connect_cooldown" && (reason == L"REGISTERED" || reason == L"CLEARED")))
                connectCooldownUntil_.store(0);
        }
        if (HandleExtendedDisplayMessage(type, message)) return;
        if (type == L"incoming_connect") HandleIncomingConnect(message);
        else if (type == L"connect_auth") HandleHostAuth(message);
        else if (type == L"session_confirm")
        {
            HandleHostSessionConfirmed(JsonString(message, L"sessionId"));
        }
        else if (type == L"session_end")
        {
            const auto id = JsonString(message, L"sessionId");
            CloseHostSession(id);
            Cancel(id);
        }
        else if (type == L"connect_challenge") HandleChallenge(message);
        else if (type == L"bridge_ready") HandleBridgeReady(message);
        else if (type == L"connect_reject")
        {
            const auto id = JsonString(message, L"sessionId");
            const auto code = JsonString(message, L"code");
            bool fileRequest{};
            {
                std::lock_guard lock(mutex_);
                const auto pending = sessions_.find(id);
                if (pending == sessions_.end()) return;
                fileRequest = pending->second->fileTransferOnly;
            }
            if (fileRequest)
                Cancel(id, LocalizationService::GetString(WorkspaceConnectionErrorKey(code)));
            else
            {
                Cancel(id);
                if (code == L"INVALID_ACCESS_CODE") SetState(LocalizationService::GetString(L"Conn_InvalidCode"));
                else if (code == L"AUTH_TIMEOUT") SetState(LocalizationService::GetString(L"Conn_AuthTimeout"));
                else if (code == L"BRIDGE_TIMEOUT") SetState(LocalizationService::GetString(L"Conn_BridgeTimeout"));
            }
        }
        else if (type == L"error")
        {
            const auto id = JsonString(message, L"sessionId");
            bool fileRequest{};
            {
                std::lock_guard lock(mutex_);
                const auto pending = sessions_.find(id);
                fileRequest = pending != sessions_.end() && pending->second->fileTransferOnly && !pending->second->bridgeStarted;
            }
            if (fileRequest)
                Cancel(id, LocalizationService::GetString(WorkspaceConnectionErrorKey(JsonString(message, L"code"))));
        }
        else if (type == L"relay_quota")
        {
            // Ignore stale quota pushes after a route replacement or session teardown.
            // 只接受当前会话、当前路线的配额，避免旧中继消息覆盖新状态。
            using namespace winrt::Windows::Data::Json;
            if (!message.HasKey(L"bitrateKbps") ||
                message.GetNamedValue(L"bitrateKbps").ValueType() != JsonValueType::Number) return;
            const double value = message.GetNamedNumber(L"bitrateKbps");
            if (!std::isfinite(value) || value < 1 || value > 100'000 || std::trunc(value) != value) return;
            auto id = JsonString(message, L"sessionId");
            std::ranges::transform(id, id.begin(), [](wchar_t character)
            {
                return static_cast<wchar_t>(std::towupper(character));
            });
            const auto routeId = JsonString(message, L"routeId");
            if (id.empty() || routeId.empty()) return;
            std::shared_ptr<EmbeddedClientSession> embedded;
            const auto bitrateLimit = static_cast<int>(value);
            {
                std::lock_guard lock(mutex_);
                if (const auto found = sessions_.find(id); found != sessions_.end() &&
                    found->second->relayBitrateRouteId == routeId &&
                    found->second->relayBitrateLimitKbps != bitrateLimit)
                {
                    found->second->relayBitrateLimitKbps = bitrateLimit;
                    embedded = found->second->embedded;
                }
            }
            if (embedded) embedded->SetRelayBitrateLimitKbps(bitrateLimit);
        }
    }

    bool RemoteSessionCoordinator::SupportsExtendedDisplayTarget(AccountDevice const& device)
    {
        auto os = device.osVersion;
        std::ranges::transform(os, os.begin(), [](wchar_t ch)
                               {
                                   return static_cast<wchar_t>(std::towlower(ch));
                               });
        return !device.IsComputerDevice() || os.find(L"mac") != std::wstring::npos;
    }

    std::vector<AccountDevice> RemoteSessionCoordinator::ExtendedDisplayTargets() const
    {
        if (!account_.IsLoggedIn() || !signaling_.IsAccountAuthenticated()) return {};
        auto devices = account_.Devices();
        const auto localId = [&]
            {
                std::lock_guard lock(profileMutex_);
                return DeviceIdentity::NormalizeDeviceId(profile_.deviceId);
            }();
        const auto now = std::chrono::steady_clock::now();
        std::lock_guard lock(mutex_);
        if (m_virtualDisplayAccountId.empty() || stopping_) return {};
        std::erase_if(devices, [&](AccountDevice const& device)
                      {
                          const auto id = DeviceIdentity::NormalizeDeviceId(device.deviceId);
                          const auto pendingInvite = m_extendedDisplayInvites.find(id);
                          const bool invitePending = pendingInvite != m_extendedDisplayInvites.end() &&
                              pendingInvite->second.Expires > now;
                          return id == localId || !device.online || !SupportsExtendedDisplayTarget(device) ||
                              invitePending || m_startingExtendedDisplayClients.contains(id) ||
                              std::ranges::any_of(m_extendedDisplays, [&](auto const& entry)
                                                  {
                                                      return !entry.second->finished && entry.second->clientId == id;
                                                  });
                      });
        return devices;
    }

    ExtendedDisplayInviteReply RemoteSessionCoordinator::InviteExtendedDisplay(
        std::wstring_view deviceId, std::stop_token cancellation)
    {
        const auto target = DeviceIdentity::NormalizeDeviceId(deviceId);
        const auto failure = [&](std::wstring_view code)
            {
                ExtendedDisplayInviteReply result;
                result.TargetDeviceId = target;
                result.Code = code;
                return result;
            };
        if (target.empty()) return failure(L"INVALID_DEVICE_ID");
        if (!account_.IsLoggedIn() || !signaling_.IsAccountAuthenticated()) return failure(L"ACCOUNT_AUTH_REQUIRED");
        const auto devices = account_.Devices();
        const auto peer = std::ranges::find_if(devices, [&](AccountDevice const& device)
                                               {
                                                   return DeviceIdentity::NormalizeDeviceId(device.deviceId) == target;
                                               });
        if (peer == devices.end() || !peer->online) return failure(L"DEVICE_OFFLINE");
        if (!SupportsExtendedDisplayTarget(*peer)) return failure(L"UNSUPPORTED_TARGET_PLATFORM");
        if (cancellation.stop_requested()) return failure(L"CANCELLED");

        std::wstring localName;
        std::wstring localId;
        {
            std::lock_guard lock(profileMutex_);
            localName = profile_.deviceName;
            localId = DeviceIdentity::NormalizeDeviceId(profile_.deviceId);
        }
        if (target == localId) return failure(L"INVALID_DEVICE_ID");
        const auto hasName = [](std::wstring_view value)
        {
            return std::ranges::any_of(value, [](wchar_t ch) { return !std::iswspace(ch); });
        };
        const auto localDevice = std::ranges::find_if(devices, [&](AccountDevice const& device)
                                                      {
                                                          return DeviceIdentity::NormalizeDeviceId(device.deviceId) == localId;
                                                      });
        // C# resolves the account-visible custom name first, then the saved local name, then the formatted ID.
        // 邀请中展示的本机名遵循同账户设备的自定义名称优先级。
        if (account_.IsLoggedIn() && localDevice != devices.end() && hasName(localDevice->deviceName))
            localName = localDevice->deviceName;
        if (!hasName(localName)) localName = DeviceIdentity::FormatDeviceId(localId);

        // Match the C# preflight order: report an existing session or a full host before touching the driver.
        // 先完成重复会话/容量检查，避免无意义地安装驱动；安装后仍在锁内复核以防并发超额启动。
        {
            const auto now = std::chrono::steady_clock::now();
            std::lock_guard lock(mutex_);
            if (stopping_) return failure(L"CANCELLED");
            if (m_virtualDisplayAccountId.empty()) return failure(L"ACCOUNT_AUTH_REQUIRED");
            std::erase_if(m_extendedDisplayInvites, [&](auto const& item)
                          {
                              return item.second.Expires <= now;
                          });
            if (m_extendedDisplayInvites.contains(target) || m_startingExtendedDisplayClients.contains(target))
                return failure(L"INVITE_BUSY");
            if (std::ranges::any_of(m_extendedDisplays, [&](auto const& entry)
                                    {
                                        return !entry.second->finished && entry.second->clientId == target;
                                    }))
            {
                auto result = failure(L"ALREADY_CONNECTED");
                result.Accepted = true;
                return result;
            }
            const auto active = static_cast<std::size_t>(std::ranges::count_if(m_extendedDisplays,
                                                                               [](auto const& entry)
                                                                               {
                                                                                   return !entry.second->finished;
                                                                               }));
            if (active + m_extendedDisplayInvites.size() + m_startingExtendedDisplayClients.size() >= MaxExtendedDisplays)
                return failure(L"LIMIT_REACHED");
        }

        if (!engine_.EnsureVirtualDisplayDriverInstalled()) return failure(L"DRIVER_UNAVAILABLE");
        const auto inviteId = ToHex(CreateSessionToken());
        const auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard lock(mutex_);
            if (stopping_) return failure(L"CANCELLED");
            if (m_virtualDisplayAccountId.empty()) return failure(L"ACCOUNT_AUTH_REQUIRED");
            std::erase_if(m_extendedDisplayInvites, [&](auto const& item)
                          {
                              return item.second.Expires <= now;
                          });
            if (m_extendedDisplayInvites.contains(target) || m_startingExtendedDisplayClients.contains(target))
                return failure(L"INVITE_BUSY");
            if (std::ranges::any_of(m_extendedDisplays, [&](auto const& entry)
                                    {
                                        return !entry.second->finished && entry.second->clientId == target;
                                    }))
            {
                auto result = failure(L"ALREADY_CONNECTED");
                result.Accepted = true;
                return result;
            }
            const auto active = static_cast<std::size_t>(std::ranges::count_if(m_extendedDisplays,
                                                                               [](auto const& entry)
                                                                               {
                                                                                   return !entry.second->finished;
                                                                               }));
            if (active + m_extendedDisplayInvites.size() + m_startingExtendedDisplayClients.size() >= MaxExtendedDisplays)
                return failure(L"LIMIT_REACHED");
            m_lastExtendedDisplayError = {};
            m_extendedDisplayInvites.emplace(target, PendingExtendedDisplayInvite{ inviteId, now + std::chrono::seconds(45) });
        }

        ExtendedDisplayInviteReply result;
        try
        {
            result = signaling_.InviteExtendedDisplay(inviteId, target, localName, cancellation);
        }
        catch (...)
        {
            result = failure(L"SIGNALING_OFFLINE");
        }
        {
            std::lock_guard lock(mutex_);
            const auto pending = m_extendedDisplayInvites.find(target);
            if (pending != m_extendedDisplayInvites.end() && pending->second.Id == inviteId)
            {
                if (result.Accepted)
                    pending->second.Expires = std::chrono::steady_clock::now() + std::chrono::seconds(45);
                else
                    m_extendedDisplayInvites.erase(pending);
            }
            if (!result.Accepted)
                for (auto const& [id, session] : m_extendedDisplays)
                    if (session->clientId == target && session->inviteId == inviteId) session->cancel.request_stop();
        }
        return result;
    }

    std::vector<ActiveExtendedDisplay> RemoteSessionCoordinator::ActiveExtendedDisplays() const
    {
        std::vector<ActiveExtendedDisplay> active;
        std::lock_guard lock(mutex_);
        for (auto const& [id, session] : m_extendedDisplays)
            if (session->active && !session->cancel.stop_requested())
            {
                active.push_back(*session->active);
                active.back().TransportRoute = engine_.TransportRoute(session->transport);
            }
        std::ranges::sort(active, {}, &ActiveExtendedDisplay::StartedAt);
        return active;
    }

    std::wstring RemoteSessionCoordinator::LastExtendedDisplayError() const
    {
        std::lock_guard lock(mutex_);
        // Return an owned snapshot: the worker updates this code concurrently with the UI refresh timer.
        // 拷贝短错误码可避免锁释放后读取共享字符串时的数据竞争。
        return m_lastExtendedDisplayError;
    }

    void RemoteSessionCoordinator::DisconnectExtendedDisplay(std::wstring_view sessionId, bool notifyPeer)
    {
        std::lock_guard lock(mutex_);
        const auto session = m_extendedDisplays.find(sessionId);
        if (session != m_extendedDisplays.end())
        {
            if (!notifyPeer) session->second->notifyPeer.store(false, std::memory_order_release);
            session->second->cancel.request_stop();
            session->second->changed.notify_all();
        }
    }

    bool RemoteSessionCoordinator::HandleExtendedDisplayMessage(std::wstring_view type,
                                                                winrt::Windows::Data::Json::JsonObject const& message)
    {
        if (type == L"incoming_connect" && JsonBool(message, L"extendedDisplay", false))
        {
            StartExtendedDisplay(message);
            return true;
        }
        if (type != L"connect_auth" && type != L"bridge_ready" && type != L"session_end" && type != L"connect_reject")
            return false;

        const auto id = JsonString(message, L"sessionId");
        std::lock_guard lock(mutex_);
        const auto found = m_extendedDisplays.find(id);
        if (found == m_extendedDisplays.end()) return false;
        auto& session = *found->second;
        if (session.cancel.stop_requested() || session.finished) return true;
        if (type == L"connect_auth")
        {
            if (!session.auth) session.auth = message;
        }
        else if (type == L"bridge_ready")
        {
            if (!session.bridge) session.bridge = message;
        }
        else
        {
            if (type == L"session_end" && session.active &&
                (JsonBool(message, L"peerOffline", false) || JsonString(message, L"reason") == L"PEER_SIGNALING_OFFLINE") &&
                engine_.TransportRoute(session.transport) != 4)
                return true;
            session.peerEnded = true;
            session.cancel.request_stop();
        }
        session.changed.notify_all();
        return true;
    }

    void RemoteSessionCoordinator::StartExtendedDisplay(winrt::Windows::Data::Json::JsonObject const& message)
    {
        const auto id = JsonString(message, L"sessionId");
        const auto clientId = JsonString(message, L"clientDeviceId");
        if (id.empty() || clientId.empty()) return;
        const auto target = DeviceIdentity::NormalizeDeviceId(clientId);
        const auto accountId = [&]
            {
                std::lock_guard lock(mutex_);
                return m_virtualDisplayAccountId;
            }();
        const auto controllerId = JsonString(message, L"controllerUserId");
        auto secret = JsonString(message, L"sameAccountAuthSecret");
        const auto reject = [&](std::wstring_view code, std::wstring_view reason)
            {
                signaling_.SendConnectRejected(id, clientId, code, reason);
            };
        std::array<std::uint8_t, 16> token{};
        try
        {
            const auto decoded = FromHex(id);
            std::ranges::copy(decoded, token.begin());
        }
        catch (...)
        {
            reject(L"BAD_TOKEN", L"Invalid session token");
            return;
        }
        if (target.empty() || accountId.empty() || !signaling_.IsAccountAuthenticated() ||
            !JsonBool(message, L"sameAccountVerified", false) ||
            secret.empty() || (!controllerId.empty() && accountId != controllerId))
        {
            reject(L"FORBIDDEN", L"Extended display requires the same logged-in account");
            return;
        }
        if (!JsonBool(message, L"enableEncryption", true))
        {
            reject(L"ENCRYPTION_REQUIRED", L"Extended display requires an encrypted transport");
            return;
        }
        if (!SupportsVirtualDisplay())
        {
            reject(L"VIRTUAL_DISPLAY_DRIVER_UNAVAILABLE", L"This version of Windows does not support virtual displays");
            return;
        }

        auto display = std::make_unique<ExtendedDisplaySession>();
        display->id = id;
        display->token = token;
        display->clientId = target;
        display->accountId = accountId;
        display->clientName = JsonString(message, L"controllerDeviceName");
        if (display->clientName.empty()) display->clientName = JsonString(message, L"clientName");
        if (display->clientName.empty()) display->clientName = target;
        display->secret = std::move(secret);
        display->clientKey = JsonString(message, L"clientPublicKey");
        display->relayOnly = JsonBool(message, L"relayOnly", false);
        display->spec = ParseExtendedDisplaySpec(message, L"extendedDisplaySpec");
        if (display->spec) display->inviteId = display->spec->InviteId;
        auto& inviteId = display->inviteId;
        std::ranges::transform(inviteId, inviteId.begin(), [](wchar_t ch)
                               {
                                   return static_cast<wchar_t>(std::towupper(ch));
                               });

        std::wstring_view errorCode, reason;
        std::shared_ptr<ExtendedDisplaySession> replaced;
        {
            std::lock_guard lock(mutex_);
            std::erase_if(m_extendedDisplays, [](auto const& item)
                          {
                              return item.second->finished.load();
                          });
            if (m_extendedDisplays.contains(id)) return;
            const auto pending = m_extendedDisplayInvites.find(target);
            if (accountId != m_virtualDisplayAccountId)
            {
                errorCode = L"FORBIDDEN";
                reason = L"The host account is no longer authenticated";
            }
            else if (stopping_ || sessions_.contains(id) || hostSessions_.contains(id) ||
                     m_startingExtendedDisplayClients.contains(target))
            {
                errorCode = L"HOST_BUSY";
                reason = L"The requested extended display slot is busy";
            }
            else if (!inviteId.empty() && (pending == m_extendedDisplayInvites.end() ||
                                           pending->second.Expires <= std::chrono::steady_clock::now() || inviteId != pending->second.Id))
            {
                errorCode = L"FORBIDDEN";
                reason = L"The extended display invitation is missing or expired";
            }
            else
            {
                m_startingExtendedDisplayClients.emplace(target, id);
                const auto existing = std::ranges::find_if(m_extendedDisplays, [&](auto const& item)
                                                           {
                                                               return item.second->clientId == target;
                                                           });
                if (existing != m_extendedDisplays.end())
                {
                    existing->second->notifyPeer.store(false, std::memory_order_release);
                    existing->second->cancel.request_stop();
                    existing->second->changed.notify_all();
                    replaced = std::shared_ptr<ExtendedDisplaySession>(std::move(existing->second));
                    m_extendedDisplays.erase(existing);
                }
            }
        }
        if (!errorCode.empty())
        {
            reject(errorCode, reason);
            return;
        }

        {
            std::lock_guard lock(mutex_);
            const auto reservation = m_startingExtendedDisplayClients.find(target);
            if (reservation == m_startingExtendedDisplayClients.end() || reservation->second != id)
            {
                errorCode = L"HOST_BUSY";
                reason = L"The requested extended display slot is busy";
            }
            else
            {
                m_startingExtendedDisplayClients.erase(reservation);
                const auto pending = m_extendedDisplayInvites.find(target);
                if (accountId != m_virtualDisplayAccountId)
                {
                    errorCode = L"FORBIDDEN";
                    reason = L"The host account is no longer authenticated";
                }
                else if (stopping_ || m_extendedDisplays.size() >= MaxExtendedDisplays ||
                         sessions_.contains(id) || hostSessions_.contains(id) ||
                         std::ranges::any_of(m_extendedDisplays, [&](auto const& item)
                                             {
                                                 return item.second->clientId == target;
                                             }))
                {
                    errorCode = L"HOST_BUSY";
                    reason = L"The requested extended display slot is busy";
                }
                else if (!inviteId.empty() && (pending == m_extendedDisplayInvites.end() ||
                                               pending->second.Expires <= std::chrono::steady_clock::now() || inviteId != pending->second.Id))
                {
                    errorCode = L"FORBIDDEN";
                    reason = L"The extended display invitation is missing or expired";
                }
                else
                {
                    auto position = m_extendedDisplays.emplace(id, std::move(display)).first;
                    auto* session = position->second.get();
                    try
                    {
                        session->worker = std::jthread([this, session, replacedSession = replaced]
                        (std::stop_token stop) mutable
                                                       {
                                                           if (replacedSession)
                                                           {
                                                               replacedSession->worker.request_stop();
                                                               if (replacedSession->worker.joinable()) replacedSession->worker.join();
                                                               replacedSession.reset();
                                                           }
                                                           RunExtendedDisplay(*session, stop);
                                                       });
                        if (pending != m_extendedDisplayInvites.end()) m_extendedDisplayInvites.erase(pending);
                        m_lastExtendedDisplayError = {};
                    }
                    catch (...)
                    {
                        m_extendedDisplays.erase(position);
                        errorCode = L"HOST_START_FAILED";
                        reason = L"Could not start the extended display worker";
                    }
                }
            }
        }
        if (!errorCode.empty()) reject(errorCode, reason);
    }

    void RemoteSessionCoordinator::RunExtendedDisplay(ExtendedDisplaySession& session, std::stop_token stop)
    {
        auto& transport = session.transport;
        std::unique_ptr<DirectRelayRecovery> relay;
        std::optional<OsmiumVirtualDisplayInfo> display;
        std::vector<std::uint8_t> key;
        void* host{};
        bool apartment{}, confirmed{};
        const auto cancelled = session.cancel.get_token();
        std::stop_callback stopSession(stop, [&session]
                                       {
                                           session.cancel.request_stop();
                                       });
        std::wstring_view code = L"TRANSPORT_ERROR", reason = L"Could not establish the extended display transport";
        try
        {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            apartment = true;
            [&]
                {
                    if (cancelled.stop_requested()) return;
                    const auto preferences = [&]
                        {
                            std::lock_guard lock(profileMutex_);
                            return appSettings_;
                        }();
                    const bool relayOnly = session.relayOnly || preferences.ConnectionMode == RemoteConnectionMode::RelayOnly;
                    if (relayOnly && preferences.ConnectionMode != RemoteConnectionMode::Auto &&
                        preferences.ConnectionMode != RemoteConnectionMode::RelayOnly)
                    {
                        code = L"RELAY_DISABLED";
                        reason = L"Host does not permit relay connections";
                        return;
                    }
                    code = L"VIRTUAL_DISPLAY_DRIVER_UNAVAILABLE";
                    reason = L"Virtual display driver is unavailable on the host";
                    if (!engine_.EnsureVirtualDisplayDriverInstalled() || cancelled.stop_requested()) return;

                    code = L"TRANSPORT_ERROR";
                    reason = L"Could not prepare the extended display transport";
                    const auto& token = session.token;
                    const auto nonce = CreateSessionToken();
                    const auto clientKey = Base64UrlDecode(winrt::to_string(session.clientKey));
                    EcdhKeyPair keyPair;
                    const auto publicKey = keyPair.PublicKeySubjectPublicKeyInfo();
                    const auto tag = ComputeAccessAuthTag(session.secret, token, nonce, clientKey, publicKey);
                    SecureZeroMemory(session.secret.data(), session.secret.size() * sizeof(wchar_t));
                    session.secret.clear();
                    key = keyPair.DeriveSessionKey(clientKey, token);
                    const auto [stunHost, stunPort] = signaling_.StunEndpoint();
                    transport = engine_.CreateTransportWithProbeTimeout(
                        stunHost, stunPort, preferences.EffectiveStunProbeTimeoutMs(),
                        relayOnly || preferences.ConnectionMode == RemoteConnectionMode::DirectOnly);
                    if (!transport.handle || !engine_.SetTransportEncryption(transport, true, key)) return;

                    relay = std::make_unique<DirectRelayRecovery>(engine_, signaling_, logging_, transport, session.id, token, 2, preferences);
                    std::stop_callback stopRelay(cancelled, [&relay]
                                                 {
                                                     relay->Cancel();
                                                 });
                    {
                        std::lock_guard lock(mutex_);
                        session.relay = relay.get();
                    }
                    signaling_.SendConnectChallenge(session.id, session.clientId, winrt::to_hstring(Base64Encode(publicKey)),
                                                    winrt::to_hstring(Base64Encode(nonce)), true, relayOnly);

                    winrt::Windows::Data::Json::JsonObject auth{ nullptr }, bridge{ nullptr };
                    {
                        std::unique_lock lock(mutex_);
                        if (session.changed.wait_for(lock, cancelled, std::chrono::seconds(15), [&]
                                                     {
                                                         return static_cast<bool>(session.auth);
                                                     }))
                            auth = session.auth;
                    }
                    code = L"INVALID_ACCESS_CODE";
                    reason = L"Extended display authentication failed";
                    if (!auth || cancelled.stop_requested()) return;
                    const auto receivedTag = Base64UrlDecode(winrt::to_string(JsonString(auth, L"authTag")));
                    const auto signalingTag = JsonBool(auth, L"boundAuth", false) ? BindSignalingAuthTag(key, tag) : tag;
                    SecureZeroMemory(key.data(), key.size());
                    key.clear();
                    if (!ConstantTimeEquals(receivedTag, signalingTag)) return;
                    using winrt::Windows::Data::Json::JsonArray;
                    signaling_.SendConnectAuthVerified(session.id, session.clientId, AppVersionInfo::Current(),
                                                       relayOnly ? JsonArray{} : JsonArray::Parse(transport.candidatesJson));

                    code = L"TRANSPORT_ERROR";
                    reason = L"Could not establish the extended display transport";
                    {
                        std::unique_lock lock(mutex_);
                        if (session.changed.wait_for(lock, cancelled, std::chrono::seconds(15), [&]
                                                     {
                                                         return static_cast<bool>(session.bridge);
                                                     }))
                            bridge = session.bridge;
                    }
                    if (!bridge || cancelled.stop_requested()) return;
                    const auto bridgeRoute = JsonString(bridge, L"relayToken");
                    if (!bridgeRoute.empty())
                    {
                        RelayFallbackRoute route;
                        route.SessionId = session.id;
                        route.RelayToken = bridgeRoute;
                        route.RelayPath = JsonString(bridge, L"relayPath");
                        relay->Offer(route);
                    }
                    const double delay = bridge.GetNamedNumber(L"punchDelayMs", 0);
                    relay->BridgeHints(std::isfinite(delay) ? static_cast<int>(std::clamp(delay, 0.0, 300.0)) : 0,
                                       JsonBool(bridge, L"samePublicNetwork", false), JsonBool(bridge, L"kcpEnabled", false));
                    const auto candidates = bridge.HasKey(L"candidates")
                        ? std::wstring(bridge.GetNamedValue(L"candidates").Stringify()) : L"[]";
                    if (!relay->Establish(candidates, relayOnly) || cancelled.stop_requested()) return;

                    code = L"INVALID_ACCESS_CODE";
                    reason = L"Extended display tunnel authentication failed";
                    OsmiumClientConfig negotiated{};
                    const std::array<std::uint8_t, 32> noFixedTag{};
                    const auto authResult = engine_.WaitClientAuthHost(transport, tag, noFixedTag, false, 15000, negotiated);
                    if (authResult == Engine::AuthResult::Timeout)
                    {
                        code = L"AUTH_TIMEOUT";
                        reason = L"Extended display tunnel authentication timed out";
                    }
                    if (authResult != Engine::AuthResult::Accepted || cancelled.stop_requested()) return;

                    const auto dimension = [](int negotiatedValue, int fallback, int maximum)
                        {
                            return negotiatedValue > 0 ? std::clamp(negotiatedValue, 320, maximum) & ~1 : fallback;
                        };
                    const auto spec = session.spec.value_or(ExtendedDisplaySpec{
                        dimension(negotiated.targetWidth, 1920, OsmiumSettings::MaxStreamWidth),
                        dimension(negotiated.targetHeight, 1080, OsmiumSettings::MaxStreamHeight),
                        negotiated.fps > 0 ? negotiated.fps : 60 });
                    const int requestedHz = std::clamp(spec.RefreshRate, 30, OsmiumSettings::MaxStreamFps);

                    code = L"VIRTUAL_DISPLAY_PLUG_FAILED";
                    reason = L"Could not create the virtual extended display";
                    display = engine_.PlugVirtualDisplay(spec.Width, spec.Height, requestedHz, spec.PhysicalWidthMm, spec.PhysicalHeightMm);
                    if (!display || !display->deviceName[0] || cancelled.stop_requested()) return;
                    if (const auto placement = settingsService_.GetExtendedDisplayPlacement(session.clientId))
                        engine_.RestoreVirtualDisplayPlacement(display->slotId, *placement);

                    code = L"HOST_START_FAILED";
                    reason = L"Could not start extended display streaming";
                    const auto route = engine_.TransportRoute(transport);
                    const auto preferredGpu = winrt::to_string(preferences.PreferredEncoderGpuId);
                    const int displayHz = display->refreshRate > 0 ? display->refreshRate : requestedHz;
                    OsmiumHostConfig hostConfig{};
                    hostConfig.displayIndex = display->displayIndex;
                    hostConfig.maxWidth = display->width;
                    hostConfig.maxHeight = display->height;
                    hostConfig.maxFps = std::min(requestedHz, displayHz);
                    hostConfig.maxBitrateKbps = preferences.HostLimitVideoRates ? preferences.HostMaxBitrateKbps : 0;
                    hostConfig.relayMaxBitrateKbps = preferences.EffectiveRelayMaxBitrateKbps();
                    hostConfig.codecPreference = static_cast<int>(preferences.HostCodec);
                    hostConfig.encoderPreference = static_cast<int>(preferences.HostEncoderMode);
                    hostConfig.allowInputControl = 1;
                    hostConfig.captureCursor = 1;
                    hostConfig.preferredEncoderGpuId = preferredGpu.empty() ? nullptr : preferredGpu.c_str();
                    hostConfig.targetDisplayDeviceName = display->deviceName;
                    hostConfig.isExtendedDisplay = 1;
                    negotiated.targetWidth = display->width;
                    negotiated.targetHeight = display->height;
                    negotiated.fps = hostConfig.maxFps;
                    if (negotiated.bitrateKbps <= 0) negotiated.bitrateKbps = route == 4 ? 12000 : 25000;
                    host = engine_.StartExtendedDisplayHost(transport, hostConfig, negotiated,
                                                            [](void* context, std::int32_t, char const*) noexcept
                                                            {
                                                                auto& session = *static_cast<ExtendedDisplaySession*>(context);
                                                                session.nativeEnded = true;
                                                                session.cancel.request_stop();
                                                            }, &session);
                    if (!host || cancelled.stop_requested()) return;
                    if (preferences.HostFixedFrameRate) engine_.EnableHostFixedFrameRate(host);
                    relay->Start();
                    signaling_.SendSessionConfirm(session.id);
                    confirmed = true;
                    {
                        std::unique_lock lock(mutex_);
                        session.active = ActiveExtendedDisplay{ session.id, session.clientId, session.clientName,
                            std::wstring(winrt::to_hstring(display->deviceName)), display->displayIndex, display->width,
                            display->height, displayHz, route, std::chrono::steady_clock::now() };
                        session.changed.wait(lock, cancelled, []
                                             {
                                                 return false;
                                             });
                        session.active.reset();
                    }
                }();
        }
        catch (std::exception const& error)
        {
            try
            {
                logging_.Warn(std::string("Extended display worker failed: ") + error.what());
            }
            catch (...)
            {
            }
        }
        catch (...)
        {
        }

        bool peerEnded{};
        {
            std::lock_guard lock(mutex_);
            session.relay = nullptr;
            session.active.reset();
            peerEnded = session.peerEnded;
            if (!peerEnded && (!cancelled.stop_requested() || session.nativeEnded))
                m_lastExtendedDisplayError = confirmed ? L"TRANSPORT_ERROR" : code;
        }
        if (confirmed && display)
        {
            try
            {
                if (const auto placement = engine_.GetVirtualDisplayPlacement(display->slotId))
                    settingsService_.SaveExtendedDisplayPlacement(session.clientId, *placement);
            }
            catch (...)
            {
            }
        }
        if (!key.empty()) SecureZeroMemory(key.data(), key.size());
        if (!session.secret.empty()) SecureZeroMemory(session.secret.data(), session.secret.size() * sizeof(wchar_t));
        engine_.StopHostSession(host);
        if (relay) relay->Stop();
        engine_.DestroyTransport(transport);
        if (display) engine_.UnplugVirtualDisplay(display->slotId);

        if (apartment)
        {
            try
            {
                if (confirmed && !peerEnded && session.notifyPeer.load(std::memory_order_acquire))
                    signaling_.SendSessionEnd(session.id, session.clientId, L"EXTENDED_DISPLAY_CLOSED", L"host", false);
                else if (!confirmed && session.notifyPeer.load(std::memory_order_acquire) &&
                         (!cancelled.stop_requested() || session.nativeEnded))
                    signaling_.SendConnectRejected(session.id, session.clientId, code, reason);
            }
            catch (...)
            {
            }
            winrt::uninit_apartment();
        }
        session.finished = true;
    }

    bool RemoteSessionCoordinator::CanHostStandaloneFiles(std::wstring_view controllerUserId) const
    {
        if (controllerUserId.empty() || !signaling_.IsAccountAuthenticated()) return false;
        if (!settingsService_.IsInteractiveUserSession()) return false;
        std::scoped_lock lock(profileMutex_, mutex_);
        return !stopping_ && m_virtualDisplayAccountId == controllerUserId &&
            appSettings_.AllowStandaloneFiles(profile_.allowRemoteControl && appSettings_.AllowRemoteControl,
                                              profile_.hostAllowInputControl && appSettings_.HostAllowInputControl);
    }

    void RemoteSessionCoordinator::RunStandaloneFileHost(std::shared_ptr<PendingHostSession> const& session)
    {
        const auto allowed = [this, weak = std::weak_ptr{session}]
        {
            const auto attached = weak.lock();
            return attached && !attached->cancelled && CanHostStandaloneFiles(attached->controllerUserId);
        };
        if (!allowed()) return;
        PWSTR raw{};
        const auto result = SHGetKnownFolderPath(FOLDERID_Profile, KF_FLAG_DEFAULT, nullptr, &raw);
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> home(raw, CoTaskMemFree);
        if (FAILED(result) || !home) throw FileWorkspaceException("unavailable");

        const auto aux = std::make_shared<AuxTransferChannel>(false,
            [this, transport = session->transport, allowed](std::span<std::byte const> packet)
            {
                return allowed() && IsFileWorkspaceP2p(engine_, transport) &&
                    engine_.SendTransportPacket(transport, StandaloneFilePacketType, packet);
            }, AuxTransferChannel::Mode::StandaloneWorkspace);
        const std::weak_ptr<AuxTransferChannel> weak = aux;
        const auto workspace = std::make_shared<FileWorkspaceHost>(home.get(),
            [weak](std::span<std::byte const> packet)
            {
                const auto channel = weak.lock();
                return channel && channel->SendWorkspaceControl(packet) != 0;
            },
            [weak](std::filesystem::path const& path, std::int64_t size, std::uint32_t grant, std::wstring_view name)
            {
                const auto channel = weak.lock();
                return channel ? channel->SendStream(AuxTransferType::FileWorkspaceData, path, size, 1, std::wstring(name), grant) : 0u;
            },
            [weak](std::uint32_t transfer)
            {
                if (const auto channel = weak.lock()) channel->Cancel(transfer, AuxTransferRejectReason::Cancelled);
            },
            [weak](std::uint32_t transfer, std::stop_token cancellation)
            {
                const auto channel = weak.lock();
                return channel && channel->WaitForTransfer(transfer, cancellation, std::chrono::minutes(30));
            }, allowed, allowed, true);
        SetStandaloneFileHandlers(*aux, workspace, &FileWorkspaceHost::HandleControl);
        PollStandaloneFilePackets(engine_, session->transport, *aux, allowed, [] {});
        aux->Stop();
        workspace->Close();
    }

    void RemoteSessionCoordinator::RunStandaloneFileClient(std::shared_ptr<PendingSession> const& session)
    {
        const auto allowed = [this, weak = std::weak_ptr{session}]
        {
            const auto attached = weak.lock();
            if (!attached || attached->cancelled || !signaling_.IsAccountAuthenticated()) return false;
            std::lock_guard lock(mutex_);
            return !stopping_ && attached->fileOwnerAccount == m_virtualDisplayAccountId;
        };
        const auto aux = std::make_shared<AuxTransferChannel>(true,
            [this, transport = session->transport, allowed](std::span<std::byte const> packet)
            {
                return allowed() && IsFileWorkspaceP2p(engine_, transport) &&
                    engine_.SendTransportPacket(transport, StandaloneFilePacketType, packet);
            }, AuxTransferChannel::Mode::StandaloneWorkspace);
        const std::weak_ptr<AuxTransferChannel> weak = aux;
        const auto workspace = std::make_shared<FileWorkspaceClient>(
            [weak](std::span<std::byte const> packet)
            {
                const auto channel = weak.lock();
                return channel && channel->SendWorkspaceControl(packet) != 0;
            },
            [weak](std::filesystem::path const& path, std::int64_t size, std::uint32_t grant,
                   std::function<void(std::int64_t)> const& progress, std::stop_token cancellation)
            {
                const auto channel = weak.lock();
                if (!channel) return false;
                const auto transfer = channel->SendStream(AuxTransferType::FileWorkspaceData, path, size, 1,
                    path.filename().native(), grant, progress);
                const bool completed = channel->WaitForTransfer(transfer, cancellation, std::chrono::minutes(30));
                if (!completed) channel->Cancel(transfer, AuxTransferRejectReason::Cancelled);
                return completed;
            }, allowed, allowed, true);
        SetStandaloneFileHandlers(*aux, workspace, &FileWorkspaceClient::HandleControlPacket);
        PollStandaloneFilePackets(engine_, session->transport, *aux, allowed, [this, &session, &aux, &workspace]
        {
            std::lock_guard lock(mutex_);
            if (!session->cancelled)
            {
                session->aux = aux;
                session->fileWorkspace = workspace;
            }
        });
        aux->Stop();
        workspace->Close();
    }

    void RemoteSessionCoordinator::HandleIncomingConnect(winrt::Windows::Data::Json::JsonObject const& message)
    {
        LocalProfile profile;
        OsmiumSettings preferences;
        {
            std::lock_guard lock(profileMutex_); profile = profile_; preferences = appSettings_;
        }
        const auto id = JsonString(message, L"sessionId");
        const auto clientId = JsonString(message, L"clientDeviceId");
        if (id.empty() || clientId.empty()) return;
        const auto requestedProfile = message.GetNamedObject(L"requestedProfile", winrt::Windows::Data::Json::JsonObject{});
        const bool fileOnly = JsonString(requestedProfile, L"purpose") == SignalingClient::FileWorkspacePurpose;
        if (fileOnly && JsonBool(message, L"relayOnly", false))
        {
            signaling_.SendConnectRejected(id, clientId, L"FILE_TRANSFER_P2P_REQUIRED", L"File transfer requires P2P");
            return;
        }
        const auto controllerUserId = JsonString(message, L"controllerUserId");
        if (fileOnly && (!JsonBool(message, L"sameAccountVerified", false) ||
            !JsonBool(message, L"enableEncryption", false) || JsonBool(message, L"viewOnlyRequested", false) ||
            JsonBool(message, L"webrtcRequested", false) || JsonBool(message, L"extendedDisplay", false) ||
            JsonString(message, L"sameAccountAuthSecret").empty() || !CanHostStandaloneFiles(controllerUserId)))
        {
            signaling_.SendConnectRejected(id, clientId, L"FILE_TRANSFER_NOT_ALLOWED", L"File access is unavailable");
            return;
        }
        const auto normalizedClientId = DeviceIdentity::NormalizeDeviceId(clientId);
        bool busy{};
        bool alreadyControlling{};
        bool reserved{};
        {
            std::lock_guard lock(mutex_);
            const auto active = std::ranges::count_if(hostSessions_,
                [fileOnly](auto const& entry) { return entry.second->fileTransferOnly == fileOnly; });
            busy = stopping_ || hostSessions_.contains(id) || (fileOnly
                ? pendingFileHosts_.contains(id) || active + std::ssize(pendingFileHosts_) >= 4
                : active != 0 || !pendingIncomingHosts_.empty());
            alreadyControlling = std::ranges::any_of(sessions_, [&](auto const& entry)
                                                     {
                                                         return entry.second && !entry.second->fileTransferOnly && !entry.second->cancelled.load() &&
                                                             entry.second->targetDeviceId == normalizedClientId;
                                                     });
            alreadyControlling = alreadyControlling || std::ranges::any_of(m_extendedDisplays, [&](auto const& entry)
                                                                           {
                                                                               return entry.second && !entry.second->finished &&
                                                                                   entry.second->clientId == normalizedClientId;
                                                                           });
            if (fileOnly) alreadyControlling = false;
            if (!busy && !alreadyControlling)
                reserved = fileOnly ? pendingFileHosts_.insert(id).second
                    : pendingIncomingHosts_.emplace(id, normalizedClientId).second;
        }
        if (alreadyControlling)
        {
            signaling_.SendConnectRejected(id, clientId, L"REVERSE_SESSION", L"This device is already being controlled");
            return;
        }
        if (busy || !reserved)
        {
            signaling_.SendConnectRejected(id, clientId, L"HOST_BUSY", L"Another remote session is active");
            return;
        }
        // Reserve the single normal-host negotiation slot before approval/authentication begins.
        // Every return path releases it, including user decline and protocol errors.
        // reservation（预留）覆盖整个握手过程，防止并发邀请同时通过“空闲”检查。
        auto releaseIncomingReservation{ wil::scope_exit([this, &id, fileOnly]
                                                          {
                                                              std::lock_guard lock(mutex_);
                                                              if (fileOnly) pendingFileHosts_.erase(id);
                                                              else pendingIncomingHosts_.erase(id);
                                                          }) };
        if (!fileOnly && !profile.allowRemoteControl)
        {
            signaling_.SendConnectRejected(id, clientId, L"REMOTE_DISABLED", L"Host disabled remote control");
            return;
        }
        if (profile.AccessMode() == HostAccessMode::Approval)
        {
            ApprovalHandler approval;
            {
                std::lock_guard lock(mutex_); approval = approvalHandler_;
            }
            const auto clientName = JsonString(message, L"clientName");
            if (!approval || !approval(clientName, clientId))
            {
                signaling_.SendConnectRejected(id, clientId, L"USER_DECLINED", L"The host declined the connection request");
                return;
            }
        }
        try
        {
            auto session = std::make_shared<PendingHostSession>();
            session->id = id;
            session->fileTransferOnly = fileOnly;
            session->clientDeviceId = clientId;
            session->clientName = JsonString(message, L"clientName");
            session->token = FromHex(id);
            session->clientPublicKey = Base64UrlDecode(winrt::to_string(JsonString(message, L"clientPublicKey")));
            session->publicKey = session->keyPair.PublicKeySubjectPublicKeyInfo();
            session->relayOnly = !fileOnly && (JsonBool(message, L"relayOnly", false) || preferences.ConnectionMode == RemoteConnectionMode::RelayOnly);
            if (session->relayOnly && preferences.ConnectionMode != RemoteConnectionMode::Auto &&
                preferences.ConnectionMode != RemoteConnectionMode::RelayOnly)
            {
                signaling_.SendConnectRejected(id, clientId, L"RELAY_DISABLED", L"Host does not permit relay connections");
                return;
            }
            session->encryptionEnabled = JsonBool(message, L"enableEncryption", true);
            if (preferences.EnableEncryption && !session->encryptionEnabled)
            {
                signaling_.SendConnectRejected(id, clientId, L"ENCRYPTION_REQUIRED", L"Host requires encryption");
                return;
            }
            session->viewOnly = !fileOnly && (!profile.hostAllowInputControl || JsonBool(message, L"viewOnlyRequested", false));
            session->webClient = JsonBool(message, L"webrtcRequested", false) || session->clientName == L"Osmium Web";
            const bool sameAccount = JsonBool(message, L"sameAccountVerified", false);
            session->sameAccount = sameAccount;
            session->controllerUserId = controllerUserId;
            auto temporaryCode = sameAccount ? JsonString(message, L"sameAccountAuthSecret") : std::wstring{};
            if (fileOnly) temporaryCode.insert(0, SignalingClient::FileWorkspaceChallengePrefix);
            else if (temporaryCode.empty()) temporaryCode = profile.temporaryAccessCode;
            if (temporaryCode.empty()) throw std::invalid_argument("Host has no temporary access code");
            session->hasFixedCode = profile.AccessMode() == HostAccessMode::Fixed;
            if (BCryptGenRandom(nullptr, session->nonce.data(), static_cast<ULONG>(session->nonce.size()),
                                BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) winrt::throw_last_error();
            session->temporaryTag = ComputeAccessAuthTag(temporaryCode, session->token, session->nonce,
                                                         session->clientPublicKey, session->publicKey);
            if (session->hasFixedCode)
                session->fixedTag = ComputeAccessAuthTag(profile.fixedAccessCode, session->token,
                                                         session->nonce, session->clientPublicKey, session->publicKey);

            auto [stunHost, stunPort] = signaling_.StunEndpoint();
            if (stunHost.empty())
            {
                stunHost = L"stun.l.google.com"; stunPort = 19302;
            }
            session->transport = engine_.CreateTransportWithProbeTimeout(
                stunHost, stunPort, preferences.EffectiveStunProbeTimeoutMs(),
                !fileOnly && (session->relayOnly || preferences.ConnectionMode == RemoteConnectionMode::DirectOnly));
            if (!session->transport.handle) throw std::runtime_error("Host could not create UDP transport");
            if (!fileOnly)
                session->relay = std::make_shared<DirectRelayRecovery>(engine_, signaling_, logging_, session->transport,
                    session->id, session->token, 2, preferences);
            {
                std::lock_guard lock(mutex_);
                const bool normalHostActive = !fileOnly && std::ranges::any_of(hostSessions_,
                    [](auto const& entry) { return !entry.second->fileTransferOnly; });
                if (stopping_ || normalHostActive || hostSessions_.contains(id))
                {
                    engine_.DestroyTransport(session->transport);
                    return;
                }
                hostSessions_[id] = session;
            }
            std::wstring encodedNonce{winrt::to_hstring(Base64Encode(session->nonce))};
            if (fileOnly) encodedNonce.insert(0, SignalingClient::FileWorkspaceChallengePrefix);
            signaling_.SendConnectChallenge(id, clientId, winrt::to_hstring(Base64Encode(session->publicKey)),
                                            encodedNonce, session->encryptionEnabled, session->relayOnly, session->viewOnly);
            if (!fileOnly) SetState(L"Sent access-code challenge to " + clientId);
        }
        catch (std::exception const& error)
        {
            logging_.Warn(std::string("Incoming session setup failed: ") + error.what());
            signaling_.SendConnectRejected(id, clientId, L"TRANSPORT_ERROR", L"Host could not prepare the session");
        }
    }

    void RemoteSessionCoordinator::HandleHostAuth(winrt::Windows::Data::Json::JsonObject const& message)
    {
        const auto id = JsonString(message, L"sessionId");
        std::shared_ptr<PendingHostSession> session;
        {
            std::lock_guard lock(mutex_);
            const auto found = hostSessions_.find(id);
            if (stopping_ || found == hostSessions_.end() || found->second->setupInProgress || found->second->cancelled || found->second->nativeHost.load()) return;
            session = found->second;
            session->setupInProgress = true;
            workers_.emplace_back([this, session, message](std::stop_token stop)
                                  {
                                      std::stop_callback cancel(stop, [session]
                                                                {
                                                                    session->cancellation.request_stop();
                                                                    if (session->relay) session->relay->Cancel();
                                                                });
                                      winrt::init_apartment(winrt::apartment_type::multi_threaded);
                                      CompleteHostSession(session, message);
                                      winrt::uninit_apartment();
                                  });
        }
    }

    void RemoteSessionCoordinator::CompleteHostSession(std::shared_ptr<PendingHostSession> session,
                                                       winrt::Windows::Data::Json::JsonObject const& authMessage)
    {
        LocalProfile profile;
        OsmiumSettings preferences;
        {
            std::lock_guard lock(profileMutex_); profile = profile_; preferences = appSettings_;
        }
        try
        {
            if (session->cancelled) throw std::runtime_error("Host session cancelled");
            const auto receivedTag = Base64UrlDecode(winrt::to_string(JsonString(authMessage, L"authTag")));
            const bool boundAuth = session->fileTransferOnly || JsonBool(authMessage, L"boundAuth", false);
            auto expectedTemporary = session->temporaryTag;
            auto expectedFixed = session->fixedTag;
            if (boundAuth || session->encryptionEnabled)
                session->sessionKey = session->keyPair.DeriveSessionKey(session->clientPublicKey, session->token);
            if (boundAuth)
            {
                expectedTemporary = BindSignalingAuthTag(session->sessionKey, expectedTemporary);
                if (session->hasFixedCode) expectedFixed = BindSignalingAuthTag(session->sessionKey, expectedFixed);
            }
            const bool valid = ConstantTimeEquals(receivedTag, expectedTemporary) ||
                (session->hasFixedCode && ConstantTimeEquals(receivedTag, expectedFixed));
            if (session->fileTransferOnly && !CanHostStandaloneFiles(session->controllerUserId))
            {
                signaling_.SendConnectRejected(session->id, session->clientDeviceId,
                                               L"FILE_TRANSFER_NOT_ALLOWED", L"File access is unavailable");
                FinishHostSession(session);
                return;
            }
            if (!valid)
            {
                logging_.Warn("Host signaling authentication rejected before transport negotiation");
                signaling_.SendConnectRejected(session->id, session->clientDeviceId,
                                               L"INVALID_ACCESS_CODE", L"Invalid remote access code");
                FinishHostSession(session);
                return;
            }
            const auto hostCandidates = winrt::Windows::Data::Json::JsonArray::Parse(session->transport.candidatesJson);
            signaling_.SendConnectAuthVerified(session->id, session->clientDeviceId,
                                               AppVersionInfo::Current(), hostCandidates, session->fileTransferOnly);
            // connect_auth carries the proof. Only bridge_ready supplies the peer's
            // negotiated endpoints and punch timing. The reader must remain free to deliver it.
            std::wstring clientCandidates;
            {
                std::unique_lock lock(mutex_);
                session->bridgeReady.wait_for(lock, session->cancellation.get_token(), std::chrono::seconds(15),
                    [&] { return session->bridgeCandidates.has_value(); });
                if (session->bridgeCandidates) clientCandidates = std::move(*session->bridgeCandidates);
            }
            if (session->fileTransferOnly &&
                (session->cancelled || clientCandidates.empty() || !CanHostStandaloneFiles(session->controllerUserId)))
            {
                if (!session->cancelled && clientCandidates.empty())
                    signaling_.SendConnectRejected(session->id, session->clientDeviceId, L"FILE_TRANSFER_P2P_REQUIRED",
                                                   L"File transfer requires P2P");
                FinishHostSession(session);
                return;
            }
            if (session->cancelled || clientCandidates.empty())
            {
                if (!session->cancelled)
                    signaling_.SendConnectRejected(session->id, session->clientDeviceId, L"BRIDGE_TIMEOUT", L"Bridge negotiation timed out");
                FinishHostSession(session);
                return;
            }
            if (!engine_.SetTransportEncryption(session->transport, session->encryptionEnabled,
                                                session->encryptionEnabled ? std::span<std::uint8_t const>(session->sessionKey) :
                                                std::span<std::uint8_t const>{}))
                throw std::runtime_error("Could not enable host transport encryption");
            const bool connected = session->fileTransferOnly
                ? ConnectFileWorkspace(engine_, session->transport, session->token, 2, clientCandidates, preferences,
                    session->cancellation.get_token())
                : session->relay->Establish(clientCandidates, session->relayOnly);
            if (!connected && session->fileTransferOnly && !session->cancelled)
                signaling_.SendConnectRejected(session->id, session->clientDeviceId, L"FILE_TRANSFER_P2P_REQUIRED",
                                               L"File transfer requires P2P");
            if (!connected || session->cancelled)
                throw std::runtime_error("Could not establish host transport");
            OsmiumClientConfig negotiated{};
            // The V2 binding authenticates signaling only. The peer sends its original
            // access tag inside the tunnel, for both temporary and fixed codes.
            const auto authResult = engine_.WaitClientAuthHost(session->transport, session->temporaryTag, session->fixedTag,
                                                               session->hasFixedCode, 15000, negotiated);
            if (authResult != Engine::AuthResult::Accepted)
            {
                const bool rejected = authResult == Engine::AuthResult::Rejected;
                logging_.Warn(rejected ? "Host tunnel authentication rejected" : "Host tunnel authentication timed out");
                if (!session->cancelled) signaling_.SendConnectRejected(session->id, session->clientDeviceId,
                    rejected ? L"INVALID_ACCESS_CODE" : L"AUTH_TIMEOUT",
                    rejected ? L"Tunnel access code verification failed" : L"Tunnel authentication timed out");
                FinishHostSession(session);
                return;
            }
            if (session->cancelled) throw std::runtime_error("Host session cancelled");
            session->sessionKey.clear();
            if (session->fileTransferOnly)
            {
                RunStandaloneFileHost(session);
                FinishHostSession(session);
                return;
            }
            std::optional<OsmiumVirtualDisplayInfo> displayBehavior;
            if (RequiresHostVirtualDisplay(preferences.HostDisplayBehaviorMode))
            {
                if (!SupportsVirtualDisplay() || !engine_.EnsureVirtualDisplayDriverInstalled())
                {
                    signaling_.SendConnectRejected(session->id, session->clientDeviceId,
                                                   L"VIRTUAL_DISPLAY_DRIVER_UNAVAILABLE",
                                                   L"Virtual display driver is unavailable on host");
                    FinishHostSession(session);
                    return;
                }
                if (session->cancelled) throw std::runtime_error("Host session cancelled");
                displayBehavior = engine_.BeginHostDisplayBehavior(preferences.HostDisplayBehaviorMode, negotiated);
                if (!displayBehavior)
                {
                    signaling_.SendConnectRejected(session->id, session->clientDeviceId,
                                                   L"VIRTUAL_DISPLAY_PLUG_FAILED",
                                                   L"Could not apply the host display behavior");
                    FinishHostSession(session);
                    return;
                }
                {
                    std::lock_guard lock(mutex_);
                    session->hostDisplayBehaviorSlot = displayBehavior->slotId;
                }
                if (session->cancelled) throw std::runtime_error("Host session cancelled");
            }
            {
                std::lock_guard lock(mutex_);
                session->driverApprovalHandler = driverApprovalHandler_;
            }
            const auto nativeHost = engine_.StartHostSession(session->transport, profile, preferences, negotiated,
                                                             session->viewOnly, session->webClient,
                                                             displayBehavior ? &*displayBehavior : nullptr,
                                                             &ConfirmDriverAction, session.get());
            {
                std::lock_guard lock(mutex_);
                session->startedAt = std::chrono::steady_clock::now();
                session->nativeHost = nativeHost;
                if (nativeHost && !session->cancelled && session->sameAccount && session->encryptionEnabled &&
                    profile.hostAllowInputControl && !session->viewOnly && !session->webClient && SupportsVirtualDisplay() &&
                    preferences.HostDisplayBehaviorMode != HostDisplayBehavior::Only &&
                    signaling_.IsAccountAuthenticated() && !m_virtualDisplayAccountId.empty() &&
                    session->controllerUserId == m_virtualDisplayAccountId)
                {
                    // The legacy C# coordinator excludes web clients even when account-authenticated.
                    // Web 客户端没有桌面扩展屏控制通道，不能获得普通远控的虚拟显示权限。
                    session->virtualDisplayGranted = engine_.SetHostSessionVirtualDisplayPermission(nativeHost, true);
                }
            }
            if (!nativeHost) throw std::runtime_error("Could not start native host session");
            if (preferences.HostFixedFrameRate) engine_.EnableHostFixedFrameRate(nativeHost);
            session->aux = std::make_shared<AuxTransferChannel>(false, [this, host = session->nativeHost.load()](std::span<std::byte const> bytes)
                                                                {
                                                                    return engine_.SendHostAuxData(host, std::span<std::uint8_t const>(
                                                                        reinterpret_cast<std::uint8_t const*>(bytes.data()), bytes.size()));
                                                                });
            session->aux->SetHostFileTransferPolicy(preferences.HostAllowFileTransfer);
            session->fileClipboard = std::make_shared<WindowsFileClipboardService>(
                session->aux, false, !session->viewOnly);
            const std::weak_ptr<WindowsFileClipboardService> weakFileClipboard = session->fileClipboard;
            session->aux->SetIncomingClipboardSequenceHandler([weakFileClipboard]
                                                              {
                                                                  if (auto clipboard = weakFileClipboard.lock()) return clipboard->IncomingClipboardSequence();
                                                                  return std::optional<std::uint32_t>{};
                                                              });
            session->aux->SetClipboardRequestValidator([weakFileClipboard](std::uint32_t requestId)
                                                       {
                                                           if (auto clipboard = weakFileClipboard.lock()) return clipboard->IsExpectedRequest(requestId);
                                                           return false;
                                                       });
            PortMappingApprovalHandler approvePort;
            ShellApprovalHandler approveShell;
            LocalProfile portMappingProfile;
            {
                std::lock_guard lock(mutex_);
                approvePort = portMappingApprovalHandler_;
                approveShell = shellApprovalHandler_;
            }
            {
                std::lock_guard lock(profileMutex_); portMappingProfile = profile_;
            }
            if (!portMappingProfile.allowRemoteControl)
                approvePort = [](std::wstring_view, int, std::stop_token)
                {
                    return false;
                };
            std::weak_ptr<AuxTransferChannel> weakAux = session->aux;
            PortMappingBridge::ShellApproval shellApproval;
            if (approveShell)
            {
                const auto clientName = session->clientName;
                shellApproval = [approveShell = std::move(approveShell), clientName]
                (bool direct, std::stop_token cancellation)
                    {
                        return approveShell(clientName, direct, cancellation);
                    };
            }
            session->portMapping = std::make_shared<PortMappingBridge>(true,
                                                                       [weakAux](std::span<std::byte const> packet)
                                                                       {
                                                                           if (auto channel = weakAux.lock())
                                                                           {
                                                                               channel->SendPortPacket(packet); return true;
                                                                           }
                                                                           return false;
                                                                       }, std::move(approvePort), std::move(shellApproval));
            std::weak_ptr<AuxTransferChannel> workspaceAux = session->aux;
            session->fileWorkspace = std::make_shared<FileWorkspaceHost>(DefaultReceivedFilesDirectory(),
                                                                         [workspaceAux](std::span<std::byte const> packet)
                                                                         {
                                                                             if (auto channel = workspaceAux.lock())
                                                                             {
                                                                                 channel->SendWorkspaceControl(packet); return true;
                                                                             }
                                                                             return false;
                                                                         },
                                                                         [workspaceAux](std::filesystem::path const& path, std::int64_t size,
                                                                                        std::uint32_t grant, std::wstring_view name)
                                                                         {
                                                                             if (auto channel = workspaceAux.lock())
                                                                             {
                                                                                 channel->SendStream(AuxTransferType::FileWorkspaceData, path, size, 1, std::wstring(name), grant);
                                                                                 return true;
                                                                             }
                                                                             return false;
                                                                         },
                                                                         [workspaceAux](std::uint32_t transfer)
                                                                         {
                                                                             if (auto channel = workspaceAux.lock()) channel->Cancel(transfer, AuxTransferRejectReason::Cancelled);
                                                                         },
                                                                         [workspaceAux](std::uint32_t transfer, std::stop_token cancellation)
                                                                         {
                                                                             if (auto channel = workspaceAux.lock())
                                                                                 return channel->WaitForTransfer(transfer, cancellation, std::chrono::minutes(30));
                                                                             return false;
                                                                         },
                                                                         [workspaceAux]
                                                                         {
                                                                             if (auto channel = workspaceAux.lock()) return channel->ReadFeatures().CanSendFiles();
                                                                             return false;
                                                                         },
                                                                         [workspaceAux]
                                                                         {
                                                                             if (auto channel = workspaceAux.lock()) return channel->ReadFeatures().CanReceiveFiles();
                                                                             return false;
                                                                         });
            std::weak_ptr<PortMappingBridge> weakPort = session->portMapping;
            std::weak_ptr<FileWorkspaceHost> weakWorkspace = session->fileWorkspace;
            session->aux->SetIncomingFileStartedHandler([weakWorkspace](std::uint32_t grant, std::int64_t size)
                                                        {
                                                            if (auto workspace = weakWorkspace.lock()) return workspace->OpenIncomingFile(grant, size);
                                                            return false;
                                                        });
            session->aux->SetSmallPacketReceivedHandler([weakPort, weakWorkspace, weakFileClipboard]
            (AuxTransferType type, std::vector<std::byte> packet, std::optional<std::uint32_t> expectedSequence) -> bool
                                                        {
                                                            if (type == AuxTransferType::FileClipboard)
                                                            {
                                                                if (auto clipboard = weakFileClipboard.lock())
                                                                {
                                                                    // The callback owns packet for this synchronous parse; the span（视图）borrows its bytes without copying them.
                                                                    return clipboard->HandleMessage(std::span<std::byte const>{ packet.data(), packet.size() }, expectedSequence);
                                                                }
                                                                return false;
                                                            }
                                                            if (type == AuxTransferType::PortMapping)
                                                            {
                                                                if (auto bridge = weakPort.lock())
                                                                {
                                                                    bridge->HandlePacket(packet); return true;
                                                                }
                                                            }
                                                            if (type == AuxTransferType::FileWorkspaceControl)
                                                            {
                                                                if (auto workspace = weakWorkspace.lock())
                                                                {
                                                                    workspace->HandleControl(packet); return true;
                                                                }
                                                            }
                                                            return false;
                                                        });
            const auto clipboardStagingRoot = ClipboardStagingDirectory(L"Host", session->id);
            session->aux->SetReceivedHandler([this, weakWorkspace, weakFileClipboard, clipboardStagingRoot]
                (AuxTransferType type, std::filesystem::path const& payload,
                                                                   std::wstring_view summary, std::int32_t itemCount,
                                                                   std::uint32_t workspaceGrant, std::uint32_t clipboardRequestId,
                                                                   bool directUpload, std::optional<std::uint32_t> expectedSequence) -> bool
                                             {
                                                 if (type == AuxTransferType::FileWorkspaceData)
                                                 {
                                                     try
                                                     {
                                                         if (auto workspace = weakWorkspace.lock())
                                                         {
                                                             const auto size = static_cast<std::int64_t>(std::filesystem::file_size(payload));
                                                             if (!workspace->HandleIncomingFile(workspaceGrant, payload, size))
                                                                 logging_.Warn("File workspace upload could not be committed");
                                                             else return true;
                                                         }
                                                     }
                                                     catch (...)
                                                     {
                                                         logging_.Warn("File workspace upload could not be committed");
                                                     }
                                                     return false;
                                                 }
                                                 std::uint32_t clipboardSequence{};
                                                 // Keep this per-session service alive through synchronous delivery; AuxTransferChannel retains only a weak reference.
                                                 const auto fileClipboard = weakFileClipboard.lock();
                                                 const bool handled = this->HandleReceivedAux(type, payload, summary, itemCount, workspaceGrant,
                                                     clipboardRequestId, directUpload, expectedSequence, clipboardStagingRoot,
                                                     fileClipboard, &clipboardSequence);
                                                 return handled;
                                             });
            {
                std::lock_guard lock(mutex_);
                activeHostAux_ = session->aux;
            }
            session->aux->SendFeatureConfig({ preferences.EnableSharedClipboard,
                preferences.EnableFileTransfer && preferences.HostAllowFileTransfer,
                preferences.FileTransferDirection,
                preferences.FileTransferMaxSizeMb, preferences.SharedClipboardMaxSizeMb });
            engine_.SetHostPrivacyScreen(session->nativeHost, profile, dataDirectory_);
            signaling_.SendSessionConfirm(session->id);
            session->relay->Start();
            BeginHostEnergySaver(session);
            SetState(L"Hosting an authenticated remote session");
            {
                std::lock_guard lock(mutex_);
                if (!session->cancelled)
                {
                    if (preferences.EnableFileTransfer && preferences.HostAllowFileTransfer)
                    {
                        try
                        {
                            session->wallpaperSender = std::jthread(SendSessionWallpaper, std::weak_ptr{ session->aux });
                        }
                        catch (std::system_error const&)
                        {
                        }
                    }
                    session->setupInProgress = false; return;
                }
            }
            FinishHostSession(session);
        }
        catch (std::exception const& error)
        {
            logging_.Warn(std::string("Host session setup failed: ") + error.what());
            try
            {
                signaling_.SendConnectRejected(session->id, session->clientDeviceId,
                                               L"TRANSPORT_ERROR", L"Host could not establish the session");
            }
            catch (...)
            {
            }
            FinishHostSession(session);
        }
        catch (...)
        {
            FinishHostSession(session);
        }
    }

    void RemoteSessionCoordinator::CloseHostSession(std::wstring_view id)
    {
        std::shared_ptr<PendingHostSession> session;
        {
            std::lock_guard lock(mutex_);
            const auto found = hostSessions_.find(id);
            if (found == hostSessions_.end()) return;
            session = found->second;
            if (session->cancelled.exchange(true)) return;
            session->cancellation.request_stop();
            if (session->relay) session->relay->Cancel();
            if (session->setupInProgress) return;
            session->setupInProgress = true;
        }
        FinishHostSession(session);
    }

    void RemoteSessionCoordinator::FinishHostSession(std::shared_ptr<PendingHostSession> const& session)
    {
        if (session->finished.exchange(true)) return;
        session->cancelled = true;
        session->cancellation.request_stop();
        session->wallpaperSender.request_stop();
        bool wasEstablished{};
        {
            std::lock_guard lock(mutex_);
            wasEstablished = session->established;
        }
        bool lockScreen{};
        {
            std::lock_guard lock(profileMutex_);
            lockScreen = wasEstablished && appSettings_.HostLockScreenAfterSession;
        }
        if (!session->isLan)
        {
            try
            {
                signaling_.SendSessionEnd(session->id, session->clientDeviceId, L"HOST_SESSION_CLOSED", L"host", false);
            }
            catch (...)
            {
            }
        }
        if (session->relay) session->relay->Stop();
        if (session->fileWorkspace) session->fileWorkspace->Close();
        if (session->fileClipboard) session->fileClipboard->Stop();
        if (session->aux) session->aux->Stop();
        if (session->portMapping) session->portMapping->Stop();
        {
            std::lock_guard lock(mutex_);
            if (activeHostAux_.lock() == session->aux) activeHostAux_.reset();
        }
        void* nativeHost{};
        std::optional<std::uint32_t> hostDisplayBehaviorSlot;
        std::unique_ptr<WindowsEnergySaverSession> energySaver;
        {
            std::lock_guard lock(mutex_);
            nativeHost = session->nativeHost.exchange(nullptr);
            hostDisplayBehaviorSlot = session->hostDisplayBehaviorSlot;
            session->hostDisplayBehaviorSlot.reset();
            session->virtualDisplayGranted = false;
            energySaver = std::move(session->energySaver);
        }
        engine_.StopHostSession(nativeHost);
        energySaver.reset();
        if (hostDisplayBehaviorSlot && !engine_.EndHostDisplayBehavior(*hostDisplayBehaviorSlot))
            logging_.Warn("Could not restore the host display behavior");
        engine_.DestroyTransport(session->transport);
        if (lockScreen)
        {
            // LockWorkStation must run from the interactive desktop; ServiceHostRuntime is launched in the active user session.
            // If Windows refuses the request, preserve the Win32 error for diagnosis instead of claiming success.
            // 锁屏只在双方已确认的会话结束后执行，连接失败和用户拒绝不会触发。
            const auto error = RequestWorkstationLock();
            if (error != ERROR_SUCCESS)
                logging_.Warn("Windows screen-lock request failed: " + std::to_string(error));
        }
        {
            std::lock_guard lock(mutex_); hostSessions_.erase(session->id);
        }
        if (!session->fileTransferOnly) SetState(L"Remote session ended");
    }

    void RemoteSessionCoordinator::BeginHostEnergySaver(
        std::shared_ptr<PendingHostSession> const& session)
    {
        {
            std::lock_guard lock(profileMutex_);
            if (!appSettings_.HostDisableEnergySaverDuringSession) return;
        }
        auto energySaver = WindowsEnergySaverSession::TryStart(dataDirectory_, logging_);
        if (!energySaver) return;
        {
            std::lock_guard lock(mutex_);
            if (session->cancelled.load(std::memory_order_acquire) || session->finished.load(std::memory_order_acquire)) return;
            session->energySaver = std::move(energySaver);
        }
    }

    void RemoteSessionCoordinator::DisconnectLanController(std::wstring_view fingerprint)
    {
        const auto deviceId = L"lan:" + std::wstring(fingerprint);
        std::vector<std::wstring> sessions;
        {
            std::lock_guard lock(mutex_);
            for (auto const& [id, session] : hostSessions_)
                if (session && session->isLan && session->clientDeviceId == deviceId) sessions.push_back(id);
        }
        for (auto const& id : sessions) CloseHostSession(id);
    }

    void RemoteSessionCoordinator::DisconnectLanTarget(std::wstring_view fingerprint)
    {
        const auto deviceId = L"lan:" + std::wstring(fingerprint);
        std::vector<std::wstring> sessions;
        {
            std::lock_guard lock(mutex_);
            for (auto const& [id, session] : sessions_)
                if (session && session->isLan && session->targetDeviceId == deviceId) sessions.push_back(id);
        }
        for (auto const& id : sessions) Cancel(id);
    }

    bool RemoteSessionCoordinator::HasActiveSessions() const
    {
        std::lock_guard lock(mutex_);
        return !sessions_.empty() || !hostSessions_.empty();
    }

    std::optional<std::wstring> RemoteSessionCoordinator::HostSessionIdForDevice(std::wstring_view deviceId) const
    {
        const auto target = DeviceIdentity::NormalizeDeviceId(deviceId);
        std::lock_guard lock(mutex_);
        for (auto const& [id, session] : hostSessions_)
            if (session->nativeHost.load() && DeviceIdentity::NormalizeDeviceId(session->clientDeviceId) == target) return id;
        return std::nullopt;
    }

    bool RemoteSessionCoordinator::IsControlledByDevice(std::wstring_view deviceId) const
    {
        const auto target = DeviceIdentity::NormalizeDeviceId(deviceId);
        if (target.empty()) return false;
        std::lock_guard lock(mutex_);
        if (std::ranges::any_of(hostSessions_, [&](auto const& entry)
                                {
                                    return entry.second && !entry.second->fileTransferOnly && !entry.second->cancelled.load() &&
                                        DeviceIdentity::NormalizeDeviceId(entry.second->clientDeviceId) == target;
                                }))
            return true;
        if (std::ranges::any_of(pendingIncomingHosts_, [&](auto const& entry)
                                {
                                    return entry.second == target;
                                }))
            return true;
        return std::ranges::any_of(m_extendedDisplays, [&](auto const& entry)
                                   {
                                       return entry.second && !entry.second->finished && entry.second->clientId == target;
                                   });
    }

    bool RemoteSessionCoordinator::IsControllingDevice(std::wstring_view deviceId) const
    {
        const auto target = DeviceIdentity::NormalizeDeviceId(deviceId);
        std::lock_guard lock(mutex_);
        return std::any_of(sessions_.begin(), sessions_.end(), [&](auto const& entry)
                           {
                               return entry.second && !entry.second->fileTransferOnly && !entry.second->cancelled.load() && entry.second->targetDeviceId == target;
                           });
    }

    bool RemoteSessionCoordinator::ForceDisconnectAccountDevice(std::wstring_view deviceId)
    {
        const auto target = DeviceIdentity::NormalizeDeviceId(deviceId);
        if (target.empty() || !account_.IsLoggedIn() || !signaling_.SendAccountForceDisconnect(target)) return false;
        bool localDevice{};
        {
            std::lock_guard lock(profileMutex_); localDevice = DeviceIdentity::NormalizeDeviceId(profile_.deviceId) == target;
        }
        if (localDevice) StopHostSessions();
        return true;
    }

    bool RemoteSessionCoordinator::BlacklistControllerOnDevice(std::wstring_view deviceId)
    {
        const auto target = DeviceIdentity::NormalizeDeviceId(deviceId);
        if (target.empty() || !account_.IsLoggedIn() || !signaling_.SendAccountBlacklistUser(target)) return false;
        bool localDevice{};
        {
            std::lock_guard lock(profileMutex_); localDevice = DeviceIdentity::NormalizeDeviceId(profile_.deviceId) == target;
        }
        if (localDevice) StopHostSessions();
        return true;
    }

    int RemoteSessionCoordinator::RemainingConnectCooldownMs() const noexcept
    {
        const auto now = GetTickCount64();
        const auto until = connectCooldownUntil_.load();
        return until > now ? static_cast<int>(std::min<std::uint64_t>(until - now,
                                                                      static_cast<std::uint64_t>(std::numeric_limits<int>::max()))) : 0;
    }

    void RemoteSessionCoordinator::StopHostSessionById(std::wstring_view sessionId)
    {
        CloseHostSession(sessionId);
    }

    bool RemoteSessionCoordinator::IsHostStreaming() const noexcept
    {
        std::lock_guard lock(mutex_);
        return std::any_of(hostSessions_.begin(), hostSessions_.end(),
                           [](auto const& entry)
                           {
                               return entry.second && entry.second->nativeHost != nullptr;
                           });
    }

    std::optional<ActiveHostSession> RemoteSessionCoordinator::ReadActiveHostSession() const
    {
        std::lock_guard lock(mutex_);
        for (auto const& [id, session] : hostSessions_)
        {
            if (session && session->nativeHost.load() && !session->cancelled.load())
                return ActiveHostSession{ id, session->clientDeviceId, session->clientName, session->startedAt,
                                          session->sameAccount, session->viewOnly };
        }
        return std::nullopt;
    }

    void RemoteSessionCoordinator::StopHostSessions()
    {
        std::vector<std::wstring> ids;
        {
            std::lock_guard lock(mutex_);
            ids.reserve(hostSessions_.size());
            for (auto const& [id, session] : hostSessions_) ids.push_back(id);
            m_extendedDisplayInvites.clear();
            m_startingExtendedDisplayClients.clear();
            for (auto const& [id, display] : m_extendedDisplays) display->cancel.request_stop();
        }
        for (auto const& id : ids) CloseHostSession(id);
    }

    std::shared_ptr<AuxTransferChannel> RemoteSessionCoordinator::ClientAuxForSession(std::wstring_view sessionId) const
    {
        if (sessionId.empty()) return {};
        std::lock_guard lock(mutex_);
        const auto session = sessions_.find(sessionId);
        if (stopping_ || session == sessions_.end() || session->second->cancelled) return {};
        // Return a strong snapshot so the caller can use the channel after releasing mutex_.
        // Never fall back to an arbitrary "active" client channel when this session has ended.
        // 按 session ID 路由，避免多窗口时剪贴板或文件数据串到其他设备。
        return session->second->aux;
    }

    std::optional<AuxFeatureState> RemoteSessionCoordinator::ReadAuxFeatures(std::wstring_view sessionId) const
    {
        const auto channel = ClientAuxForSession(sessionId);
        return channel ? std::optional{ channel->ReadFeatures() } : std::nullopt;
    }

    bool RemoteSessionCoordinator::SendClipboardText(std::wstring_view sessionId, std::wstring_view text)
    {
        const auto channel = ClientAuxForSession(sessionId);
        if (!channel) return false;
        const auto features = channel->ReadFeatures();
        if (!features.CanSendClipboard()) return false;
        const auto maxBytes = static_cast<std::int64_t>(std::clamp(features.Local.MaxClipboardMb, 1, 64)) * 1024 * 1024;
        return channel->SendClipboardText(text, maxBytes);
    }

    bool RemoteSessionCoordinator::SendClipboardImage(std::wstring_view sessionId, std::span<std::uint8_t const> dib)
    {
        const auto channel = ClientAuxForSession(sessionId);
        if (!channel) return false;
        const auto features = channel->ReadFeatures();
        if (!features.CanSendClipboard()) return false;
        const auto maxBytes = static_cast<std::int64_t>(std::clamp(features.Local.MaxClipboardMb, 1, 64)) * 1024 * 1024;
        return channel->SendClipboardImageDib(dib, maxBytes);
    }

    bool RemoteSessionCoordinator::SendFiles(std::wstring_view sessionId, std::span<std::filesystem::path const> files)
    {
        const auto channel = ClientAuxForSession(sessionId);
        if (!channel) return false;
        const auto features = channel->ReadFeatures();
        if (!features.CanSendFiles()) return false;
        const auto maxBytes = static_cast<std::int64_t>(std::clamp(features.Local.MaxFileTransferMb, 1, 4096)) * 1024 * 1024;
        try
        {
            channel->SendFileBatch(files, maxBytes);
            return true;
        }
        catch (std::exception const& error)
        {
            logging_.Warn(std::string("Could not stage shared files: ") + error.what());
            return false;
        }
    }

    void RemoteSessionCoordinator::PublishFileClipboardOffers()
    {
        std::vector<std::shared_ptr<WindowsFileClipboardService>> services;
        {
            std::lock_guard lock(mutex_);
            services.reserve(sessions_.size() + hostSessions_.size());
            for (auto const& [id, session] : sessions_)
            {
                (void)id;
                if (session && !session->cancelled && session->fileClipboard) services.push_back(session->fileClipboard);
            }
            for (auto const& [id, session] : hostSessions_)
            {
                (void)id;
                if (session && !session->cancelled && !session->finished && session->fileClipboard)
                    services.push_back(session->fileClipboard);
            }
        }
        for (auto const& service : services) static_cast<void>(service->PublishSelection());
    }

    void RemoteSessionCoordinator::SetClientSessionWindowHandle(std::wstring_view sessionId, std::uintptr_t handle)
    {
        std::shared_ptr<WindowsFileClipboardService> service;
        {
            std::lock_guard lock(mutex_);
            const auto found = sessions_.find(sessionId);
            if (found != sessions_.end() && found->second && !found->second->cancelled)
                service = found->second->fileClipboard;
        }
        if (service) service->SetSessionWindowHandle(handle);
    }

    void RemoteSessionCoordinator::RememberClientClipboardDeactivation(std::wstring_view sessionId)
    {
        std::shared_ptr<WindowsFileClipboardService> service;
        {
            std::lock_guard lock(mutex_);
            const auto found = sessions_.find(sessionId);
            if (found != sessions_.end() && found->second && !found->second->cancelled)
                service = found->second->fileClipboard;
        }
        if (service) service->RememberClipboardOnDeactivation();
    }

    std::uint32_t RemoteSessionCoordinator::LastRemoteClipboardSequence(std::wstring_view sessionId) const
    {
        std::lock_guard lock(mutex_);
        const auto session = sessions_.find(sessionId);
        return session == sessions_.end() ? 0 : session->second->lastRemoteClipboardSequence;
    }

    std::shared_ptr<PortMappingBridge> RemoteSessionCoordinator::ClientPortMappingBridge(std::wstring_view deviceId) const
    {
        const auto target = DeviceIdentity::NormalizeDeviceId(deviceId);
        if (target.empty()) return {};
        std::lock_guard lock(mutex_);
        if (stopping_) return {};
        const auto session = std::ranges::find_if(sessions_, [&](auto const& entry)
                                                  {
                                                      return entry.second && !entry.second->cancelled &&
                                                          entry.second->embedded && entry.second->targetDeviceId == target &&
                                                          entry.second->portMapping;
                                                  });
        if (session == sessions_.end()) return {};
        return session->second->portMapping;
    }

    std::wstring RemoteSessionCoordinator::PortMappingDeviceId(std::wstring_view deviceId) const
    {
        const auto target = DeviceIdentity::NormalizeDeviceId(deviceId);
        if (target.empty()) return {};
        std::lock_guard lock(mutex_);
        if (stopping_) return {};
        const auto session = std::ranges::find_if(sessions_, [&](auto const& entry)
                                                  {
                                                      return entry.second && !entry.second->cancelled && entry.second->embedded &&
                                                          entry.second->targetDeviceId == target && entry.second->portMapping;
                                                  });
        return session == sessions_.end() ? std::wstring{} : session->second->targetDeviceId;
    }

    int RemoteSessionCoordinator::PortMappingRoute(std::wstring_view deviceId) const
    {
        const auto target = DeviceIdentity::NormalizeDeviceId(deviceId);
        if (target.empty()) return 0;
        std::lock_guard lock(mutex_);
        if (stopping_) return 0;
        const auto session = std::ranges::find_if(sessions_, [&](auto const& entry)
                                                  {
                                                      return entry.second && !entry.second->cancelled && entry.second->embedded &&
                                                          entry.second->portMapping && entry.second->targetDeviceId == target;
                                                  });
        if (session == sessions_.end() || session->second->cancelled || !session->second->embedded || !session->second->portMapping) return 0;
        return session->second->embedded->ReadSnapshot().stats.transportRoute;
    }

    PortMappingError RemoteSessionCoordinator::StartPortMapping(PortMappingRule rule, std::uint16_t* boundPort,
                                                                std::stop_token cancellation)
    {
        if (DeviceIdentity::NormalizeDeviceId(rule.DeviceId).empty()) return PortMappingError::InvalidAddress;
        const auto bridge = ClientPortMappingBridge(rule.DeviceId);
        if (!bridge) return PortMappingError::SessionEnded;
        return bridge->StartMapping(rule, boundPort, cancellation);
    }

    void RemoteSessionCoordinator::StopPortMapping(winrt::guid const& ruleId, std::wstring_view deviceId)
    {
        // Persisted rules may contain a formatted device ID; session keys use digits only.
        // Normalization allocates, so this method does not promise noexcept.
        // 把旧设置中的格式化 ID 归一化后再查找对应会话。
        const auto target = DeviceIdentity::NormalizeDeviceId(deviceId);
        if (target.empty()) return;
        std::shared_ptr<PortMappingBridge> bridge;
        {
            std::lock_guard lock(mutex_);
            if (stopping_) return;
            for (auto const& entry : sessions_)
                if (entry.second && !entry.second->cancelled && entry.second->targetDeviceId == target && entry.second->portMapping)
                {
                    bridge = entry.second->portMapping;
                    break;
                }
        }
        if (bridge) bridge->StopMapping(ruleId);
    }

    bool RemoteSessionCoordinator::IsPortMappingActive(PortMappingRule const& rule) const
    {
        if (rule.DeviceId.empty()) return false;
        const auto bridge = ClientPortMappingBridge(rule.DeviceId);
        return bridge && bridge->IsActive(rule.Id);
    }

    bool RemoteSessionCoordinator::IsPortMappingPending(PortMappingRule const& rule) const
    {
        if (rule.DeviceId.empty()) return false;
        const auto bridge = ClientPortMappingBridge(rule.DeviceId);
        return bridge && bridge->IsPending(rule.Id);
    }

    std::wstring RemoteSessionCoordinator::WorkspaceSessionId(std::wstring_view targetDeviceId) const
    {
        const auto target = DeviceIdentity::NormalizeDeviceId(targetDeviceId);
        if (!targetDeviceId.empty() && target.empty()) return {};
        std::lock_guard lock(mutex_);
        if (stopping_) return {};
        const auto usable = [](auto const& session)
            {
                return session && session->fileTransferOnly && !session->cancelled && session->fileWorkspace;
            };
        if (!target.empty())
        {
            const auto session = std::ranges::find_if(sessions_, [&](auto const& entry)
                                                      {
                                                          return usable(entry.second) && entry.second->targetDeviceId == target;
                                                      });
            return session == sessions_.end() ? std::wstring{} : session->first;
        }
        const auto session = std::ranges::find_if(sessions_, [&](auto const& entry)
                                                  {
                                                      return usable(entry.second);
                                                  });
        return session == sessions_.end() ? std::wstring{} : session->first;
    }

    std::shared_ptr<FileWorkspaceClient> RemoteSessionCoordinator::WorkspaceClientForSession(std::wstring_view sessionId) const
    {
        std::lock_guard lock(mutex_);
        if (sessionId.empty() || stopping_) throw FileWorkspaceException("session");
        const auto session = sessions_.find(sessionId);
        if (session == sessions_.end() || session->second->cancelled || !session->second->fileWorkspace)
            throw FileWorkspaceException("session");
        if (session->second->embedded)
        {
            const auto route = session->second->embedded->ReadSnapshot().stats.transportRoute;
            if (route < 1 || route > 3) throw FileWorkspaceException("direct");
        }
        return session->second->fileWorkspace;
    }

    WorkspaceFolderPage RemoteSessionCoordinator::ListWorkspace(std::wstring_view sessionId, std::wstring_view path,
                                                                int offset, std::stop_token cancellation)
    {
        return WorkspaceClientForSession(sessionId)->ListRemote(path, offset, cancellation);
    }

    void RemoteSessionCoordinator::CreateWorkspaceFolderRemote(std::wstring_view sessionId, std::wstring_view path, std::stop_token cancellation)
    {
        WorkspaceClientForSession(sessionId)->CreateRemoteFolder(path, cancellation);
    }

    std::wstring RemoteSessionCoordinator::UploadWorkspaceFile(std::wstring_view sessionId, std::filesystem::path const& source,
                                                               std::wstring_view target, std::int64_t size, std::function<void(std::int64_t)> progress, std::stop_token cancellation)
    {
        return WorkspaceClientForSession(sessionId)->Upload(source, target, size, std::move(progress), cancellation);
    }

    std::filesystem::path RemoteSessionCoordinator::DownloadWorkspaceFile(std::wstring_view sessionId, std::wstring_view source,
                                                                          std::filesystem::path const& destinationFolder, std::int64_t size,
                                                                          std::function<void(std::int64_t)> progress, std::stop_token cancellation,
                                                                          std::optional<std::wstring_view> destinationName)
    {
        return WorkspaceClientForSession(sessionId)->Download(source, destinationFolder, size, std::move(progress), cancellation, destinationName);
    }

    void RemoteSessionCoordinator::HandleChallenge(winrt::Windows::Data::Json::JsonObject const& message)
    {
        const auto id = JsonString(message, L"sessionId");
        std::shared_ptr<PendingSession> session;
        {
            std::lock_guard lock(mutex_);
            const auto found = sessions_.find(id);
            if (stopping_ || found == sessions_.end()) return;
            session = found->second;
            if (session->fileTransferOnly && (session->fileAuthSent || session->bridgeStarted)) return;
        }
        try
        {
            auto encodedNonce = JsonString(message, L"hostChallengeNonce");
            const bool fileChallenge = encodedNonce.starts_with(SignalingClient::FileWorkspaceChallengePrefix);
            if (session->fileTransferOnly && JsonBool(message, L"relayOnly", false))
            {
                Cancel(session->id, LocalizationService::GetString(L"FileTransfer_P2pRequired"));
                return;
            }
            if (fileChallenge != session->fileTransferOnly)
                throw std::runtime_error("Peer declined the file workspace");
            if (fileChallenge) encodedNonce.erase(0, SignalingClient::FileWorkspaceChallengePrefix.size());
            const auto nonce = Base64UrlDecode(winrt::to_string(encodedNonce));
            const auto hostKey = Base64UrlDecode(winrt::to_string(JsonString(message, L"hostPublicKey")));
            if (nonce.size() != 16 || hostKey.empty()) throw std::invalid_argument("Malformed connect challenge");
            const bool boundAuth = fileChallenge || JsonBool(message, L"boundAuth", false);
            session->viewOnly = session->viewOnly || JsonBool(message, L"viewOnly", false);
            session->relayOnly = session->relayOnly || JsonBool(message, L"relayOnly", false);
            if (session->encryptionEnabled && !JsonBool(message, L"enableEncryption", true))
                throw std::runtime_error("Peer declined required encryption");
            session->encryptionEnabled = JsonBool(message, L"enableEncryption", true);
            const auto sameAccountSecret = JsonString(message, L"sameAccountAuthSecret");
            if (fileChallenge && (!session->encryptionEnabled || sameAccountSecret.empty() ||
                !signaling_.IsAccountAuthenticated()))
                throw std::runtime_error("Invalid file session authentication");
            auto authCode = session->sameAccountConnect && !sameAccountSecret.empty()
                ? sameAccountSecret : session->accessCode;
            if (fileChallenge) authCode.insert(0, SignalingClient::FileWorkspaceChallengePrefix);
            if (std::ranges::none_of(authCode, [](wchar_t character) { return !std::iswspace(character); }))
            {
                if (!session->fileTransferOnly) SetState(LocalizationService::GetString(L"Conn_InvalidCode"));
                Cancel(session->id);
                return;
            }
            session->sessionKey = session->keyPair->DeriveSessionKey(hostKey, session->token);
            session->authTag = ComputeAccessAuthTag(authCode, session->token, nonce, session->publicKey, hostKey);
            // Only connect_auth uses the key-bound proof. The encrypted media tunnel
            // independently checks the original access tag, including on relay retries.
            const auto signalingTag = boundAuth ? BindSignalingAuthTag(session->sessionKey, session->authTag) : session->authTag;
            const auto candidates = winrt::Windows::Data::Json::JsonArray::Parse(session->transport.candidatesJson);
            const winrt::Windows::Data::Json::JsonArray emptyCandidates;
            const bool sent = signaling_.SendConnectAuth(session->id, session->targetDeviceId, winrt::to_hstring(Base64Encode(signalingTag)),
                                                        session->relayOnly ? emptyCandidates : candidates, emptyCandidates, fileChallenge);
            if (!fileChallenge) SetState(LocalizationService::GetString(L"Conn_VerifyingAuth"));
            else if (!sent) Cancel(session->id, LocalizationService::GetString(L"FileTransfer_ChannelUnavailable"));
            else
            {
                std::lock_guard lock(mutex_);
                if (session->cancelled || session->bridgeStarted) return;
                session->fileAuthSent = true;
                session->fileHandshakeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(18);
            }
        }
        catch (std::exception const& error)
        {
            logging_.Warn(std::string("Connect challenge failed: ") + error.what());
            signaling_.SendConnectRejected(session->id, session->targetDeviceId, L"BAD_CHALLENGE", L"Invalid session challenge");
            Cancel(session->id);
            if (!session->fileTransferOnly) SetState(L"Connection challenge failed");
        }
    }

    void RemoteSessionCoordinator::HandleRelayFallback(RelayFallbackRoute const& route)
    {
        auto sessionId = route.SessionId;
        std::ranges::transform(sessionId, sessionId.begin(), [](wchar_t character)
        {
            return static_cast<wchar_t>(std::towupper(character));
        });
        std::shared_ptr<DirectRelayRecovery> relay;
        std::shared_ptr<EmbeddedClientSession> embedded;
        std::optional<int> bitrateLimit;
        {
            std::lock_guard lock(mutex_);
            if (auto it = sessions_.find(sessionId); it != sessions_.end())
            {
                const auto& session = it->second;
                relay = session->relay;
                if (route.Channel == L"video" && !route.Queued)
                {
                    // Initialize the cap from the offered route; later relay_quota messages must name this same route.
                    // 首个视频中继分配建立路线 ID，后续动态额度只接受该路线的更新。
                    if (route.Unavailable && !session->relayBitrateRouteId.empty())
                    {
                        session->relayBitrateRouteId.clear();
                        session->relayBitrateLimitKbps = 16000;
                        bitrateLimit = session->relayBitrateLimitKbps;
                    }
                    else if (!route.Unavailable && !route.Replacement && !route.RouteId.empty() &&
                             route.InitialBitrateKbps >= 1 && route.InitialBitrateKbps <= 100'000 &&
                             (session->relayBitrateRouteId != route.RouteId ||
                              session->relayBitrateLimitKbps != route.InitialBitrateKbps))
                    {
                        session->relayBitrateRouteId = route.RouteId;
                        session->relayBitrateLimitKbps = route.InitialBitrateKbps;
                        bitrateLimit = session->relayBitrateLimitKbps;
                    }
                    embedded = session->embedded;
                }
            }
            else if (auto host = hostSessions_.find(sessionId); host != hostSessions_.end()) relay = host->second->relay;
            else if (auto display = m_extendedDisplays.find(sessionId);
                     display != m_extendedDisplays.end() && display->second->relay)
                display->second->relay->Offer(route);
        }
        if (embedded && bitrateLimit) embedded->SetRelayBitrateLimitKbps(*bitrateLimit);
        if (relay) relay->Offer(route);
    }

    void RemoteSessionCoordinator::HandleBridgeReady(winrt::Windows::Data::Json::JsonObject const& message)
    {
        const auto id = JsonString(message, L"sessionId");
        std::shared_ptr<PendingSession> session;
        const auto candidates = message.HasKey(L"candidates")
            ? std::wstring(message.GetNamedValue(L"candidates").Stringify()) : L"[]";
        RelayFallbackRoute route;
        route.SessionId = id;
        route.RelayToken = JsonString(message, L"relayToken");
        route.RelayPath = JsonString(message, L"relayPath");
        if (!route.RelayToken.empty()) HandleRelayFallback(route);
        {
            std::lock_guard lock(mutex_);
            const auto found = sessions_.find(id);
            const auto delay = static_cast<int>(std::clamp(message.GetNamedNumber(L"punchDelayMs", 0), 0.0, 300.0));
            if (auto host = hostSessions_.find(id); host != hostSessions_.end())
            {
                auto& pending = *host->second;
                if (pending.cancelled || pending.bridgeCandidates) return;
                if (pending.fileTransferOnly)
                {
                    if (stopping_ || !pending.setupInProgress || JsonString(message, L"peerDeviceId") != pending.clientDeviceId) return;
                    engine_.ConfigurePunchHint(pending.transport, delay, JsonBool(message, L"samePublicNetwork", false));
                }
                else
                {
                    if (!pending.relay) return;
                    pending.relay->BridgeHints(delay, JsonBool(message, L"samePublicNetwork", false), JsonBool(message, L"kcpEnabled", false));
                }
                pending.bridgeCandidates = candidates;
                pending.bridgeReady.notify_one();
                return;
            }
            if (stopping_ || found == sessions_.end() || found->second->bridgeStarted || found->second->cancelled) return;
            if (found->second->fileTransferOnly && !found->second->fileAuthSent) return;
            if (found->second->relay)
                found->second->relay->BridgeHints(delay, JsonBool(message, L"samePublicNetwork", false), JsonBool(message, L"kcpEnabled", false));
            else
                engine_.ConfigurePunchHint(found->second->transport, delay, JsonBool(message, L"samePublicNetwork", false));
            session = found->second;
            session->bridgeStarted = true;
            workers_.emplace_back([this, session, candidates](std::stop_token stop)
                                  {
                                      winrt::init_apartment(winrt::apartment_type::multi_threaded);
                                      CompleteBridge(session, candidates, stop);
                                      winrt::uninit_apartment();
                                  });
        }
        if (!session->fileTransferOnly) SetState(L"Connecting to the host transport");
    }

    void RemoteSessionCoordinator::CompleteBridge(std::shared_ptr<PendingSession> session,
                                                  std::wstring candidates, std::stop_token stop)
    {
        std::shared_ptr<EmbeddedClientSession> embedded;
        std::stop_callback cancel(stop, [session]
                                  {
                                      session->cancellation.request_stop();
                                      if (session->relay) session->relay->Cancel();
                                  });
        OsmiumSettings preferences;
        {
            std::lock_guard lock(profileMutex_); preferences = appSettings_;
        }
        std::wstring fileError;
        try
        {
            if (stop.stop_requested() || session->cancelled) throw std::runtime_error("Connection cancelled");
            if (session->fileTransferOnly && (!session->encryptionEnabled || session->sessionKey.empty()))
                throw std::runtime_error("File session challenge is missing");
            if (!engine_.SetTransportEncryption(session->transport, session->encryptionEnabled,
                                                session->encryptionEnabled ? std::span<std::uint8_t const>(session->sessionKey) :
                                                std::span<std::uint8_t const>{}))
            {
                if (!session->fileTransferOnly) SetState(L"Transport encryption setup failed");
            }
            else if (!(session->fileTransferOnly
                ? ConnectFileWorkspace(engine_, session->transport, session->token, 1, candidates,
                    preferences, session->cancellation.get_token())
                : session->relay->Establish(candidates, session->relayOnly)) || session->cancelled)
            {
                if (session->fileTransferOnly) fileError = LocalizationService::GetString(L"FileTransfer_P2pRequired");
                else SetState(L"Peer transport could not be established");
            }
            else
            {
                if (!session->fileTransferOnly)
                    engine_.SetAutomaticRelayFallback(session->transport, preferences.AutomaticRelayFallback);
                auto profile = BuildClientProfile(preferences, session->targetDeviceId);
                const auto transportRoute = engine_.TransportRoute(session->transport);
                if (transportRoute == 4)
                {
                    int relayBitrateLimit{};
                    {
                        std::lock_guard lock(mutex_);
                        relayBitrateLimit = session->relayBitrateLimitKbps;
                    }
                    // Match C#'s pre-auth clamp so a relay handshake never starts above its allocated quota.
                    // 云中继认证配置先应用该会话额度，窗口启动后的配额变更再更新嵌入客户端。
                    profile.bitrateKbps = std::min(profile.bitrateKbps, relayBitrateLimit);
                }
                if (stop.stop_requested() || session->cancelled) throw std::runtime_error("Connection cancelled");
                const auto authResult = engine_.AuthenticateClient(session->transport, session->authTag, profile, 15000);
                if (authResult != Engine::AuthResult::Accepted)
                {
                    if (session->fileTransferOnly)
                        fileError = LocalizationService::GetString(authResult == Engine::AuthResult::Timeout
                            ? L"Conn_AuthTimeout" : L"FileTransfer_TransferDenied");
                    else SetState(LocalizationService::GetString(authResult == Engine::AuthResult::Rejected
                        ? L"Conn_InvalidCode" : L"Conn_AuthTimeout"));
                }
                else if (session->fileTransferOnly)
                {
                    RunStandaloneFileClient(session);
                    if (!session->cancelled && !session->fileWorkspace)
                        fileError = LocalizationService::GetString(L"FileTransfer_RemoteTimeout");
                }
                else
                {
                    if (stop.stop_requested() || session->cancelled) throw std::runtime_error("Connection cancelled");
                    std::function<bool(std::wstring const&)> launchWindow;
                    {
                        std::lock_guard lock(mutex_);
                        launchWindow = clientWindowHandler_;
                    }
                    if (launchWindow)
                    {
                        embedded = std::make_shared<EmbeddedClientSession>(engine_, session->id, session->targetDeviceId,
                                                                           session->transport, profile, preferences, session->viewOnly, session->automaticRelayFallback);
                        embedded->SetInitialTransportRoute(transportRoute);
                        if (!embedded->Register()) throw std::runtime_error("Another embedded session is active");
                        {
                            std::lock_guard lock(mutex_);
                            embedded->SetRelayBitrateLimitKbps(session->relayBitrateLimitKbps);
                            session->embedded = embedded;
                        }
                        if (stop.stop_requested() || session->cancelled) embedded->RequestStop();
                    }
                    std::weak_ptr<EmbeddedClientSession> weakEmbedded = embedded;
                    session->aux = std::make_shared<AuxTransferChannel>(true, [this, weakEmbedded, useEmbedded = static_cast<bool>(embedded)](std::span<std::byte const> bytes)
                                                                        {
                                                                            const auto data = std::span<std::uint8_t const>(reinterpret_cast<std::uint8_t const*>(bytes.data()), bytes.size());
                                                                            if (useEmbedded)
                                                                            {
                                                                                if (auto client = weakEmbedded.lock()) return client->SendAux(data);
                                                                                return false;
                                                                            }
                                                                            return engine_.SendClientSessionAuxData(data);
                                                                        });
                    session->fileClipboard = std::make_shared<WindowsFileClipboardService>(session->aux, true);
                    const std::weak_ptr<WindowsFileClipboardService> weakFileClipboard = session->fileClipboard;
                    session->aux->SetIncomingClipboardSequenceHandler([weakFileClipboard]
                                                                      {
                                                                          if (auto clipboard = weakFileClipboard.lock()) return clipboard->IncomingClipboardSequence();
                                                                          return std::optional<std::uint32_t>{};
                                                                      });
                    session->aux->SetClipboardRequestValidator([weakFileClipboard](std::uint32_t requestId)
                                                               {
                                                                   if (auto clipboard = weakFileClipboard.lock()) return clipboard->IsExpectedRequest(requestId);
                                                                   return false;
                                                               });
                    std::weak_ptr<AuxTransferChannel> weakAux = session->aux;
                    session->portMapping = std::make_shared<PortMappingBridge>(false,
                                                                               [weakAux](std::span<std::byte const> packet)
                                                                               {
                                                                                   if (auto channel = weakAux.lock())
                                                                                   {
                                                                                       channel->SendPortPacket(packet); return true;
                                                                                   }
                                                                                   return false;
                                                                               });
                    std::weak_ptr<PortMappingBridge> weakPort = session->portMapping;
                    std::weak_ptr<AuxTransferChannel> workspaceAux = session->aux;
                    if (embedded) embedded->AttachAux(session->aux);
                    session->fileWorkspace = std::make_shared<FileWorkspaceClient>(
                        [workspaceAux](std::span<std::byte const> packet)
                        {
                            if (auto channel = workspaceAux.lock())
                            {
                                channel->SendWorkspaceControl(packet); return true;
                            }
                            return false;
                        },
                        [workspaceAux](std::filesystem::path const& path, std::int64_t size, std::uint32_t grant,
                                       std::function<void(std::int64_t)> const& progress, std::stop_token cancellation)
                        {
                            if (auto channel = workspaceAux.lock())
                            {
                                const auto transfer = channel->SendStream(AuxTransferType::FileWorkspaceData, path,
                                                                          size, 1, path.filename().native(), grant, progress);
                                const bool completed = channel->WaitForTransfer(transfer, cancellation, std::chrono::minutes(30));
                                if (!completed) channel->Cancel(transfer, AuxTransferRejectReason::Cancelled);
                                return completed;
                            }
                            return false;
                        }, [workspaceAux]
                            {
                                if (auto channel = workspaceAux.lock()) return channel->ReadFeatures().CanSendFiles();
                                return false;
                            }, [workspaceAux]
                                {
                                    if (auto channel = workspaceAux.lock()) return channel->ReadFeatures().CanReceiveFiles();
                                    return false;
                                });
                            std::weak_ptr<FileWorkspaceClient> weakWorkspace = session->fileWorkspace;
                            session->aux->SetIncomingFileStartedHandler([weakWorkspace](std::uint32_t grant, std::int64_t size)
                                                                        {
                                                                            if (auto workspace = weakWorkspace.lock()) return workspace->OpenIncomingFile(grant, size);
                                                                            return false;
                                                                        });
                            const std::weak_ptr<PendingSession> weakSession{ session };
                            const auto clipboardStagingRoot = ClipboardStagingDirectory(L"Client", session->id);
                            session->aux->SetReceivedHandler([this, weakWorkspace, weakSession, weakFileClipboard,
                                                             target = session->targetDeviceId,
                                                             clipboardStagingRoot](AuxTransferType type,
                                                                                               std::filesystem::path const& payload,
                                                                                               std::wstring_view summary, std::int32_t itemCount,
                                                                                               std::uint32_t workspaceGrant,
                                                                                               std::uint32_t clipboardRequestId,
                                                                                               bool directUpload,
                                                                                               std::optional<std::uint32_t> expectedSequence) -> bool
                                                             {
                                                                 if (type == AuxTransferType::DesktopWallpaper)
                                                                 {
                                                                     try
                                                                     {
                                                                         const auto size = std::filesystem::file_size(payload);
                                                                         if (!size || size > MaxDesktopWallpaperBytes) return false;
                                                                         std::ifstream file(payload, std::ios::binary);
                                                                         std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
                                                                         if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) return false;
                                                                         return !wallpapers_.SaveWallpaper(target, bytes).empty();
                                                                     }
                                                                     catch (...)
                                                                     {
                                                                         return false;
                                                                     }
                                                                 }
                                                                 if (type == AuxTransferType::FileWorkspaceData)
                                                                 {
                                                                     try
                                                                     {
                                                                         if (auto workspace = weakWorkspace.lock())
                                                                             return workspace->HandleIncomingFile(workspaceGrant, payload,
                                                                                                                  static_cast<std::int64_t>(std::filesystem::file_size(payload)));
                                                                     }
                                                                     catch (...)
                                                                     {
                                                                     }
                                                                     return false;
                                                                 }
                                                                 std::uint32_t clipboardSequence{};
                                                                 // Hold the session service until delivery finishes; the channel callback itself stores only a weak reference.
                                                                 const auto fileClipboard = weakFileClipboard.lock();
                                                                  const bool handled = this->HandleReceivedAux(type, payload, summary, itemCount,
                                                                     workspaceGrant, clipboardRequestId, directUpload, expectedSequence,
                                                                     clipboardStagingRoot, fileClipboard, &clipboardSequence);
                                                                 if (clipboardSequence)
                                                                 {
                                                                     if (const auto pending = weakSession.lock())
                                                                     {
                                                                         std::lock_guard lock(mutex_);
                                                                         pending->lastRemoteClipboardSequence = clipboardSequence;
                                                                     }
                                                                 }
                                                                 return handled;
                                                             });
                            session->aux->SetSmallPacketReceivedHandler([weakPort, weakWorkspace, weakFileClipboard]
                            (AuxTransferType type, std::vector<std::byte> packet, std::optional<std::uint32_t> expectedSequence) -> bool
                                                                        {
                                                                            if (type == AuxTransferType::FileClipboard)
                                                                            {
                                                                                if (auto clipboard = weakFileClipboard.lock())
                                                                                {
                                                                                    // The callback owns packet for this synchronous parse; the span（视图） borrows its bytes without copying them.
                                                                                    return clipboard->HandleMessage(std::span<std::byte const>{ packet.data(), packet.size() }, expectedSequence);
                                                                                }
                                                                                return false;
                                                                            }
                                                                            if (type == AuxTransferType::PortMapping)
                                                                            {
                                                                                if (auto bridge = weakPort.lock())
                                                                                {
                                                                                    bridge->HandlePacket(packet); return true;
                                                                                }
                                                                            }
                                                                            if (type == AuxTransferType::FileWorkspaceControl)
                                                                            {
                                                                                if (auto workspace = weakWorkspace.lock())
                                                                                {
                                                                                    workspace->HandleControlPacket(packet); return true;
                                                                                }
                                                                            }
                                                                            return false;
                                                                        });
                            AuxFeatureConfig features{ preferences.EnableSharedClipboard, preferences.EnableFileTransfer,
                                preferences.FileTransferDirection, preferences.FileTransferMaxSizeMb, preferences.SharedClipboardMaxSizeMb };
                            if (const auto saved = preferences.RemoteSessionProfiles.find(session->targetDeviceId);
                                saved != preferences.RemoteSessionProfiles.end())
                            {
                                features.SharedClipboardEnabled = saved->second.SharedClipboard;
                                features.FileTransferEnabled = saved->second.FileTransfer;
                            }
                            session->aux->SendFeatureConfig(features);
                            SetState(L"Opening remote desktop");
                            session->relay->Start();
                            if (embedded)
                            {
                                if (embedded->StopRequested() || !launchWindow(session->id)) embedded->RequestStop();
                                if (!embedded->WaitUntilFinished(stop))
                                {
                                    embedded->RequestStop();
                                    embedded->WaitUntilFinished();
                                }
                                embedded->Unregister();
                            }
                            else if (!stop.stop_requested() && !session->cancelled)
                            {
                                engine_.RunClientSession(session->transport, profile);
                            }
                            session->relay->Stop();
                            if (session->fileClipboard) session->fileClipboard->Stop();
                            if (session->aux) session->aux->Stop();
                            if (session->portMapping) session->portMapping->Stop();
                            if (session->fileWorkspace) session->fileWorkspace->Close();
                            SetState(L"Remote desktop session ended");
                }
            }
        }
        catch (std::exception const& error)
        {
            logging_.Warn(std::string("Remote transport failed: ") + error.what());
            if (!session->fileTransferOnly) SetState(L"Remote session failed");
        }
        catch (...)
        {
            if (!session->fileTransferOnly) SetState(L"Remote session failed");
        }
        if (embedded)
        {
            embedded->RequestStop();
            embedded->WaitUntilFinished();
            embedded->Unregister();
        }
        if (session->fileClipboard) session->fileClipboard->Stop();
        if (session->aux) session->aux->Stop();
        if (session->portMapping) session->portMapping->Stop();
        if (session->fileWorkspace) session->fileWorkspace->Close();
        if (session->relay) session->relay->Stop();
        if (!session->cancelled.exchange(true))
        {
            try
            {
                signaling_.SendSessionEnd(session->id, session->targetDeviceId, L"CONNECTION_ENDED", L"client", false);
            }
            catch (...)
            {
            }
        }
        {
            std::lock_guard lock(mutex_);
            engine_.DestroyTransport(session->transport);
            sessions_.erase(session->id);
        }
        // session_end also marks a connected workspace as cancelled. The window clears
        // its connection ID before a local close, so only a still-open workspace sees this.
        if (session->fileTransferOnly && session->fileWorkspace && fileError.empty())
            fileError = LocalizationService::GetString(L"FileTransfer_DirectDisconnected");
        NotifyClientFinished(session->id, fileError);
    }

    void RemoteSessionCoordinator::HandleAuxData(std::span<std::uint8_t const> data) noexcept
    {
        std::shared_ptr<AuxTransferChannel> channel;
        {
            std::lock_guard lock(mutex_);
            channel = activeHostAux_.lock();
        }
        if (!channel || data.empty()) return;
        try
        {
            channel->HandleIncomingPacket(std::span<std::byte const>(
                reinterpret_cast<std::byte const*>(data.data()), data.size()));
        }
        catch (...)
        {
            logging_.Warn("Auxiliary packet handling failed");
        }
    }

    bool RemoteSessionCoordinator::HandleReceivedAux(AuxTransferType type, std::filesystem::path const& payload,
                                                     std::wstring_view summary, std::int32_t itemCount, std::uint32_t workspaceGrant,
                                                     std::uint32_t clipboardRequestId, bool directUpload,
                                                     std::optional<std::uint32_t> expectedClipboardSequence,
                                                     std::filesystem::path const& receivedRoot,
                                                     std::shared_ptr<WindowsFileClipboardService> const& fileClipboard,
                                                     std::uint32_t* clipboardSequence)
    {
        try
        {
            OsmiumSettings settings;
            {
                std::lock_guard lock(profileMutex_); settings = appSettings_;
            }
            const auto fileRoot = directUpload ? DefaultReceivedFilesDirectory() : receivedRoot;
            auto delivered = DeliverAuxTransfer(type, payload, fileRoot,
                                                static_cast<std::int64_t>(settings.SharedClipboardMaxSizeMb) * 1024 * 1024, expectedClipboardSequence);
            if (delivered.ClipboardText)
            {
                std::uint32_t sequence{};
                if (expectedClipboardSequence && ClipboardService::WriteText(*delivered.ClipboardText,
                                                                             expectedClipboardSequence, &sequence))
                {
                    if (clipboardSequence) *clipboardSequence = sequence;
                    if (fileClipboard) fileClipboard->RememberClipboardWrite(sequence);
                }
                return delivered.ClipboardText.has_value();
            }
            if (delivered.ClipboardImageWritten)
            {
                if (clipboardSequence && delivered.ClipboardSequence) *clipboardSequence = *delivered.ClipboardSequence;
                if (fileClipboard && delivered.ClipboardSequence)
                    fileClipboard->RememberClipboardWrite(*delivered.ClipboardSequence);
                return true;
            }
            (void)workspaceGrant;
            if (!delivered.ReceivedFiles.empty())
            {
                if (fileClipboard)
                    static_cast<void>(fileClipboard->ReceiveFiles(delivered.ReceivedFiles, clipboardRequestId,
                                                                  expectedClipboardSequence, clipboardSequence));
                else if (!clipboardRequestId && expectedClipboardSequence &&
                         ClipboardService::WriteDropFiles(delivered.ReceivedFiles, expectedClipboardSequence, clipboardSequence))
                {
                    if (clipboardSequence) logging_.Info("Received files were placed on the clipboard");
                }
                logging_.Info("Received " + std::to_string(delivered.ReceivedFiles.size()) + " files in a file batch");
            }
            else if (delivered.StoredPayload)
                logging_.Info("Received auxiliary payload: " + winrt::to_string(delivered.StoredPayload->wstring()));
            else
                logging_.Info("Received auxiliary transfer " + winrt::to_string(summary) + " (" + std::to_string(itemCount) + " items)");
            return true;
        }
        catch (std::exception const& error)
        {
            logging_.Warn(std::string("Auxiliary payload delivery failed: ") + error.what());
            return false;
        }
    }
}
