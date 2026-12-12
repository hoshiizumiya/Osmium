module;

#include <windows.h>

export module Osmium.Core.Engine;

import std;
import winrt_base;
import Osmium.Core.NativeEngineApi;
import Osmium.Core.SettingsService;
import Osmium.Core.OsmiumSettings;
import Osmium.Core.WindowsWallpaper;
import Osmium.Core.DisplayService;
import Osmium.Core.WindowsCompatibility;

export namespace Osmium::Core
{
    inline std::filesystem::path ExecutableDirectory()
    {
        std::wstring filename(32768, L'\0');
        const auto length = GetModuleFileNameW(nullptr, filename.data(), static_cast<DWORD>(filename.size()));
        if (!length) winrt::throw_last_error();
        if (length == filename.size()) winrt::throw_hresult(HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER));
        filename.resize(length);
        return std::filesystem::path(filename).parent_path();
    }

    class Engine final
    {
    public:
        using AuxDataHandler = std::function<void(std::span<std::uint8_t const>)>;
        struct Transport
        {
            // This is a value wrapper around a native ABI handle, not an owning RAII type.
            // The component that called CreateTransport must stop every user and call DestroyTransport exactly once;
            // copies passed to relay/recovery objects are borrowed views of that same handle.
            // 借用句柄（borrowed handle）本身不负责释放，避免副本析构时重复销毁原生传输。
            void* handle{};
            std::wstring candidatesJson{ L"[]" };
        };

        struct VirtualDisplayDriverState final
        {
            bool Installed{}, Ready{};
            int ActiveCount{};
        };

        struct ClientProfile
        {
            std::string windowTitle{ "Osmium Remote" };
            int targetWidth{ 1920 };
            int targetHeight{ 1080 };
            int fps{ 60 };
            int bitrateKbps{ 8000 };
            int windowMode{ 2 };
            int codecPreference{};
            int decoderPreference{};
            int captureSysKeysMode{ 1 };
            bool enableVsync{ true };
            bool enableHdr{};
            bool enableYuv444{};
            bool showPerformanceOverlay{ true };
            bool absoluteMouseMode{ true };
            int mouseMode{ 2 };
            bool absoluteTouchMode{ true };
            bool swapMouseButtons{};
            bool reverseScrollDirection{};
            bool multiController{ true };
            bool swapFaceButtons{};
            bool gamepadMouse{ true };
            bool backgroundGamepad{};
            bool keepAwake{ true };
            bool muteOnFocusLoss{ true };
            bool enableVirtualSpeaker{};
            bool enableVirtualMic{};
            std::string localMicDeviceId;
            std::string preferredDecoderGpuId;
        };

        explicit Engine(OsmiumLogCallback logCallback = nullptr)
        {
            const auto root = ExecutableDirectory();
            module_ = LoadLibraryExW((root / L"OsmiumEngine.dll").c_str(), nullptr,
                                     LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (!module_) winrt::throw_last_error();
            try
            {
                const auto initialize = Export<decltype(&Osmium_Init)>("Osmium_Init");
                shutdown_ = Export<decltype(&Osmium_Shutdown)>("Osmium_Shutdown");
                displays_ = Export<decltype(&Osmium_EnumDisplays)>("Osmium_EnumDisplays");
                microphones_ = Export<decltype(&Osmium_EnumMicDevices)>("Osmium_EnumMicDevices");
                gpus_ = Export<decltype(&Osmium_EnumGpus)>("Osmium_EnumGpus");
                gamepads_ = Export<decltype(&Osmium_GetConnectedGamepads)>("Osmium_GetConnectedGamepads");
                pollGamepad_ = Export<decltype(&Osmium_PollGamepadState)>("Osmium_PollGamepadState");
                driverStatus_ = Export<decltype(&Osmium_GetDriverStatus)>("Osmium_GetDriverStatus");
                virtualDisplayStatus_ = Export<decltype(&Osmium_GetVirtualDisplayDriverStatus)>("Osmium_GetVirtualDisplayDriverStatus");
                const auto database = winrt::to_string((root / L"gamecontrollerdb.txt").native());
                if (!initialize(database.c_str(), logCallback)) winrt::throw_hresult(E_FAIL);
                active_.store(this, std::memory_order_release);
            }
            catch (...)
            {
                FreeLibrary(module_);
                throw;
            }
        }

        Engine(Engine const&) = delete;
        Engine& operator=(Engine const&) = delete;

        ~Engine()
        {
            auto* expected = this;
            active_.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
            DrainLateTransportProbes();
            shutdown_();
            FreeLibrary(module_);
        }

        // The application owns the engine on the UI thread; pages borrow it only during UI work.
        static Engine* Current() noexcept
        {
            return active_.load(std::memory_order_acquire);
        }

        std::vector<OsmiumAudioDeviceInfo> EnumerateMicrophones() const
        {
            std::array<OsmiumAudioDeviceInfo, 32> devices{};
            const auto count = std::clamp(microphones_(devices.data(), static_cast<int>(devices.size())), 0, static_cast<int>(devices.size()));
            return { devices.begin(), devices.begin() + count };
        }

        std::vector<OsmiumGamepadInfo> EnumerateGamepads() const
        {
            std::array<OsmiumGamepadInfo, 32> devices{};
            const auto count = std::clamp(gamepads_(devices.data(), static_cast<int>(devices.size())), 0, static_cast<int>(devices.size()));
            return { devices.begin(), devices.begin() + count };
        }

        bool PollGamepadState(int joystickIndex, OsmiumGamepadLiveState& state) const
        {
            return pollGamepad_(joystickIndex, &state) != 0 && state.connected != 0;
        }

        bool AddGamepadMapping(std::wstring_view mapping) const
        {
            const auto utf8 = winrt::to_string(winrt::hstring(mapping));
            return Export<decltype(&Osmium_AddGamepadMapping)>("Osmium_AddGamepadMapping")(utf8.c_str()) != 0;
        }

        void SetAuxDataHandler(AuxDataHandler handler)
        {
            std::scoped_lock lock(auxMutex_); auxDataHandler_ = std::move(handler);
        }

        int TransportRoute(Transport const& transport) const
        {
            return transport.handle ? Export<decltype(&Osmium_GetTransportRoute)>("Osmium_GetTransportRoute")(transport.handle) : 0;
        }

        void ConfigureRelayUpgrade(Transport const& transport, bool enabled, std::wstring_view stunHost,
                                   std::uint16_t stunPort, int initialDelayMs, int intervalMs) const
        {
            if (!transport.handle) return;
            const auto host = winrt::to_string(stunHost);
            Export<decltype(&Osmium_ConfigureTransportP2pUpgrade)>("Osmium_ConfigureTransportP2pUpgrade")(
                transport.handle, enabled ? 1 : 0, host.empty() ? nullptr : host.c_str(), stunPort, initialDelayMs, intervalMs);
        }

        void ConfigurePunchHint(Transport const& transport, int delayMs, bool samePublicNetwork) const
        {
            if (transport.handle)
                Export<decltype(&Osmium_SetTransportPunchHint)>("Osmium_SetTransportPunchHint")(
                    transport.handle, std::clamp(delayMs, 0, 300), samePublicNetwork ? 1 : 0);
        }

        void SetAutomaticRelayFallback(Transport const& transport, bool enabled) const
        {
            if (transport.handle) Export<decltype(&Osmium_SetAutomaticRelayFallback)>("Osmium_SetAutomaticRelayFallback")(transport.handle, enabled ? 1 : 0);
        }

        void SetTransportKcp(Transport const& transport, bool enabled) const
        {
            if (transport.handle)
                Export<decltype(&Osmium_SetTransportKcpEnabled)>("Osmium_SetTransportKcpEnabled")(transport.handle, enabled ? 1 : 0);
        }

        bool ApplyAdvancedTuning(OsmiumSettings const& settings) const noexcept
        {
            const bool enabled = settings.AdvancedSettingsUnlocked;
            const OsmiumAdvancedTuning tuning{
                enabled ? std::clamp(settings.AdvKcpIntervalMs, 5, 40) : 10,
                enabled ? std::clamp(settings.AdvKcpMinRtoMs, 10, 100) : 20,
                enabled ? std::clamp(settings.AdvKcpWndSize, 32, 512) : 128,
                enabled ? std::clamp(settings.AdvSwapChainBufferCount, 2, 3) : 2,
                enabled ? std::clamp(settings.AdvPresentSyncMode, 0, 2) : 0,
                enabled ? std::clamp(settings.AdvSwDecodeThreads, 0, 16) : 4,
                enabled ? static_cast<std::int32_t>(settings.AdvHostGpuZeroCopyEncode) : 1,
                enabled ? std::clamp(settings.AdvHostFecMode, 0, 1) : 0,
                enabled ? std::clamp(settings.AdvHostCaptureMode, 0, 1) : 0 };
            try
            {
                Export<decltype(&Osmium_SetAdvancedTuning)>("Osmium_SetAdvancedTuning")(&tuning);
                return true;
            }
            catch (...)
            {
                return false;
            }
        }

        // The native engine retains this callback and invokes it on transport send threads.
        // `context` is borrowed, so its owner must remain alive until ClearTransportRelaySendContext drains in-flight calls.
        // context（回调上下文）把回调绑定到单个传输实例；它不是由 ABI 持有所有权的对象。
        bool EnableTransportRelay(Transport const& transport, std::span<std::uint8_t const, 16> sessionToken,
                                  std::int32_t localRole, std::wstring_view endpointLabel, OsmiumRelaySendContextCallback send, void* context) const
        {
            const auto label = winrt::to_string(winrt::hstring(endpointLabel));
            return transport.handle && Export<decltype(&Osmium_EnableTransportRelayWithContext)>("Osmium_EnableTransportRelayWithContext")(
                transport.handle, sessionToken.data(), localRole, send, context, label.c_str()) != 0;
        }

        void ClearTransportRelaySendContext(Transport const& transport, void* context) const noexcept
        {
            if (!transport.handle) return;
            const auto address = GetProcAddress(module_, "Osmium_ClearTransportRelaySendContext");
            if (!address) return;
            // The native function waits for callbacks using this exact context to finish before returning.
#pragma warning(suppress : 4191)
            reinterpret_cast<decltype(&Osmium_ClearTransportRelaySendContext)>(address)(transport.handle, context);
        }
        bool SendTransportPacket(Transport const& transport, std::uint8_t type, std::span<std::byte const> packet) const
        {
            return transport.handle && Export<decltype(&Osmium_TransportSendPacket)>("Osmium_TransportSendPacket")(
                transport.handle, type, reinterpret_cast<std::uint8_t const*>(packet.data()),
                static_cast<std::int32_t>(packet.size())) > 0;
        }

        std::int32_t ReceiveTransportPacket(Transport const& transport, std::uint8_t& type, std::span<std::byte> buffer,
                                           std::int32_t timeoutMs, std::int32_t& size) const
        {
            if (!transport.handle) return -1;
            return Export<decltype(&Osmium_TransportReceivePacket)>("Osmium_TransportReceivePacket")(
                transport.handle, &type, reinterpret_cast<std::uint8_t*>(buffer.data()),
                static_cast<std::int32_t>(buffer.size()), timeoutMs, &size);
        }

        bool PushTransportRelayBatch(Transport const& transport, std::span<std::uint8_t const> bytes)
        {
            return transport.handle && !bytes.empty() && Export<decltype(&Osmium_PushTransportRelayBatch)>(
                "Osmium_PushTransportRelayBatch")(transport.handle, bytes.data(), static_cast<std::int32_t>(bytes.size())) != 0;
        }
        std::int32_t DirectRecoveryState(Transport const& transport) const
        {
            return transport.handle ? Export<decltype(&Osmium_GetDirectRecoveryState)>("Osmium_GetDirectRecoveryState")(transport.handle) : 0;
        }
        bool SendClientSessionAuxData(std::span<std::uint8_t const> data) const
        {
            return !data.empty() && Export<decltype(&Osmium_ClientSendSessionAuxData)>("Osmium_ClientSendSessionAuxData")(
                data.data(), static_cast<int>(data.size())) != 0;
        }
        bool SendHostAuxData(void* host, std::span<std::uint8_t const> data) const
        {
            return host && !data.empty() && Export<decltype(&Osmium_HostSendAuxData)>("Osmium_HostSendAuxData")(
                host, data.data(), static_cast<int>(data.size())) != 0;
        }

        winrt::hstring DeviceSummary() const
        {
            const auto friendlyMonitorNames = GetFriendlyMonitorNamesByGdiDevice();
            std::array<OsmiumDisplayInfo, 32> displays{};
            const auto displayLimit = static_cast<int>(displays.size());
            const auto displayCount = std::clamp(displays_(displays.data(), displayLimit), 0, displayLimit);
            std::wstring summary = L"Displays";
            if (!displayCount) summary += L"\nNo displays detected";
            for (int i = 0; i < displayCount; ++i)
            {
                const auto& display = displays[i];
                summary += L"\n" + FormatDisplayOption(display, friendlyMonitorNames);
            }

            std::array<OsmiumGpuInfo, 16> adapters{};
            const auto adapterCount = std::clamp(gpus_(adapters.data(), static_cast<int>(adapters.size())), 0, static_cast<int>(adapters.size()));
            summary += L"\n\nGraphics adapters";
            if (!adapterCount) summary += L"\nNo graphics adapters detected";
            for (int i = 0; i < adapterCount; ++i)
            {
                const auto& gpu = adapters[i];
                summary += L"\n" + Utf8(gpu.name, sizeof(gpu.name));
                if (gpu.isDefault) summary += L" · Default";
                summary += L" · " + std::to_wstring(gpu.dedicatedVideoMemoryMb) + L" MB VRAM";
            }

            const auto microphones = EnumerateMicrophones();
            summary += L"\n\nMicrophones";
            if (microphones.empty()) summary += L"\nNo microphones detected";
            for (auto const& microphone : microphones)
            {
                summary += L"\n" + Utf8(microphone.name, sizeof(microphone.name));
                if (microphone.isDefault) summary += L" · Default";
            }

            std::array<OsmiumGamepadInfo, 32> gamepads{};
            const auto gamepadLimit = static_cast<int>(gamepads.size());
            const auto gamepadCount = std::clamp(gamepads_(gamepads.data(), gamepadLimit), 0, gamepadLimit);
            summary += L"\n\nGame controllers";
            if (!gamepadCount) summary += L"\nNo controllers detected";
            for (int i = 0; i < gamepadCount; ++i)
            {
                const auto& name = gamepads[i].name;
                const auto end = std::find(std::begin(name), std::end(name), '\0');
                summary += L"\n";
                summary += winrt::to_hstring(std::string_view(name, end)).c_str();
                OsmiumGamepadLiveState state{};
                if (pollGamepad_(gamepads[i].joystickIndex, &state) && state.connected)
                {
                    if (state.lastPressedButton >= 0)
                        summary += L" · Button " + std::to_wstring(state.lastPressedButton + 1);
                    if (state.lastMovedAxis >= 0)
                    {
                        summary += L" · Axis " + std::to_wstring(state.lastMovedAxis + 1);
                        summary += state.lastMovedAxisDirection < 0 ? L" −" : L" +";
                    }
                }
            }
            int hasUsbIp = 0, elevated = 0, system = 0;
            driverStatus_(&hasUsbIp, &elevated, &system);
            int installed = 0, ready = 0, activeDisplays = 0;
            virtualDisplayStatus_(&installed, &ready, &activeDisplays);
            summary += L"\n\nDrivers";
            summary += hasUsbIp ? L"\nUSB/IP driver installed" : L"\nUSB/IP driver not installed";
            summary += L"\nVirtual display driver ";
            summary += ready ? L"ready" : installed ? L"installed" : L"not installed";
            summary += L" · " + std::to_wstring(activeDisplays) + L" active virtual displays";
            return winrt::hstring(summary);
        }

        VirtualDisplayDriverState ReadVirtualDisplayDriverState() const
        {
            std::int32_t installed{}, ready{}, active{};
            if (!virtualDisplayStatus_(&installed, &ready, &active)) return {};
            const bool supported = SupportsVirtualDisplay();
            return { installed != 0, supported && ready != 0, supported ? std::max(0, active) : 0 };
        }

        bool EnsureVirtualDisplayDriverInstalled()
        {
            if (!SupportsVirtualDisplay()) return false;
            std::lock_guard lock(m_virtualDisplayInstallMutex);
            if (ReadVirtualDisplayDriverState().Ready) return true;
            return Export<decltype(&Osmium_InstallVirtualDisplayDriver)>("Osmium_InstallVirtualDisplayDriver")() != 0;
        }

        std::optional<OsmiumVirtualDisplayInfo> PlugVirtualDisplay(int width, int height, int refreshRate,
                                                                   int physicalWidthMm, int physicalHeightMm) const
        {
            OsmiumVirtualDisplayInfo info{};
            if (!Export<decltype(&Osmium_PlugVirtualDisplay)>("Osmium_PlugVirtualDisplay")(
                width, height, refreshRate, physicalWidthMm, physicalHeightMm, &info)) return std::nullopt;
            return info;
        }

        bool UnplugVirtualDisplay(std::uint32_t slotId) const noexcept
        {
            try
            {
                return Export<decltype(&Osmium_UnplugVirtualDisplay)>("Osmium_UnplugVirtualDisplay")(slotId) != 0;
            }
            catch (...)
            {
                return false;
            }
        }

        std::optional<OsmiumVirtualDisplayInfo> BeginHostDisplayBehavior(
            HostDisplayBehavior behavior, OsmiumClientConfig const& profile) const
        {
            if (behavior == HostDisplayBehavior::Unchanged) return std::nullopt;
            OsmiumVirtualDisplayInfo display{};
            try
            {
                if (!Export<decltype(&Osmium_BeginHostDisplayBehavior)>("Osmium_BeginHostDisplayBehavior")(
                    static_cast<std::int32_t>(behavior), profile.targetWidth, profile.targetHeight, profile.fps, &display))
                    return std::nullopt;
                return display;
            }
            catch (...) { return std::nullopt; }
        }

        bool EndHostDisplayBehavior(std::uint32_t slotId) const noexcept
        {
            try
            {
                return Export<decltype(&Osmium_EndHostDisplayBehavior)>("Osmium_EndHostDisplayBehavior")(slotId) != 0;
            }
            catch (...) { return false; }
        }

        std::optional<OsmiumVirtualDisplayPlacement> GetVirtualDisplayPlacement(std::uint32_t slotId) const
        {
            OsmiumVirtualDisplayPlacement placement{};
            if (!Export<decltype(&Osmium_GetVirtualDisplayPlacement)>("Osmium_GetVirtualDisplayPlacement")(slotId, &placement)) return std::nullopt;
            return placement;
        }

        bool RestoreVirtualDisplayPlacement(std::uint32_t slotId, OsmiumVirtualDisplayPlacement const& placement) const
        {
            return Export<decltype(&Osmium_RestoreVirtualDisplayPlacement)>("Osmium_RestoreVirtualDisplayPlacement")(slotId, &placement) != 0;
        }

        int RunServiceCommand(std::wstring_view argument) const
        {
            if (argument == L"--service") return Export<decltype(&Osmium_RunSystemService)>("Osmium_RunSystemService")();
            if (argument == L"--sas-once") return Export<decltype(&Osmium_RunOneShotSasService)>("Osmium_RunOneShotSasService")();
            if (argument == L"--input-agent") return Export<decltype(&Osmium_RunInputAgent)>("Osmium_RunInputAgent")();
            if (argument == L"--install-service") return Export<decltype(&Osmium_InstallSystemService)>("Osmium_InstallSystemService")() ? 0 : 1;
            if (argument == L"--uninstall-service") return Export<decltype(&Osmium_UninstallSystemService)>("Osmium_UninstallSystemService")() ? 0 : 1;
            if (argument == L"--install-drivers") return Export<decltype(&Osmium_InstallVirtualDrivers)>("Osmium_InstallVirtualDrivers")() ? 0 : 1;
            if (argument == L"--uninstall-drivers") return Export<decltype(&Osmium_UninstallVirtualDrivers)>("Osmium_UninstallVirtualDrivers")() ? 0 : 1;
            if (argument == L"--install-vdd") return Export<decltype(&Osmium_InstallVirtualDisplayDriver)>("Osmium_InstallVirtualDisplayDriver")() ? 0 : 1;
            if (argument == L"--uninstall-vdd") return Export<decltype(&Osmium_UninstallVirtualDisplayDriver)>("Osmium_UninstallVirtualDisplayDriver")() ? 0 : 1;
            return -1;
        }

        bool IsSystemServiceRunning() const
        {
            return Export<decltype(&Osmium_IsSystemServiceRunning)>("Osmium_IsSystemServiceRunning")() != 0;
        }

        Transport CreateTransport(std::wstring_view stunHost = {}, std::uint16_t stunPort = 0,
                                  bool interfaceOnly = false) const
        {
            std::array<char, 8192> candidates{};
            void* handle = nullptr;
            int created = 0;
            if (interfaceOnly || stunHost.empty())
                created = Export<decltype(&Osmium_CreateLocalTransport)>("Osmium_CreateLocalTransport")(
                    &handle, candidates.data(), static_cast<int>(candidates.size()));
            else
            {
                const std::string host = winrt::to_string(stunHost);
                created = Export<decltype(&Osmium_CreateTransport)>("Osmium_CreateTransport")(
                    host.c_str(), stunPort, &handle, candidates.data(), static_cast<int>(candidates.size()));
            }
            if (!created || !handle) return {};
            return { handle, std::wstring(winrt::to_hstring(std::string_view(candidates.data()))) };
        }

        Transport CreateTransportWithProbeTimeout(std::wstring_view stunHost, std::uint16_t stunPort,
                                                   int timeoutMs, bool interfaceOnly) const
        {
            if (interfaceOnly || stunHost.empty() || stunPort == 0)
                return CreateTransport(stunHost, stunPort, interfaceOnly);

            // The native ABI performs DNS and STUN probing synchronously. The C# coordinator bounded its Task and
            // released a transport if that Task completed late; keep the same timeout behavior without changing
            // the ABI, and retain each late worker until it has released its handle.
            // 原生 ABI 的探测是同步调用；超时后改用本地候选，并托管迟到句柄的释放。
            auto state = std::make_shared<TransportProbeState>();
            std::jthread probe([this, state, host = std::wstring(stunHost), stunPort]
            {
                Transport result;
                try
                {
                    result = CreateTransport(host, stunPort);
                }
                catch (...)
                {
                    // A failed probe is represented by an empty result; the caller still gets the local fallback.
                }

                bool releaseResult{};
                {
                    std::lock_guard lock(state->mutex);
                    releaseResult = state->abandoned;
                    if (!releaseResult) state->result = std::move(result);
                    state->completed = true;
                }
                if (releaseResult && result.handle) DestroyTransport(result);
                state->changed.notify_one();
            });

            {
                std::unique_lock lock(state->mutex);
                if (state->changed.wait_for(lock, std::chrono::milliseconds(std::max(timeoutMs, 0)),
                                            [&state] { return state->completed; }))
                {
                    auto result = std::move(state->result);
                    lock.unlock();
                    probe.join();
                    if (result.handle) return result;
                    return CreateTransport({}, 0, true);
                }
                state->abandoned = true;
            }

            ReapCompletedTransportProbes();
            try
            {
                std::lock_guard lock(lateTransportProbeMutex_);
                lateTransportProbes_.push_back({ std::move(probe), std::move(state) });
            }
            catch (...)
            {
                // Retaining the worker keeps the engine DLL loaded until its ABI call returns.
                // If bookkeeping allocation fails, joining is the only safe way to preserve that lifetime.
                if (probe.joinable()) probe.join();
            }
            return CreateTransport({}, 0, true);
        }

        Transport CreateLanTransport(std::uint32_t localAddress, std::uint16_t& localPort) const
        {
            localPort = 0;
            void* handle{};
            const auto create = Export<decltype(&Osmium_CreateLanTransport)>("Osmium_CreateLanTransport");
            if (!create(localAddress, &handle, &localPort) || !handle || localPort == 0)
            {
                if (handle)
                {
                    Transport failedTransport{ handle, L"[]" };
                    DestroyTransport(failedTransport);
                }
                localPort = 0;
                return {};
            }
            return { handle, L"[]" };
        }

        bool ConnectLanTransport(Transport const& transport, std::uint32_t peerAddress, std::uint16_t peerPort,
                                 int localRole, std::span<std::uint8_t const, 32> key) const
        {
            if (!transport.handle || peerPort == 0 || (localRole != 1 && localRole != 2)) return false;
            return Export<decltype(&Osmium_ConnectLanTransport)>("Osmium_ConnectLanTransport")(
                transport.handle, peerAddress, peerPort, localRole, key.data()) != 0;
        }

        bool ConnectPeer(Transport const& transport, std::span<std::uint8_t const> sessionToken,
                         int role, std::wstring_view candidatesJson, int timeoutMs) const
        {
            if (!transport.handle || sessionToken.size() != 16) return false;
            const auto candidates = winrt::to_string(candidatesJson);
            int route = 0;
            std::array<char, 1024> endpoint{};
            return Export<decltype(&Osmium_ConnectPeerP2P)>("Osmium_ConnectPeerP2P")(transport.handle,
                                                                                     sessionToken.data(), role, candidates.c_str(), timeoutMs, &route, endpoint.data(),
                                                                                     static_cast<int>(endpoint.size())) != 0;
        }

        bool SetTransportEncryption(Transport const& transport, bool enabled,
                                    std::span<std::uint8_t const> key = {}) const
        {
            if (!transport.handle) return false;
            auto set = Export<decltype(&Osmium_SetTransportEncryption)>("Osmium_SetTransportEncryption");
            if (!set(transport.handle, enabled ? 1 : 0)) return false;
            if (!enabled) return true;
            if (key.size() != 32) return false;
            return Export<decltype(&Osmium_SetTransportKey)>("Osmium_SetTransportKey")(
                transport.handle, key.data()) != 0;
        }

        bool AuthenticateClient(Transport const& transport, std::span<std::uint8_t const> authTag,
                                ClientProfile const& profile, int timeoutMs) const
        {
            if (!transport.handle || authTag.size() != 32) return false;
            const auto config = NativeClientConfig(profile);
            return Export<decltype(&Osmium_AuthenticateClient)>("Osmium_AuthenticateClient")(
                transport.handle, authTag.data(), &config, timeoutMs) == 1;
        }

        int RunClientSession(Transport const& transport, ClientProfile const& profile) const
        {
            if (!transport.handle) return -1;
            const auto config = NativeClientConfig(profile);
            OsmiumClientCallbacks callbacks{};
            callbacks.onAuxData = &AuxDataCallback;
            return Export<decltype(&Osmium_RunClientSession)>("Osmium_RunClientSession")(
                transport.handle, &config, &callbacks);
        }

        void* StartClientEmbedded(Transport const& transport, void* panel, int width, int height, float scale,
                                  ClientProfile const& profile, OsmiumClientContextCallbacks callbacks) const
        {
            if (!transport.handle || !panel) return nullptr;
            const auto config = NativeClientConfig(profile);
            void* handle{};
            const auto started = Export<decltype(&Osmium_StartClientEmbeddedWithContext)>("Osmium_StartClientEmbeddedWithContext")(
                transport.handle, panel, width, height, scale, &config, &callbacks, &handle);
            return started ? handle : nullptr;
        }

        template <typename Function, typename... Args>
        decltype(auto) CallEmbedded(char const* name, void* handle, Args&&... args) const
        {
            return Export<Function>(name)(handle, std::forward<Args>(args)...);
        }

        bool WaitClientAuthHost(Transport const& transport, std::span<std::uint8_t const> temporaryTag,
                                std::span<std::uint8_t const> fixedTag, bool hasFixedCode, int timeoutMs,
                                OsmiumClientConfig& negotiatedProfile) const
        {
            if (!transport.handle || temporaryTag.size() != 32 || fixedTag.size() != 32) return false;
            return Export<decltype(&Osmium_WaitClientAuthHost)>("Osmium_WaitClientAuthHost")(
                transport.handle, temporaryTag.data(), fixedTag.data(), hasFixedCode ? 1 : 0,
                timeoutMs, &negotiatedProfile) == 1;
        }

        void* StartHostSession(Transport const& transport, OsmiumHostConfig const& hostProfile,
                               OsmiumClientConfig const& negotiatedProfile) const
        {
            if (!transport.handle) return nullptr;
            void* host = nullptr;
            OsmiumHostCallbacks callbacks{};
            callbacks.onAuxData = &AuxDataCallback;
            const auto started = Export<decltype(&Osmium_StartHostSession)>("Osmium_StartHostSession")(
                transport.handle, &hostProfile, &negotiatedProfile, &callbacks, &host);
            return started ? host : nullptr;
        }

        void* StartExtendedDisplayHost(Transport const& transport, OsmiumHostConfig const& profile,
                                       OsmiumClientConfig const& negotiated, OsmiumHostEndedContextCallback onEnded, void* context) const
        {
            return StartHostSessionWithContext(transport, profile, negotiated, onEnded, context);
        }

        void* StartHostSessionWithContext(Transport const& transport, OsmiumHostConfig const& profile,
                                          OsmiumClientConfig const& negotiated, OsmiumHostEndedContextCallback onEnded, void* context) const
        {
            if (!transport.handle) return nullptr;
            void* host{};
            const auto start = Export<decltype(&Osmium_StartHostSessionWithContext)>("Osmium_StartHostSessionWithContext");
            return start(transport.handle, &profile, &negotiated, nullptr, onEnded, context, &host) == 1 ? host : nullptr;
        }

        void* StartHostSessionWithDriverConfirmContext(Transport const& transport, OsmiumHostConfig const& profile,
                                                       OsmiumClientConfig const& negotiated,
                                                       OsmiumHostDriverConfirmContextCallback onConfirmDriverAction,
                                                       void* context) const
        {
            if (!transport.handle) return nullptr;
            void* host{};
            OsmiumHostCallbacks callbacks{};
            callbacks.onAuxData = &AuxDataCallback;
            const auto start = Export<decltype(&Osmium_StartHostSessionWithDriverConfirmContext)>(
                "Osmium_StartHostSessionWithDriverConfirmContext");
            return start(transport.handle, &profile, &negotiated, &callbacks, onConfirmDriverAction, context, &host) == 1
                ? host : nullptr;
        }

        void* StartHostSession(Transport const& transport, LocalProfile const& settings,
                               OsmiumSettings const& preferences, OsmiumClientConfig const& negotiatedProfile,
                               bool viewOnly, bool webClient,
                               OsmiumVirtualDisplayInfo const* displayBehavior = nullptr,
                               OsmiumHostDriverConfirmContextCallback onConfirmDriverAction = nullptr,
                               void* driverConfirmContext = nullptr) const
        {
            OsmiumHostConfig config{};
            std::string gpuId;
            BuildHostConfig(config, gpuId, settings, preferences, viewOnly, webClient, false);
            if (displayBehavior)
            {
                config.displayIndex = displayBehavior->displayIndex;
                config.targetDisplayDeviceName = displayBehavior->deviceName;
            }
            void* host = onConfirmDriverAction
                ? StartHostSessionWithDriverConfirmContext(transport, config, negotiatedProfile,
                                                           onConfirmDriverAction, driverConfirmContext)
                : StartHostSession(transport, config, negotiatedProfile);
            if (!host) return nullptr;
            Export<decltype(&Osmium_HostSetVirtualKeyboardPermission)>("Osmium_HostSetVirtualKeyboardPermission")(
                host, settings.hostAllowVirtualKeyboard ? 1 : 0);
            return host;
        }

        void* StartLanHostSession(Transport const& transport, LocalProfile const& settings,
                                  OsmiumSettings const& preferences, OsmiumClientConfig const& negotiatedProfile,
                                  OsmiumHostEndedContextCallback onEnded, void* context,
                                  OsmiumVirtualDisplayInfo const* displayBehavior = nullptr) const
        {
            OsmiumHostConfig config{};
            std::string gpuId;
            BuildHostConfig(config, gpuId, settings, preferences, false, false, true);
            if (displayBehavior)
            {
                config.displayIndex = displayBehavior->displayIndex;
                config.targetDisplayDeviceName = displayBehavior->deviceName;
            }
            void* host = StartHostSessionWithContext(transport, config, negotiatedProfile, onEnded, context);
            if (!host) return nullptr;
            Export<decltype(&Osmium_HostSetVirtualKeyboardPermission)>("Osmium_HostSetVirtualKeyboardPermission")(
                host, settings.hostAllowVirtualKeyboard ? 1 : 0);
            return host;
        }

        void SetHostPrivacyScreen(void* host, LocalProfile const& settings,
                                  std::filesystem::path const& dataDirectory) const
        {
            if (!host || !settings.hostAllowPrivacyScreen) return;
            std::wstring wallpaper;
            if (settings.hostUsePrivacyWallpaper)
                wallpaper = (dataDirectory / std::wstring(WindowsWallpaper::PrivacyWallpaperFileName)).native();
            Export<decltype(&Osmium_HostAllowPrivacyScreen)>("Osmium_HostAllowPrivacyScreen")(
                host, wallpaper.empty() ? nullptr : wallpaper.c_str());
        }

        bool SetHostSessionVirtualDisplayPermission(void* host, bool allowed) const noexcept
        {
            if (!host) return false;
            try
            {
                Export<decltype(&Osmium_HostSetSessionVirtualDisplayPermission)>("Osmium_HostSetSessionVirtualDisplayPermission")(host, allowed ? 1 : 0);
                return true;
            }
            catch (...)
            {
                return false;
            }
        }

        void EnableHostFixedFrameRate(void* host) const
        {
            Export<decltype(&Osmium_HostSetFixedFrameRate)>("Osmium_HostSetFixedFrameRate")(host, 1);
        }

        void StopHostSession(void* host) const noexcept
        {
            if (host) Export<decltype(&Osmium_StopHostSession)>("Osmium_StopHostSession")(host);
        }

        void StopClientSession() const noexcept
        {
            const auto address = GetProcAddress(module_, "Osmium_StopClientSession");
            if (!address) return;
#pragma warning(suppress : 4191)
            reinterpret_cast<decltype(&Osmium_StopClientSession)>(address)();
        }

        void DestroyTransport(Transport& transport) const noexcept
        {
            if (!transport.handle) return;
            using Function = decltype(&Osmium_DestroyTransport);
            const auto address = GetProcAddress(module_, "Osmium_DestroyTransport");
            if (address)
            {
#pragma warning(suppress : 4191)
                reinterpret_cast<Function>(address)(transport.handle);
            }
            transport.handle = nullptr;
        }

    private:
        struct TransportProbeState final
        {
            std::mutex mutex;
            std::condition_variable changed;
            Transport result;
            bool completed{}, abandoned{};
        };

        struct LateTransportProbe final
        {
            std::jthread worker;
            std::shared_ptr<TransportProbeState> state;
        };

        void ReapCompletedTransportProbes() const
        {
            std::lock_guard lock(lateTransportProbeMutex_);
            std::erase_if(lateTransportProbes_, [](LateTransportProbe const& probe)
            {
                std::lock_guard stateLock(probe.state->mutex);
                return probe.state->completed;
            });
        }

        void DrainLateTransportProbes() noexcept
        {
            std::vector<LateTransportProbe> pending;
            {
                std::lock_guard lock(lateTransportProbeMutex_);
                pending.swap(lateTransportProbes_);
            }
            // A late probe may still call this Engine's ABI table and release its result.
            // Join it before shutdown or FreeLibrary invalidates that context.
            // 延迟探测仍可能调用本引擎 ABI 并释放句柄；卸载 DLL 前先等待这些调用结束。
            pending.clear();
        }

        void BuildHostConfig(OsmiumHostConfig& config, std::string& gpuId, LocalProfile const& settings,
                             OsmiumSettings const& preferences, bool viewOnly, bool webClient, bool lan) const
        {
            auto preferredGpu = std::wstring_view(preferences.PreferredEncoderGpuId);
            const auto first = preferredGpu.find_first_not_of(L" \t\r\n");
            preferredGpu = first == std::wstring_view::npos ? std::wstring_view{} :
                preferredGpu.substr(first, preferredGpu.find_last_not_of(L" \t\r\n") - first + 1);
            gpuId = winrt::to_string(preferredGpu);
            config.displayIndex = settings.hostDisplayIndex;
            config.maxWidth = settings.hostMaxWidth;
            config.maxHeight = settings.hostMaxHeight;
            config.maxFps = settings.hostLimitVideoRates ? settings.hostMaxFps : 0;
            config.maxBitrateKbps = settings.hostLimitVideoRates ? settings.hostMaxBitrateKbps : 0;
            config.relayMaxBitrateKbps = preferences.EffectiveRelayMaxBitrateKbps();
            config.codecPreference = static_cast<int>(preferences.HostCodec);
            config.encoderPreference = static_cast<int>(preferences.HostEncoderMode);
            config.captureAudio = settings.hostCaptureAudio ?
                (webClient ? OSMIUM_HOST_AUDIO_MIXED : OSMIUM_HOST_AUDIO_MUSIC) : OSMIUM_HOST_AUDIO_DISABLED;
            config.preferredEncoderGpuId = gpuId.empty() ? nullptr : gpuId.c_str();
            config.allowInputControl = settings.hostAllowInputControl && !viewOnly ? 1 : 0;
            config.captureCursor = settings.hostCaptureCursor ? 1 : 0;
            config.allowRemoteDriverMgmt = !lan && settings.hostAllowRemoteDriverMgmt && !viewOnly ? 1 : 0;
            config.requireLocalDriverConfirm = settings.hostRequireDriverConfirm ? 1 : 0;
            config.wakeDisplayOnConnect = preferences.HostWakeDisplayOnConnect ? 1 : 0;
        }

        static void AuxDataCallback(std::uint8_t const* data, std::int32_t length) noexcept
        {
            auto* self = active_.load(std::memory_order_acquire);
            if (!self || !data || length <= 0) return;
            try
            {
                AuxDataHandler handler;
                {
                    std::scoped_lock lock(self->auxMutex_); handler = self->auxDataHandler_;
                }
                if (handler) handler(std::span<std::uint8_t const>(data, static_cast<std::size_t>(length)));
            }
            catch (...)
            {
            }
        }

        static OsmiumClientConfig NativeClientConfig(ClientProfile const& profile)
        {
            OsmiumClientConfig config{};
            config.windowTitle = profile.windowTitle.c_str();
            config.targetWidth = profile.targetWidth;
            config.targetHeight = profile.targetHeight;
            config.fps = profile.fps;
            config.bitrateKbps = profile.bitrateKbps;
            config.windowMode = profile.windowMode;
            config.codecPreference = profile.codecPreference;
            config.decoderPreference = profile.decoderPreference;
            config.captureSysKeysMode = profile.captureSysKeysMode;
            config.enableVsync = profile.enableVsync ? 1 : 0;
            config.enableHdr = profile.enableHdr ? 1 : 0;
            config.enableYuv444 = profile.enableYuv444 ? 1 : 0;
            config.showPerformanceOverlay = profile.showPerformanceOverlay ? 1 : 0;
            config.absoluteMouseMode = profile.absoluteMouseMode ? 1 : 0;
            config.mouseMode = profile.mouseMode;
            config.absoluteTouchMode = profile.absoluteTouchMode ? 1 : 0;
            config.swapMouseButtons = profile.swapMouseButtons ? 1 : 0;
            config.reverseScrollDirection = profile.reverseScrollDirection ? 1 : 0;
            config.multiController = profile.multiController ? 1 : 0;
            config.swapFaceButtons = profile.swapFaceButtons ? 1 : 0;
            config.gamepadMouse = profile.gamepadMouse ? 1 : 0;
            config.backgroundGamepad = profile.backgroundGamepad ? 1 : 0;
            config.keepAwake = profile.keepAwake ? 1 : 0;
            config.muteOnFocusLoss = profile.muteOnFocusLoss ? 1 : 0;
            config.enableVirtualSpeaker = profile.enableVirtualSpeaker ? 1 : 0;
            config.enableVirtualMic = profile.enableVirtualMic ? 1 : 0;
            config.localMicDeviceId = profile.localMicDeviceId.c_str();
            config.preferredDecoderGpuId = profile.preferredDecoderGpuId.c_str();
            return config;
        }

        static std::wstring Utf8(char const* value, std::size_t capacity)
        {
            const auto end = std::find(value, value + capacity, '\0');
            if (end == value) return {};
            const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value,
                                                    static_cast<int>(end - value), nullptr, 0);
            if (!length) return std::wstring(value, value + (end - value));
            std::wstring result(static_cast<std::size_t>(length), L'\0');
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value, static_cast<int>(end - value),
                                result.data(), length);
            return result;
        }

        template <typename Function>
        Function Export(char const* name) const
        {
            const auto address = GetProcAddress(module_, name);
            if (!address) winrt::throw_last_error();
#pragma warning(suppress : 4191) // The type comes from the engine's public header.
            return reinterpret_cast<Function>(address);
        }

        HMODULE module_{};
        mutable std::mutex lateTransportProbeMutex_;
        mutable std::vector<LateTransportProbe> lateTransportProbes_;
        std::mutex m_virtualDisplayInstallMutex;
        std::mutex auxMutex_;
        AuxDataHandler auxDataHandler_;
        inline static std::atomic<Engine*> active_{};
        decltype(&Osmium_Shutdown) shutdown_{};
        decltype(&Osmium_EnumDisplays) displays_{};
        decltype(&Osmium_EnumMicDevices) microphones_{};
        decltype(&Osmium_EnumGpus) gpus_{};
        decltype(&Osmium_GetConnectedGamepads) gamepads_{};
        decltype(&Osmium_PollGamepadState) pollGamepad_{};
        decltype(&Osmium_GetDriverStatus) driverStatus_{};
        decltype(&Osmium_GetVirtualDisplayDriverStatus) virtualDisplayStatus_{};
    };
}
