module;

#include <windows.h>
#include <shlobj.h>
#include <objbase.h>

#undef GetObject

module Osmium.Core.SettingsService;
import std;
import winrt.Windows.Foundation;
import winrt.Windows.Data.Json;
import Osmium.Core.DeviceIdentity;
import Osmium.Core.DateTimeFormatting;
import Osmium.Core.OsmiumSettings;
import Osmium.Core.DpapiStorage;
import Osmium.Core.ServiceAutoStart;
import Osmium.Core.NativeEngineApi;

namespace Osmium::Core
{
    namespace
    {
        using winrt::Windows::Data::Json::JsonObject;
        std::mutex extendedDisplayPlacementsMutex;

        std::string ReadFile(std::filesystem::path const& path)
        {
            std::ifstream file(path, std::ios::binary | std::ios::ate);
            const auto size = file.tellg();
            if (size <= 0 || size > 4 * 1024 * 1024) return {};
            std::string bytes(static_cast<std::size_t>(size), '\0');
            file.seekg(0);
            if (!file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return {};
            return bytes;
        }

        JsonObject Parse(std::string_view bytes)
        {
            if (bytes.starts_with("\xef\xbb\xbf")) bytes.remove_prefix(3);
            JsonObject object{nullptr};
            if (!bytes.empty())
            {
                try { JsonObject::TryParse(winrt::to_hstring(bytes), object); }
                catch (winrt::hresult_error const&) { return nullptr; }
            }
            return object;
        }

        std::string Serialize(JsonObject const& object)
        {
            const auto text = winrt::to_string(object.Stringify());
            return text;
        }

        void WriteFileAtomically(std::filesystem::path const& path, std::string const& bytes)
        {
            std::filesystem::create_directories(path.parent_path());
            auto temporary = path;
            temporary += L".tmp";
            HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
            if (file == INVALID_HANDLE_VALUE) winrt::throw_last_error();
            DWORD written = 0;
            const bool success = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                written == bytes.size() && FlushFileBuffers(file);
            const DWORD error = success ? ERROR_SUCCESS : GetLastError();
            CloseHandle(file);
            if (!success)
            {
                DeleteFileW(temporary.c_str());
                winrt::throw_hresult(HRESULT_FROM_WIN32(error));
            }
            if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            {
                const DWORD moveError = GetLastError();
                DeleteFileW(temporary.c_str());
                winrt::throw_hresult(HRESULT_FROM_WIN32(moveError));
            }
        }

        struct SecureString
        {
            std::string& value;
            ~SecureString()
            {
                if (!value.empty()) SecureZeroMemory(value.data(), value.size());
            }
        };

        void SaveIdentity(JsonObject const& identity, std::filesystem::path const& path, bool serviceHostMode = false)
        {
            auto plain = Serialize(identity);
            SecureString wipe{plain};
            const std::string_view entropy = serviceHostMode
                ? "Osmium.Device.ServiceIdentity.v1" : "Osmium.Device.Identity.v1";
            const auto plainBytes = std::as_bytes(std::span(plain.data(), plain.size()));
            const auto entropyBytes = std::as_bytes(std::span(entropy.data(), entropy.size()));
            auto encrypted = DpapiStorage::Protect(plainBytes, entropyBytes, L"Osmium device identity", serviceHostMode);
            if (!encrypted) winrt::throw_last_error();
            std::string bytes(reinterpret_cast<char const*>(encrypted->data()), encrypted->size());
            WriteFileAtomically(path, bytes);
            if (!serviceHostMode && IsServiceAutoStartEnabled())
            {
                constexpr std::string_view serviceEntropy = "Osmium.Device.ServiceIdentity.v1";
                const auto serviceEntropyBytes = std::as_bytes(std::span(serviceEntropy.data(), serviceEntropy.size()));
                auto serviceCipher = DpapiStorage::Protect(plainBytes, serviceEntropyBytes,
                    L"Osmium service device identity", true);
                if (serviceCipher)
                {
                    DpapiStorage::WriteBytesAtomic(path.parent_path() / L"osmium_identity.svc.dat", *serviceCipher);
                    WriteServiceIdentityBytes(*serviceCipher);
                }
            }
        }

        JsonObject ReadEncryptedIdentity(std::filesystem::path const& path)
        {
            auto cipher = ReadFile(path);
            if (cipher.empty()) return nullptr;
            constexpr std::array<std::string_view, 2> entropyValues{
                "Osmium.Device.Identity.v1", "Osmium.Device.ServiceIdentity.v1"};
            for (const auto entropyValue : entropyValues)
            {
                const auto cipherBytes = std::as_bytes(std::span(cipher.data(), cipher.size()));
                const auto entropyBytes = std::as_bytes(std::span(entropyValue.data(), entropyValue.size()));
                auto plaintext = DpapiStorage::Unprotect(cipherBytes, entropyBytes);
                if (plaintext && !plaintext->empty())
                {
                    auto parsed = Parse({reinterpret_cast<char const*>(plaintext->data()), plaintext->size()});
                    SecureZeroMemory(plaintext->data(), plaintext->size());
                    if (parsed) return parsed;
                }
            }
            return nullptr;
        }

        winrt::hstring ReadString(JsonObject const& object, winrt::hstring const& key)
        {
            if (!object || !object.HasKey(key)) return {};
            constexpr auto stringType = winrt::Windows::Data::Json::JsonValueType::String;
            const auto value = object.GetNamedValue(key);
            return value.ValueType() == stringType ? value.GetString() : winrt::hstring{};
        }

        bool ReadBoolean(JsonObject const& object, winrt::hstring const& key, bool fallback = false)
        {
            if (!object || !object.HasKey(key)) return fallback;
            const auto value = object.GetNamedValue(key);
            return value.ValueType() == winrt::Windows::Data::Json::JsonValueType::Boolean ? value.GetBoolean() : fallback;
        }

        template<std::integral Integer>
        Integer ReadInteger(JsonObject const& object, winrt::hstring const& key, Integer fallback)
        {
            if (!object || !object.HasKey(key)) return fallback;
            const auto value = object.GetNamedValue(key);
            if (value.ValueType() != winrt::Windows::Data::Json::JsonValueType::Number) return fallback;
            const double number = value.GetNumber();
            constexpr double maximumExactJsonInteger = 9007199254740991.0;
            constexpr double lower = std::max(-maximumExactJsonInteger, static_cast<double>(std::numeric_limits<Integer>::min()));
            constexpr double upper = std::min(maximumExactJsonInteger, static_cast<double>(std::numeric_limits<Integer>::max()));
            if (!std::isfinite(number) || std::trunc(number) != number || number < lower || number > upper) return fallback;
            return static_cast<Integer>(number);
        }

        double ReadReal(JsonObject const& object, winrt::hstring const& key, double fallback)
        {
            if (!object || !object.HasKey(key)) return fallback;
            const auto value = object.GetNamedValue(key);
            if (value.ValueType() != winrt::Windows::Data::Json::JsonValueType::Number) return fallback;
            const double number = value.GetNumber();
            return std::isfinite(number) ? number : fallback;
        }

        std::wstring NormalizeOsdDeviceId(std::wstring_view id)
        {
            if (!id.starts_with(L"lan:")) return DeviceIdentity::NormalizeDeviceId(id);
            if (id.size() != 68 || !std::ranges::all_of(id.substr(4), [](wchar_t c)
                { return (c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'F'); })) return {};
            return std::wstring(id);
        }

        std::optional<RemoteOsdPosition> ReadOsdPosition(JsonObject const& layout, winrt::hstring const& key)
        {
            using winrt::Windows::Data::Json::JsonValueType;
            if (!layout || !layout.HasKey(key) || layout.GetNamedValue(key).ValueType() != JsonValueType::Object) return std::nullopt;
            const JsonObject position = layout.GetNamedObject(key);
            const double missing = std::numeric_limits<double>::quiet_NaN();
            const double x = ReadReal(position, L"x", missing), y = ReadReal(position, L"y", missing);
            if (!std::isfinite(x) || !std::isfinite(y)) return std::nullopt;
            return RemoteOsdPosition{std::clamp(x, 0.0, 1.0), std::clamp(y, 0.0, 1.0)};
        }

        JsonObject WriteOsdLayout(RemoteOsdLayout const& layout)
        {
            using namespace winrt::Windows::Data::Json;
            const auto position = [](RemoteOsdPosition const& value)
            {
                JsonObject result;
                result.Insert(L"x", JsonValue::CreateNumberValue(value.X));
                result.Insert(L"y", JsonValue::CreateNumberValue(value.Y));
                return result;
            };
            JsonObject result;
            if (layout.Performance) result.Insert(L"performance", position(*layout.Performance));
            else result.Insert(L"performance", JsonValue::CreateNullValue());
            if (layout.Network) result.Insert(L"network", position(*layout.Network));
            else result.Insert(L"network", JsonValue::CreateNullValue());
            return result;
        }

        std::wstring FormatRecentSessionTimestamp(winrt::Windows::Foundation::DateTime const& value)
        {
            const auto utc = winrt::clock::to_sys(value);
            const auto dayPoint = std::chrono::floor<std::chrono::days>(utc);
            const std::chrono::year_month_day date{dayPoint};
            const std::chrono::hh_mm_ss time{utc - dayPoint};
            // .NET DateTimeOffset preserves seven fractional digits (100 ns ticks); write that precision in UTC.
            const auto appendNumber = [](std::wstring& destination, int number, int width)
            {
                auto digits = std::to_wstring(number);
                if (digits.size() < static_cast<std::size_t>(width))
                    destination.append(static_cast<std::size_t>(width) - digits.size(), L'0');
                destination.append(digits);
            };
            std::wstring result;
            result.reserve(33);
            appendNumber(result, static_cast<int>(date.year()), 4); result.push_back(L'-');
            appendNumber(result, static_cast<int>(static_cast<unsigned>(date.month())), 2); result.push_back(L'-');
            appendNumber(result, static_cast<int>(static_cast<unsigned>(date.day())), 2); result.push_back(L'T');
            appendNumber(result, static_cast<int>(time.hours().count()), 2); result.push_back(L':');
            appendNumber(result, static_cast<int>(time.minutes().count()), 2); result.push_back(L':');
            appendNumber(result, static_cast<int>(time.seconds().count()), 2); result.push_back(L'.');
            const auto fraction = std::chrono::duration_cast<std::chrono::duration<std::int64_t, std::ratio<1, 10'000'000>>>(
                time.subseconds()).count();
            appendNumber(result, static_cast<int>(fraction), 7);
            result.append(L"+00:00");
            return result;
        }

        void ReadRecentSessions(JsonObject const& json, OsmiumSettings& settings)
        {
            if (!json.HasKey(L"recentSessions") ||
                json.GetNamedValue(L"recentSessions").ValueType() != winrt::Windows::Data::Json::JsonValueType::Array)
                return;

            // Keep normalized device IDs unique and in file order; the legacy service retains the twelve newest entries.
            // 设备 ID 归一化后去重，保留文件中的最近优先顺序。
            std::set<std::wstring, std::less<>> seen;
            for (auto const& value : json.GetNamedArray(L"recentSessions"))
            {
                if (settings.RecentSessions.size() == OsmiumSettings::RecentSessionLimit) break;
                if (value.ValueType() != winrt::Windows::Data::Json::JsonValueType::Object) continue;
                const auto item = value.GetObject();
                RecentSessionRecord record;
                record.DeviceId = DeviceIdentity::NormalizeDeviceId(ReadString(item, L"deviceId"));
                if (record.DeviceId.empty() || !seen.emplace(record.DeviceId).second) continue;
                record.Alias = std::wstring(ReadString(item, L"alias"));
                if (item.HasKey(L"remark"))
                {
                    const auto remark = item.GetNamedValue(L"remark");
                    if (remark.ValueType() == winrt::Windows::Data::Json::JsonValueType::String)
                        record.Remark = std::wstring(remark.GetString());
                }
                const auto timestampText = ReadString(item, L"lastConnectedAt");
                if (const auto timestamp = ParseIsoTimestamp(
                    std::wstring_view(timestampText.c_str(), timestampText.size())))
                    record.LastConnectedAt = *timestamp;
                settings.RecentSessions.push_back(std::move(record));
            }
        }

        winrt::hstring JsonFieldKey(std::wstring_view pascalName)
        {
            std::wstring key(pascalName);
            if (!key.empty() && key.front() >= L'A' && key.front() <= L'Z') key.front() += L'a' - L'A';
            return winrt::hstring(key);
        }

        template<typename Enum>
        Enum ReadEnum(JsonObject const& object, winrt::hstring const& key, Enum fallback,
            std::initializer_list<std::pair<std::wstring_view, Enum>> values)
        {
            if (!object || !object.HasKey(key)) return fallback;
            const auto value = object.GetNamedValue(key);
            if (value.ValueType() == winrt::Windows::Data::Json::JsonValueType::String)
            {
                const auto name = value.GetString();
                const std::wstring_view view(name.c_str(), name.size());
                for (auto const& [text, mapped] : values) if (view == text) return mapped;
            }
            else if (value.ValueType() == winrt::Windows::Data::Json::JsonValueType::Number)
            {
                const auto number = value.GetNumber();
                for (auto const& entry : values)
                    if (number == static_cast<double>(std::to_underlying(entry.second))) return entry.second;
            }
            return fallback;
        }

        template<typename Enum>
        winrt::hstring WriteEnum(Enum value, std::initializer_list<std::pair<std::wstring_view, Enum>> values)
        {
            for (auto const& [text, mapped] : values) if (value == mapped) return winrt::hstring(text);
            return winrt::hstring(L"Auto");
        }

        template<typename T>
        void WriteNumber(JsonObject const& object, winrt::hstring const& key, T value)
        {
            object.Insert(key, winrt::Windows::Data::Json::JsonValue::CreateNumberValue(static_cast<double>(value)));
        }

        winrt::hstring GuidString(winrt::guid const& id)
        {
            GUID value{};
            std::memcpy(&value, &id, sizeof(value));
            wchar_t text[39]{};
            if (!StringFromGUID2(value, text, ARRAYSIZE(text))) return {};
            std::wstring formatted(text);
            if (formatted.size() == 38) formatted = formatted.substr(1, 36);
            return winrt::hstring(formatted);
        }
    }

    SettingsService::SettingsService(std::filesystem::path const& executableDirectory)
        : SettingsService(executableDirectory, {}, false)
    {
    }

    SettingsService::SettingsService(std::filesystem::path const& executableDirectory,
        std::filesystem::path const& dataDirectoryOverride, bool serviceHostMode)
        : serviceHostMode_(serviceHostMode)
    {
        if (!dataDirectoryOverride.empty())
        {
            dataDirectory_ = dataDirectoryOverride;
            return;
        }
        if (std::filesystem::is_regular_file(executableDirectory / L"portable.dat"))
        {
            dataDirectory_ = executableDirectory / L"OsmiumData";
            return;
        }

        PWSTR knownFolder = nullptr;
        winrt::check_hresult(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &knownFolder));
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> folder(knownFolder, CoTaskMemFree);
        dataDirectory_ = std::filesystem::path(folder.get()) / L"Osmium";
    }

    bool SettingsService::HasStoredIdentity() const
    {
        winrt::Windows::Data::Json::JsonObject identity = ReadEncryptedIdentity(IdentityFilePath());
        if (!identity) identity = Parse(ReadFile(dataDirectory_ / L"identity.json"));
        return identity && ReadString(identity, L"deviceId").size() == 9 &&
            ReadString(identity, L"deviceSecret").size() >= 16;
    }

    void SettingsService::EnsureIdentity() const
    {
        if (serviceHostMode_) return;
        const auto path = IdentityFilePath();
        auto identity = ReadEncryptedIdentity(path);
        if (!identity) identity = Parse(ReadFile(dataDirectory_ / L"identity.json"));
        if (!identity) identity = JsonObject{};
        DeviceIdentity model;
        model.deviceId = std::wstring(ReadString(identity, L"deviceId"));
        model.deviceSecret = std::wstring(ReadString(identity, L"deviceSecret"));
        model.deviceName = std::wstring(ReadString(identity, L"deviceName"));
        model.temporaryAccessCode = std::wstring(ReadString(identity, L"temporaryAccessCode"));
        model.fixedAccessCode = std::wstring(ReadString(identity, L"fixedAccessCode"));
        model.useFixedAccessCode = ReadBoolean(identity, L"useFixedAccessCode");
        const auto policy = ReadString(identity, L"refreshPolicy");
        if (policy == L"ManualOnly") model.refreshPolicy = AccessCodeRefreshPolicy::ManualOnly;
        else if (policy == L"OnAppStartup") model.refreshPolicy = AccessCodeRefreshPolicy::OnAppStartup;
        model.EnsureValid();
        if (model.refreshPolicy == AccessCodeRefreshPolicy::OnAppStartup)
            model.temporaryAccessCode = DeviceIdentity::GenerateAccessCode();
        const wchar_t* refreshPolicy = model.refreshPolicy == AccessCodeRefreshPolicy::ManualOnly ? L"ManualOnly" :
            model.refreshPolicy == AccessCodeRefreshPolicy::OnAppStartup ? L"OnAppStartup" : L"AfterEachSession";
        identity.Insert(L"deviceId", winrt::Windows::Data::Json::JsonValue::CreateStringValue(model.deviceId));
        identity.Insert(L"deviceSecret", winrt::Windows::Data::Json::JsonValue::CreateStringValue(model.deviceSecret));
        identity.Insert(L"deviceName", winrt::Windows::Data::Json::JsonValue::CreateStringValue(model.deviceName));
        identity.Insert(L"temporaryAccessCode", winrt::Windows::Data::Json::JsonValue::CreateStringValue(model.temporaryAccessCode));
        identity.Insert(L"fixedAccessCode", winrt::Windows::Data::Json::JsonValue::CreateStringValue(model.fixedAccessCode));
        identity.Insert(L"useFixedAccessCode", winrt::Windows::Data::Json::JsonValue::CreateBooleanValue(model.useFixedAccessCode));
        identity.Insert(L"refreshPolicy", winrt::Windows::Data::Json::JsonValue::CreateStringValue(refreshPolicy));
        SaveIdentity(identity, path, serviceHostMode_);
        DeleteFileW((dataDirectory_ / L"identity.json").c_str());
    }

    std::filesystem::path SettingsService::IdentityFilePath() const
    {
        return dataDirectory_ / (serviceHostMode_ ? L"osmium_identity.svc.dat" : L"osmium_identity.dat");
    }

    void SettingsService::StageServiceIdentityForElevation() const
    {
        if (serviceHostMode_) return;
        auto identity = ReadEncryptedIdentity(dataDirectory_ / L"osmium_identity.dat");
        if (!identity) identity = Parse(ReadFile(dataDirectory_ / L"identity.json"));
        if (!identity) throw std::runtime_error("No local device identity is available to stage for the service.");
        SaveIdentity(identity, dataDirectory_ / L"osmium_identity.svc.dat", true);
    }

    bool SettingsService::IsInteractiveUserSession() const noexcept
    {
        if (serviceHostMode_) return false;
        static const bool interactive = []
        {
            DWORD session{};
            USEROBJECTFLAGS flags{};
            return ProcessIdToSessionId(GetCurrentProcessId(), &session) && session != 0 &&
                GetUserObjectInformationW(GetProcessWindowStation(), UOI_FLAGS, &flags, sizeof(flags), nullptr) &&
                (flags.dwFlags & WSF_VISIBLE) != 0;
        }();
        return interactive;
    }

    LocalProfile SettingsService::ReadLocalProfile() const
    {
        auto identity = ReadEncryptedIdentity(IdentityFilePath());
        if (!identity) identity = Parse(ReadFile(dataDirectory_ / L"identity.json"));
        const auto settings = Parse(ReadFile(dataDirectory_ / L"settings.json"));
        auto deviceName = ReadString(identity, L"deviceName");
        if (deviceName.empty())
        {
            wchar_t name[MAX_COMPUTERNAME_LENGTH + 1]{};
            DWORD length = ARRAYSIZE(name);
            if (GetComputerNameW(name, &length)) deviceName = winrt::hstring(std::wstring_view(name, length));
        }
        return {
            deviceName,
            ReadString(identity, L"deviceId"),
            ReadString(identity, L"deviceSecret"),
            ReadString(identity, L"temporaryAccessCode"),
            ReadString(settings, L"language"),
            ReadString(settings, L"uiTheme"),
            ReadString(identity, L"fixedAccessCode"),
            ReadString(identity, L"refreshPolicy"),
            ReadString(settings, L"signalingServerOverride"),
            ReadBoolean(identity, L"useFixedAccessCode"),
            !settings || !settings.HasKey(L"bypassLocalProxy") || ReadBoolean(settings, L"bypassLocalProxy"),
            !settings || !settings.HasKey(L"allowRemoteControl") || ReadBoolean(settings, L"allowRemoteControl"),
            ReadBoolean(settings, L"hostAllowRemotePower"),
            ReadBoolean(settings, L"hostAllowQuickLaunch"),
            ReadBoolean(settings, L"requireApprovalDialog"),
            !settings || !settings.HasKey(L"enableEncryption") || ReadBoolean(settings, L"enableEncryption"),
            ReadInteger(settings, L"hostDisplayIndex", 0),
            ReadInteger(settings, L"hostMaxWidth", 1920),
            ReadInteger(settings, L"hostMaxHeight", 1080),
            ReadInteger(settings, L"hostMaxFps", 120),
            ReadInteger(settings, L"hostMaxBitrateKbps", 60000),
            ReadBoolean(settings, L"hostLimitVideoRates"),
            !settings || !settings.HasKey(L"hostCaptureAudio") || ReadBoolean(settings, L"hostCaptureAudio"),
            !settings || !settings.HasKey(L"hostAllowInputControl") || ReadBoolean(settings, L"hostAllowInputControl"),
            !settings || !settings.HasKey(L"hostCaptureCursor") || ReadBoolean(settings, L"hostCaptureCursor"),
            !settings || !settings.HasKey(L"hostAllowPrivacyScreen") || ReadBoolean(settings, L"hostAllowPrivacyScreen"),
            ReadBoolean(settings, L"hostUsePrivacyWallpaper"),
            ReadBoolean(settings, L"hostAllowVirtualKeyboard"),
            ReadBoolean(settings, L"hostAllowRemoteDriverMgmt"),
            !settings || !settings.HasKey(L"hostRequireDriverConfirm") || ReadBoolean(settings, L"hostRequireDriverConfirm"),
        };
    }

    OsmiumSettings SettingsService::ReadSettings() const
    {
        using namespace winrt::Windows::Data::Json;
        auto json = Parse(ReadFile(dataDirectory_ / L"settings.json"));
        OsmiumSettings settings;
        if (!json) return settings;

#define WIDEN_IMPL(value) L##value
#define WIDEN(value) WIDEN_IMPL(value)
#define READ_BOOL(name) settings.name = ReadBoolean(json, JsonFieldKey(WIDEN(#name)), settings.name)
#define READ_INT(name) settings.name = ReadInteger(json, JsonFieldKey(WIDEN(#name)), settings.name)
#define READ_STRING(name) if (json.HasKey(JsonFieldKey(WIDEN(#name)))) settings.name = std::wstring(ReadString(json, JsonFieldKey(WIDEN(#name))))
        READ_BOOL(ConservativeNatPunch); READ_BOOL(BypassLocalProxy); READ_BOOL(EnableEncryption); READ_BOOL(AutomaticRelayFallback); READ_BOOL(ShowLaunchAnimation);
        settings.BossKeyModifiers = static_cast<std::uint32_t>(std::clamp(ReadInteger(json, L"bossKeyModifiers", static_cast<long long>(settings.BossKeyModifiers)), 0LL, 15LL));
        settings.BossKeyVirtualKey = static_cast<std::uint32_t>(std::clamp(ReadInteger(json, L"bossKeyVirtualKey", static_cast<long long>(settings.BossKeyVirtualKey)), 0LL, 0xFFFFLL));
        READ_BOOL(AllowRemoteControl); READ_BOOL(AllowLanRemoteControl); READ_INT(LanListenPort);
        READ_BOOL(RequireApprovalDialog); READ_BOOL(FullscreenBarOnLeft);
        READ_INT(ClientOutputVolume); READ_INT(HostDisplayIndex); READ_INT(HostMaxWidth); READ_INT(HostMaxHeight);
        settings.HostDisplayBehaviorMode = ReadEnum(json, L"hostDisplayBehavior", settings.HostDisplayBehaviorMode,
            {{L"Unchanged", HostDisplayBehavior::Unchanged}, {L"Extend", HostDisplayBehavior::Extend},
             {L"Primary", HostDisplayBehavior::Primary}, {L"Only", HostDisplayBehavior::Only}, {L"Mirrored", HostDisplayBehavior::Mirrored}});
        READ_BOOL(HostLimitVideoRates); READ_BOOL(HostFixedFrameRate); READ_INT(HostMaxFps); READ_INT(HostMaxBitrateKbps);
        READ_BOOL(HostCaptureAudio); READ_BOOL(HostAllowInputControl); READ_BOOL(HostCaptureCursor); READ_BOOL(HostWakeDisplayOnConnect);
        READ_BOOL(HostAllowPrivacyScreen); READ_BOOL(HostDisableEnergySaverDuringSession); READ_BOOL(HostUsePrivacyWallpaper); READ_BOOL(HostAllowRemoteDriverMgmt);
        READ_BOOL(HostRequireDriverConfirm); READ_INT(SettingsSchemaVersion); READ_INT(TargetWidth); READ_INT(TargetHeight);
        READ_INT(Fps); READ_INT(BitrateKbps); READ_BOOL(UnlockBitrate); READ_BOOL(AutoAdjustBitrate); READ_INT(PacketSize);
        READ_STRING(PreferredEncoderGpuId); READ_STRING(PreferredEncoderGpuName);
        READ_STRING(PreferredDecoderGpuId); READ_STRING(PreferredDecoderGpuName);
        READ_BOOL(EnableVsync); READ_BOOL(EnableFramePacing); READ_BOOL(EnableHdr); READ_BOOL(EnableYuv444);
        READ_BOOL(ShowPerformanceOverlay); READ_BOOL(ShowNetworkOsd); READ_BOOL(OsdPositionLocked); READ_INT(ClientScalePercent); READ_BOOL(ShowConnectionWarnings);
        READ_BOOL(ShowConfigurationWarnings); READ_BOOL(MuteHostSpeakers); READ_BOOL(MuteOnFocusLoss);
        READ_STRING(PreferredLocalMicDeviceId); READ_BOOL(AbsoluteMouseMode); READ_BOOL(AbsoluteTouchMode);
        READ_BOOL(SwapMouseButtons); READ_BOOL(ReverseScrollDirection); READ_BOOL(MultiController);
        READ_BOOL(SwapFaceButtons); READ_BOOL(GamepadMouse); READ_BOOL(BackgroundGamepad); READ_BOOL(KeepAwake);
        READ_BOOL(CloseToTray); READ_BOOL(HideToTrayOnMinimize); READ_BOOL(ConfirmRemoteWindowClose); READ_BOOL(HostNotifyOnConnect);
        READ_BOOL(HostFlashTaskbarOnConnect); READ_BOOL(HostLockWindowDuringRemote); READ_BOOL(HostLockScreenAfterSession);
        READ_BOOL(HostPopupWindowOnConnect); READ_BOOL(HostPopupWindowOnlyNonSameAccount);
        READ_BOOL(StandaloneFileTransferEnabled); READ_BOOL(StandaloneFileTransferExplicitlyEnabled);
        READ_BOOL(HostAllowFileTransfer); READ_BOOL(HostAllowRemotePower); READ_BOOL(HostAllowQuickLaunch);
        READ_BOOL(EnableSharedClipboard); READ_BOOL(SharedClipboardSyncImages); READ_INT(SharedClipboardMaxSizeMb);
        settings.SharedClipboardMaxSizeMb = std::clamp(settings.SharedClipboardMaxSizeMb, 1, 64);
        READ_BOOL(EnableFileTransfer); READ_INT(FileTransferMaxSizeMb); READ_BOOL(AdvancedSettingsUnlocked);
        READ_INT(AdvStunProbeTimeoutMs); READ_INT(AdvP2pPunchTimeoutMs); READ_INT(AdvP2pMaxAttempts);
        READ_INT(AdvKcpMode); READ_INT(AdvKcpIntervalMs); READ_INT(AdvKcpMinRtoMs); READ_INT(AdvKcpWndSize);
        READ_BOOL(AdvRelayAutoUpgradeP2p); READ_INT(AdvRelayUpgradeInitialDelaySec); READ_INT(AdvRelayUpgradeIntervalSec);
        READ_INT(AdvRelayMaxVideoQueueKb); READ_INT(AdvRelaySendWindowMaxKb); READ_INT(AdvRelayConnectTimeoutMs);
        READ_INT(AdvRelaySilenceTimeoutMs); READ_INT(AdvRelayMaxBitrateKbps); READ_INT(AdvSwapChainBufferCount);
        READ_INT(AdvPresentSyncMode); READ_INT(AdvSwDecodeThreads); READ_BOOL(AdvHostGpuZeroCopyEncode);
        READ_INT(AdvHostFecMode); READ_INT(AdvHostCaptureMode); READ_BOOL(HostAllowVirtualKeyboard);
        READ_BOOL(ShowSameAccountDevicesInSidebar); READ_BOOL(ShowLocalDeviceInSidebar); READ_STRING(Language);
        READ_INT(ParallelFileTransfers); READ_INT(StunPortOverride);
        // Keep the legacy camelCase record shape and UTC ISO-8601 timestamps so old settings.json files remain readable.
        // ISO-8601 时间戳保留原始 UTC 时刻；读入时把带偏移的时间统一转换为 UTC。
        ReadRecentSessions(json, settings);
        if (json.HasKey(L"signalingServerOverride")) settings.SignalingServerOverride = std::wstring(ReadString(json, L"signalingServerOverride"));
        if (json.HasKey(L"lastAnnouncedUpdateVersion"))
        {
            const auto value = json.GetNamedValue(L"lastAnnouncedUpdateVersion");
            if (value.ValueType() == JsonValueType::String) settings.LastAnnouncedUpdateVersion = std::wstring(value.GetString());
        }
        if (json.HasKey(L"dismissedAnnouncementIds") && json.GetNamedValue(L"dismissedAnnouncementIds").ValueType() == JsonValueType::Array)
        {
            for (auto const& value : json.GetNamedArray(L"dismissedAnnouncementIds"))
                if (value.ValueType() == JsonValueType::String) settings.DismissedAnnouncementIds.emplace_back(value.GetString());
        }
        if (json.HasKey(L"portMappingRules") && json.GetNamedValue(L"portMappingRules").ValueType() == JsonValueType::Array)
        {
            for (auto const& value : json.GetNamedArray(L"portMappingRules"))
            {
                if (value.ValueType() != JsonValueType::Object) continue;
                const auto item = value.GetObject();
                PortMappingRule rule;
                rule.DeviceId = std::wstring(ReadString(item, L"deviceId"));
                rule.Name = std::wstring(ReadString(item, L"name"));
                rule.TargetAddress = std::wstring(ReadString(item, L"targetAddress"));
                rule.LocalPort = ReadInteger(item, L"localPort", 0);
                rule.TargetPort = ReadInteger(item, L"targetPort", 0);
                const auto id = ReadString(item, L"id");
                GUID parsed{};
                if (!id.empty() && SUCCEEDED(CLSIDFromString(id.c_str(), &parsed))) std::memcpy(&rule.Id, &parsed, sizeof(parsed));
                settings.PortMappingRules.push_back(std::move(rule));
            }
        }
        if (json.HasKey(L"hiddenSidebarDeviceIds") && json.GetNamedValue(L"hiddenSidebarDeviceIds").ValueType() == JsonValueType::Array)
        {
            for (auto const& value : json.GetNamedArray(L"hiddenSidebarDeviceIds"))
                if (value.ValueType() == JsonValueType::String) settings.HiddenSidebarDeviceIds.emplace(value.GetString());
        }
        if (json.HasKey(L"remoteSessionProfiles") && json.GetNamedValue(L"remoteSessionProfiles").ValueType() == JsonValueType::Object)
        {
            const auto profiles = json.GetNamedObject(L"remoteSessionProfiles");
            for (auto const& pair : profiles)
            {
                if (pair.Value().ValueType() != JsonValueType::Object) continue;
                const auto item = pair.Value().GetObject();
                RemoteSessionProfile profile;
                profile.TargetWidth = ReadInteger(item, L"targetWidth", profile.TargetWidth);
                profile.TargetHeight = ReadInteger(item, L"targetHeight", profile.TargetHeight);
                profile.ScalePercent = ReadInteger(item, L"scalePercent", profile.ScalePercent);
                profile.Fps = ReadInteger(item, L"fps", profile.Fps);
                profile.AutoAdjustBitrate = ReadBoolean(item, L"autoAdjustBitrate", profile.AutoAdjustBitrate);
                profile.BitrateKbps = ReadInteger(item, L"bitrateKbps", profile.BitrateKbps);
                profile.EnableHdr = ReadBoolean(item, L"enableHdr", profile.EnableHdr);
                profile.EnableYuv444 = ReadBoolean(item, L"enableYuv444", profile.EnableYuv444);
                profile.EnableVsync = ReadBoolean(item, L"enableVsync", profile.EnableVsync);
                profile.KeyboardMapping = ReadEnum(item, L"keyboardMapping", profile.KeyboardMapping,
                    {{L"Physical", RemoteKeyboardMapping::Physical}, {L"Layout", RemoteKeyboardMapping::Layout}});
                profile.PreferVirtualKeyboard = ReadBoolean(item, L"preferVirtualKeyboard", profile.PreferVirtualKeyboard);
                profile.VirtualSpeaker = ReadBoolean(item, L"virtualSpeaker", profile.VirtualSpeaker);
                profile.VirtualMic = ReadBoolean(item, L"virtualMic", profile.VirtualMic);
                profile.LocalMicDeviceId = std::wstring(ReadString(item, L"localMicDeviceId"));
                profile.SharedClipboard = ReadBoolean(item, L"sharedClipboard", profile.SharedClipboard);
                profile.FileTransfer = ReadBoolean(item, L"fileTransfer", profile.FileTransfer);
                profile.DisplayIndex = ReadInteger(item, L"displayIndex", profile.DisplayIndex);
                profile.PrivacyScreen = ReadBoolean(item, L"privacyScreen", profile.PrivacyScreen);
                profile.IsMaximized = ReadBoolean(item, L"isMaximized", profile.IsMaximized);
                if (item.HasKey(L"mouseMode") && item.GetNamedValue(L"mouseMode").ValueType() == JsonValueType::String)
                    profile.MouseMode = ReadEnum(item, L"mouseMode", RemoteMouseMode::SmartMode,
                        {{L"ControllerMouse", RemoteMouseMode::ControllerMouse}, {L"VirtualMouse", RemoteMouseMode::VirtualMouse},
                         {L"SmartMode", RemoteMouseMode::SmartMode}});
                settings.RemoteSessionProfiles.emplace(std::wstring(pair.Key()), std::move(profile));
            }
        }
        if (json.HasKey(L"remoteSessionWindowSizes") && json.GetNamedValue(L"remoteSessionWindowSizes").ValueType() == JsonValueType::Object)
        {
            const auto sizes = json.GetNamedObject(L"remoteSessionWindowSizes");
            for (auto const& pair : sizes)
            {
                if (pair.Value().ValueType() != JsonValueType::Object) continue;
                const auto item = pair.Value().GetObject();
                RemoteSessionWindowSize value;
                value.Width = ReadInteger(item, L"width", value.Width);
                value.Height = ReadInteger(item, L"height", value.Height);
                value.IsMaximized = ReadBoolean(item, L"isMaximized", value.IsMaximized);
                settings.RemoteSessionWindowSizes.emplace(std::wstring(pair.Key()), value);
            }
        }
        if (json.HasKey(L"remoteSessionOsdLayouts") && json.GetNamedValue(L"remoteSessionOsdLayouts").ValueType() == JsonValueType::Object)
        {
            const JsonObject layouts = json.GetNamedObject(L"remoteSessionOsdLayouts");
            for (const auto& pair : layouts)
            {
                if (pair.Value().ValueType() != JsonValueType::Object) continue;
                const std::wstring id = NormalizeOsdDeviceId(pair.Key());
                if (id.empty()) continue;
                const JsonObject item = pair.Value().GetObject();
                const RemoteOsdLayout layout{ReadOsdPosition(item, L"performance"), ReadOsdPosition(item, L"network")};
                if (layout.Performance || layout.Network) settings.RemoteSessionOsdLayouts.emplace(id, layout);
            }
        }
        settings.ConnectionMode = ReadEnum(json, L"connectionMode", settings.ConnectionMode,
            {{L"Auto", RemoteConnectionMode::Auto}, {L"PunchOnly", RemoteConnectionMode::PunchOnly},
             {L"DirectOnly", RemoteConnectionMode::DirectOnly}, {L"RelayOnly", RemoteConnectionMode::RelayOnly}});
        settings.DisplayMode = ReadEnum(json, L"displayMode", settings.DisplayMode,
            {{L"Fit", RemoteDisplayMode::Fit}, {L"Stretch", RemoteDisplayMode::Stretch}, {L"Original", RemoteDisplayMode::Original},
             {L"Fill", RemoteDisplayMode::Fill}, {L"Expand", RemoteDisplayMode::Expand}, {L"Tile", RemoteDisplayMode::Tile}});
        settings.HostCodec = ReadEnum(json, L"hostCodec", settings.HostCodec,
            {{L"Auto", VideoCodecPreference::Auto}, {L"H264", VideoCodecPreference::H264}, {L"Hevc", VideoCodecPreference::Hevc}, {L"Av1", VideoCodecPreference::Av1}});
        settings.HostEncoderMode = ReadEnum(json, L"hostEncoderMode", settings.HostEncoderMode,
            {{L"Auto", HardwarePreference::Auto}, {L"ForceHardware", HardwarePreference::ForceHardware}, {L"ForceSoftware", HardwarePreference::ForceSoftware}});
        settings.WindowMode = ReadEnum(json, L"windowMode", settings.WindowMode,
            {{L"Fullscreen", StreamWindowMode::Fullscreen}, {L"BorderlessWindowed", StreamWindowMode::BorderlessWindowed}, {L"Windowed", StreamWindowMode::Windowed}});
        settings.VideoCodec = ReadEnum(json, L"videoCodec", settings.VideoCodec,
            {{L"Auto", VideoCodecPreference::Auto}, {L"H264", VideoCodecPreference::H264}, {L"Hevc", VideoCodecPreference::Hevc}, {L"Av1", VideoCodecPreference::Av1}});
        settings.VideoDecoderMode = ReadEnum(json, L"videoDecoderMode", settings.VideoDecoderMode,
            {{L"Auto", HardwarePreference::Auto}, {L"ForceHardware", HardwarePreference::ForceHardware}, {L"ForceSoftware", HardwarePreference::ForceSoftware}});
        settings.OsdDetailLevel = ReadEnum(json, L"osdDetailLevel", settings.OsdDetailLevel,
            {{L"Compact", OsdDetailLevel::Compact}, {L"Standard", OsdDetailLevel::Standard}, {L"Detailed", OsdDetailLevel::Detailed}});
        settings.NetworkOverlaySize = ReadEnum(json, L"networkOsdSize", settings.NetworkOverlaySize,
            {{L"Small", NetworkOsdSize::Small}, {L"Medium", NetworkOsdSize::Medium}, {L"Large", NetworkOsdSize::Large}});
        settings.AudioChannels = ReadEnum(json, L"audioChannels", settings.AudioChannels,
            {{L"Stereo", AudioChannelConfig::Stereo}, {L"Surround51", AudioChannelConfig::Surround51}, {L"Surround71", AudioChannelConfig::Surround71}});
        settings.PreferredMouseMode = ReadEnum(json, L"preferredMouseMode", settings.PreferredMouseMode,
            {{L"ControllerMouse", RemoteMouseMode::ControllerMouse}, {L"VirtualMouse", RemoteMouseMode::VirtualMouse}, {L"SmartMode", RemoteMouseMode::SmartMode}});
        settings.CaptureSysKeys = ReadEnum(json, L"captureSysKeys", settings.CaptureSysKeys,
            {{L"Off", CaptureSysKeysMode::Off}, {L"FullscreenOnly", CaptureSysKeysMode::FullscreenOnly}, {L"Always", CaptureSysKeysMode::Always}});
        settings.UiDisplayMode = ReadEnum(json, L"uiDisplayMode", settings.UiDisplayMode,
            {{L"Windowed", UiWindowDisplayMode::Windowed}, {L"Maximized", UiWindowDisplayMode::Maximized}, {L"Fullscreen", UiWindowDisplayMode::Fullscreen}});
        settings.UiTheme = ReadEnum(json, L"uiTheme", settings.UiTheme,
            {{L"Light", AppThemePreference::Light}, {L"Dark", AppThemePreference::Dark}, {L"System", AppThemePreference::System}});
        settings.UseBackgroundAccent = ReadBoolean(json, L"useBackgroundAccent", true);
        if (json && json.HasKey(L"themeAccentArgb") &&
            json.GetNamedValue(L"themeAccentArgb").ValueType() == winrt::Windows::Data::Json::JsonValueType::Number)
        {
            const long long accent = ReadInteger(json, L"themeAccentArgb", 0);
            if (accent >= 0 && accent <= 0xffffffffLL) settings.ThemeAccentArgb = static_cast<std::uint32_t>(accent);
        }
        // Accept the snake_case names used by the earlier appearance helper while writing only the
        // canonical Osmium settings.json keys. This keeps migrated values without retaining a second store.
        const auto backgroundType = ReadInteger(json, L"uiBackgroundType",
            ReadInteger(json, L"background_type", static_cast<std::int32_t>(settings.BackgroundType)));
        settings.BackgroundType = static_cast<UiBackgroundType>(std::clamp<long long>(backgroundType, 0LL, 4LL));
        const auto micaType = ReadInteger(json, L"uiMicaType",
            ReadInteger(json, L"mica_type", static_cast<std::int32_t>(settings.MicaType)));
        settings.MicaType = static_cast<UiMicaKind>(std::clamp<long long>(micaType, 0LL, 1LL));
        const auto acrylicType = ReadInteger(json, L"uiAcrylicType",
            ReadInteger(json, L"acrylic_type", static_cast<std::int32_t>(settings.AcrylicType)));
        settings.AcrylicType = static_cast<UiAcrylicKind>(std::clamp<long long>(acrylicType, 0LL, 2LL));
        settings.BackdropUseFallback = ReadBoolean(json, L"uiBackdropUseFallback",
            ReadBoolean(json, L"backdrop_use_fallback", settings.BackdropUseFallback));
        const auto fallbackColor = ReadInteger(json, L"uiBackdropFallbackColor",
            ReadInteger(json, L"backdrop_fallback_color", static_cast<long long>(settings.BackdropFallbackColor)));
        settings.BackdropFallbackColor = static_cast<std::uint32_t>(std::clamp(fallbackColor, 0LL, 0xFFFFFFFFLL));
        const auto tintColor = ReadInteger(json, L"uiBackdropTintColor",
            ReadInteger(json, L"backdrop_tint_color", static_cast<long long>(settings.BackdropTintColor)));
        settings.BackdropTintColor = static_cast<std::uint32_t>(std::clamp(tintColor, 0LL, 0xFFFFFFFFLL));
        settings.BackdropLuminosityOpacity = std::clamp(ReadReal(json, L"uiBackdropLuminosityOpacity",
            ReadReal(json, L"backdrop_luminosity_opacity", settings.BackdropLuminosityOpacity)), 0.0, 1.0);
        settings.BackdropTintOpacity = std::clamp(ReadReal(json, L"uiBackdropTintOpacity",
            ReadReal(json, L"backdrop_tint_opacity", settings.BackdropTintOpacity)), 0.0, 1.0);
        settings.BackdropEnableWhenInactive = ReadBoolean(json, L"uiBackdropEnableWhenInactive",
            ReadBoolean(json, L"backdrop_enable_when_inactive", settings.BackdropEnableWhenInactive));
        settings.ApplyBackgroundToSecondaryWindows = ReadBoolean(json, L"applyBackgroundToSecondaryWindows",
            ReadBoolean(json, L"apply_background_to_secondary_windows", settings.ApplyBackgroundToSecondaryWindows));
        settings.FileTransferDirection = ReadEnum(json, L"fileTransferDirection", settings.FileTransferDirection,
            {{L"Bidirectional", FileTransferDirection::Bidirectional}, {L"ControllerToHostOnly", FileTransferDirection::ControllerToHostOnly},
             {L"HostToControllerOnly", FileTransferDirection::HostToControllerOnly}});
        if (ReadBoolean(json, L"relayOnly") && !json.HasKey(L"connectionMode")) settings.ConnectionMode = RemoteConnectionMode::RelayOnly;
        if (settings.SettingsSchemaVersion < 2)
        {
            if (settings.TargetWidth == 1920 && settings.TargetHeight == 1080) settings.TargetWidth = settings.TargetHeight = 0;
            settings.SettingsSchemaVersion = 2;
        }
        if (settings.SettingsSchemaVersion < 3) { settings.HostAllowPrivacyScreen = true; settings.SettingsSchemaVersion = 3; }
#undef READ_BOOL
#undef READ_INT
#undef READ_STRING
#undef WIDEN
#undef WIDEN_IMPL
        return settings;
    }

    void SettingsService::SaveSettings(OsmiumSettings const& settings) const
    {
        // HUD detail and network overlay preferences are saved by the window.
        // Preserve those values when the settings page saves an older snapshot.
        using namespace winrt::Windows::Data::Json;
        auto json = Parse(ReadFile(dataDirectory_ / L"settings.json"));
        if (!json) json = JsonObject{};
#define WIDEN_IMPL(value) L##value
#define WIDEN(value) WIDEN_IMPL(value)
#define WRITE_BOOL(name) json.Insert(JsonFieldKey(WIDEN(#name)), JsonValue::CreateBooleanValue(settings.name))
#define WRITE_INT(name) WriteNumber(json, JsonFieldKey(WIDEN(#name)), settings.name)
#define WRITE_STRING(name) json.Insert(JsonFieldKey(WIDEN(#name)), JsonValue::CreateStringValue(settings.name))
        WRITE_BOOL(ConservativeNatPunch); WRITE_BOOL(BypassLocalProxy); WRITE_BOOL(EnableEncryption); WRITE_BOOL(AutomaticRelayFallback); WRITE_BOOL(ShowLaunchAnimation);
        WRITE_INT(BossKeyModifiers); WRITE_INT(BossKeyVirtualKey);
        WRITE_BOOL(AllowRemoteControl); WRITE_BOOL(AllowLanRemoteControl); WRITE_INT(LanListenPort);
        WRITE_BOOL(RequireApprovalDialog); WRITE_BOOL(FullscreenBarOnLeft);
        WRITE_INT(ClientOutputVolume); WRITE_INT(HostDisplayIndex); WRITE_INT(HostMaxWidth); WRITE_INT(HostMaxHeight);
        json.Insert(L"hostDisplayBehavior", JsonValue::CreateStringValue(WriteEnum(settings.HostDisplayBehaviorMode,
            {{L"Unchanged", HostDisplayBehavior::Unchanged}, {L"Extend", HostDisplayBehavior::Extend},
             {L"Primary", HostDisplayBehavior::Primary}, {L"Only", HostDisplayBehavior::Only}, {L"Mirrored", HostDisplayBehavior::Mirrored}})));
        WRITE_BOOL(HostLimitVideoRates); WRITE_BOOL(HostFixedFrameRate); WRITE_INT(HostMaxFps); WRITE_INT(HostMaxBitrateKbps);
        WRITE_BOOL(HostCaptureAudio); WRITE_BOOL(HostAllowInputControl); WRITE_BOOL(HostCaptureCursor); WRITE_BOOL(HostWakeDisplayOnConnect);
        WRITE_BOOL(HostAllowPrivacyScreen); WRITE_BOOL(HostDisableEnergySaverDuringSession); WRITE_BOOL(HostUsePrivacyWallpaper); WRITE_BOOL(HostAllowRemoteDriverMgmt);
        WRITE_BOOL(HostRequireDriverConfirm); WRITE_INT(SettingsSchemaVersion); WRITE_INT(TargetWidth); WRITE_INT(TargetHeight);
        WRITE_INT(Fps); WRITE_INT(BitrateKbps); WRITE_BOOL(UnlockBitrate); WRITE_BOOL(AutoAdjustBitrate); WRITE_INT(PacketSize);
        WRITE_STRING(PreferredEncoderGpuId); WRITE_STRING(PreferredEncoderGpuName);
        WRITE_STRING(PreferredDecoderGpuId); WRITE_STRING(PreferredDecoderGpuName);
        WRITE_BOOL(EnableVsync); WRITE_BOOL(EnableFramePacing); WRITE_BOOL(EnableHdr); WRITE_BOOL(EnableYuv444);
        WRITE_BOOL(ShowPerformanceOverlay); WRITE_BOOL(OsdPositionLocked); WRITE_INT(ClientScalePercent); WRITE_BOOL(ShowConnectionWarnings);
        WRITE_BOOL(ShowConfigurationWarnings); WRITE_BOOL(MuteHostSpeakers); WRITE_BOOL(MuteOnFocusLoss);
        WRITE_STRING(PreferredLocalMicDeviceId); WRITE_BOOL(AbsoluteMouseMode); WRITE_BOOL(AbsoluteTouchMode);
        WRITE_BOOL(SwapMouseButtons); WRITE_BOOL(ReverseScrollDirection); WRITE_BOOL(MultiController);
        WRITE_BOOL(SwapFaceButtons); WRITE_BOOL(GamepadMouse); WRITE_BOOL(BackgroundGamepad); WRITE_BOOL(KeepAwake);
        WRITE_BOOL(CloseToTray); WRITE_BOOL(HideToTrayOnMinimize); WRITE_BOOL(ConfirmRemoteWindowClose); WRITE_BOOL(HostNotifyOnConnect);
        WRITE_BOOL(HostFlashTaskbarOnConnect); WRITE_BOOL(HostLockWindowDuringRemote); WRITE_BOOL(HostLockScreenAfterSession);
        WRITE_BOOL(HostPopupWindowOnConnect); WRITE_BOOL(HostPopupWindowOnlyNonSameAccount);
        WRITE_BOOL(StandaloneFileTransferEnabled); WRITE_BOOL(StandaloneFileTransferExplicitlyEnabled);
        WRITE_BOOL(HostAllowFileTransfer); WRITE_BOOL(HostAllowRemotePower); WRITE_BOOL(HostAllowQuickLaunch);
        WRITE_BOOL(EnableSharedClipboard); WRITE_BOOL(SharedClipboardSyncImages); WRITE_INT(SharedClipboardMaxSizeMb);
        WRITE_BOOL(EnableFileTransfer); WRITE_INT(FileTransferMaxSizeMb); WRITE_BOOL(AdvancedSettingsUnlocked);
        WRITE_INT(AdvStunProbeTimeoutMs); WRITE_INT(AdvP2pPunchTimeoutMs); WRITE_INT(AdvP2pMaxAttempts);
        WRITE_INT(AdvKcpMode); WRITE_INT(AdvKcpIntervalMs); WRITE_INT(AdvKcpMinRtoMs); WRITE_INT(AdvKcpWndSize);
        WRITE_BOOL(AdvRelayAutoUpgradeP2p); WRITE_INT(AdvRelayUpgradeInitialDelaySec); WRITE_INT(AdvRelayUpgradeIntervalSec);
        WRITE_INT(AdvRelayMaxVideoQueueKb); WRITE_INT(AdvRelaySendWindowMaxKb); WRITE_INT(AdvRelayConnectTimeoutMs);
        WRITE_INT(AdvRelaySilenceTimeoutMs); WRITE_INT(AdvRelayMaxBitrateKbps); WRITE_INT(AdvSwapChainBufferCount);
        WRITE_INT(AdvPresentSyncMode); WRITE_INT(AdvSwDecodeThreads); WRITE_BOOL(AdvHostGpuZeroCopyEncode);
        WRITE_INT(AdvHostFecMode); WRITE_INT(AdvHostCaptureMode); WRITE_BOOL(HostAllowVirtualKeyboard);
        WRITE_BOOL(ShowSameAccountDevicesInSidebar); WRITE_BOOL(ShowLocalDeviceInSidebar);
        WRITE_INT(ParallelFileTransfers); WRITE_INT(StunPortOverride);
        WRITE_STRING(Language);
        JsonArray recentSessions;
        for (auto const& session : settings.RecentSessions)
        {
            JsonObject item;
            item.Insert(L"deviceId", JsonValue::CreateStringValue(session.DeviceId));
            item.Insert(L"alias", JsonValue::CreateStringValue(session.Alias));
            item.Insert(L"remark", session.Remark ? JsonValue::CreateStringValue(*session.Remark) : JsonValue::CreateNullValue());
            item.Insert(L"lastConnectedAt", JsonValue::CreateStringValue(FormatRecentSessionTimestamp(session.LastConnectedAt)));
            item.Insert(L"formattedId", JsonValue::CreateStringValue(session.FormattedId()));
            item.Insert(L"displayName", JsonValue::CreateStringValue(session.DisplayName()));
            recentSessions.Append(item);
        }
        json.Insert(L"recentSessions", recentSessions);
        json.Insert(L"signalingServerOverride", JsonValue::CreateStringValue(settings.SignalingServerOverride));
        if (settings.LastAnnouncedUpdateVersion) json.Insert(L"lastAnnouncedUpdateVersion", JsonValue::CreateStringValue(*settings.LastAnnouncedUpdateVersion));
        JsonArray dismissed;
        for (auto const& id : settings.DismissedAnnouncementIds) dismissed.Append(JsonValue::CreateStringValue(id));
        json.Insert(L"dismissedAnnouncementIds", dismissed);
        JsonArray rules;
        for (auto const& rule : settings.PortMappingRules)
        {
            JsonObject item;
            item.Insert(L"id", JsonValue::CreateStringValue(GuidString(rule.Id)));
            item.Insert(L"deviceId", JsonValue::CreateStringValue(rule.DeviceId));
            item.Insert(L"name", JsonValue::CreateStringValue(rule.Name));
            item.Insert(L"localPort", JsonValue::CreateNumberValue(rule.LocalPort));
            item.Insert(L"targetAddress", JsonValue::CreateStringValue(rule.TargetAddress));
            item.Insert(L"targetPort", JsonValue::CreateNumberValue(rule.TargetPort));
            rules.Append(item);
        }
        json.Insert(L"portMappingRules", rules);
        JsonArray hiddenDevices;
        for (auto const& id : settings.HiddenSidebarDeviceIds) hiddenDevices.Append(JsonValue::CreateStringValue(id));
        json.Insert(L"hiddenSidebarDeviceIds", hiddenDevices);
        JsonObject profiles;
        for (auto const& [deviceId, profile] : settings.RemoteSessionProfiles)
        {
            JsonObject item;
            WriteNumber(item, L"targetWidth", profile.TargetWidth); WriteNumber(item, L"targetHeight", profile.TargetHeight);
            WriteNumber(item, L"scalePercent", profile.ScalePercent); WriteNumber(item, L"fps", profile.Fps);
            item.Insert(L"autoAdjustBitrate", JsonValue::CreateBooleanValue(profile.AutoAdjustBitrate));
            WriteNumber(item, L"bitrateKbps", profile.BitrateKbps);
            item.Insert(L"enableHdr", JsonValue::CreateBooleanValue(profile.EnableHdr));
            item.Insert(L"enableYuv444", JsonValue::CreateBooleanValue(profile.EnableYuv444));
            item.Insert(L"enableVsync", JsonValue::CreateBooleanValue(profile.EnableVsync));
            item.Insert(L"keyboardMapping", JsonValue::CreateStringValue(profile.KeyboardMapping == RemoteKeyboardMapping::Layout ? L"Layout" : L"Physical"));
            item.Insert(L"preferVirtualKeyboard", JsonValue::CreateBooleanValue(profile.PreferVirtualKeyboard));
            item.Insert(L"virtualSpeaker", JsonValue::CreateBooleanValue(profile.VirtualSpeaker));
            item.Insert(L"virtualMic", JsonValue::CreateBooleanValue(profile.VirtualMic));
            item.Insert(L"localMicDeviceId", JsonValue::CreateStringValue(profile.LocalMicDeviceId));
            item.Insert(L"sharedClipboard", JsonValue::CreateBooleanValue(profile.SharedClipboard));
            item.Insert(L"fileTransfer", JsonValue::CreateBooleanValue(profile.FileTransfer));
            WriteNumber(item, L"displayIndex", profile.DisplayIndex);
            item.Insert(L"privacyScreen", JsonValue::CreateBooleanValue(profile.PrivacyScreen));
            item.Insert(L"isMaximized", JsonValue::CreateBooleanValue(profile.IsMaximized));
            if (profile.MouseMode)
            {
                const wchar_t* value = *profile.MouseMode == RemoteMouseMode::ControllerMouse ? L"ControllerMouse" :
                    *profile.MouseMode == RemoteMouseMode::VirtualMouse ? L"VirtualMouse" : L"SmartMode";
                item.Insert(L"mouseMode", JsonValue::CreateStringValue(value));
            }
            else item.Insert(L"mouseMode", JsonValue::CreateNullValue());
            profiles.Insert(deviceId, item);
        }
        json.Insert(L"remoteSessionProfiles", profiles);
        JsonObject windowSizes;
        for (auto const& [deviceId, size] : settings.RemoteSessionWindowSizes)
        {
            JsonObject item;
            WriteNumber(item, L"width", size.Width); WriteNumber(item, L"height", size.Height);
            item.Insert(L"isMaximized", JsonValue::CreateBooleanValue(size.IsMaximized));
            windowSizes.Insert(deviceId, item);
        }
        json.Insert(L"remoteSessionWindowSizes", windowSizes);
        JsonObject osdLayouts;
        for (const auto& [id, layout] : settings.RemoteSessionOsdLayouts) osdLayouts.Insert(id, WriteOsdLayout(layout));
        json.Insert(L"remoteSessionOsdLayouts", osdLayouts);
        json.Insert(L"connectionMode", JsonValue::CreateStringValue(WriteEnum(settings.ConnectionMode,
            {{L"Auto", RemoteConnectionMode::Auto}, {L"PunchOnly", RemoteConnectionMode::PunchOnly}, {L"DirectOnly", RemoteConnectionMode::DirectOnly}, {L"RelayOnly", RemoteConnectionMode::RelayOnly}})));
        json.Insert(L"relayOnly", JsonValue::CreateBooleanValue(settings.RelayOnly()));
        json.Insert(L"displayMode", JsonValue::CreateStringValue(WriteEnum(settings.DisplayMode,
            {{L"Fit", RemoteDisplayMode::Fit}, {L"Stretch", RemoteDisplayMode::Stretch}, {L"Original", RemoteDisplayMode::Original}, {L"Fill", RemoteDisplayMode::Fill}, {L"Expand", RemoteDisplayMode::Expand}, {L"Tile", RemoteDisplayMode::Tile}})));
        json.Insert(L"hostCodec", JsonValue::CreateStringValue(WriteEnum(settings.HostCodec,
            {{L"Auto", VideoCodecPreference::Auto}, {L"H264", VideoCodecPreference::H264}, {L"Hevc", VideoCodecPreference::Hevc}, {L"Av1", VideoCodecPreference::Av1}})));
        json.Insert(L"hostEncoderMode", JsonValue::CreateStringValue(WriteEnum(settings.HostEncoderMode,
            {{L"Auto", HardwarePreference::Auto}, {L"ForceHardware", HardwarePreference::ForceHardware}, {L"ForceSoftware", HardwarePreference::ForceSoftware}})));
        json.Insert(L"windowMode", JsonValue::CreateStringValue(WriteEnum(settings.WindowMode,
            {{L"Fullscreen", StreamWindowMode::Fullscreen}, {L"BorderlessWindowed", StreamWindowMode::BorderlessWindowed}, {L"Windowed", StreamWindowMode::Windowed}})));
        json.Insert(L"videoCodec", JsonValue::CreateStringValue(WriteEnum(settings.VideoCodec,
            {{L"Auto", VideoCodecPreference::Auto}, {L"H264", VideoCodecPreference::H264}, {L"Hevc", VideoCodecPreference::Hevc}, {L"Av1", VideoCodecPreference::Av1}})));
        json.Insert(L"videoDecoderMode", JsonValue::CreateStringValue(WriteEnum(settings.VideoDecoderMode,
            {{L"Auto", HardwarePreference::Auto}, {L"ForceHardware", HardwarePreference::ForceHardware}, {L"ForceSoftware", HardwarePreference::ForceSoftware}})));
        json.Insert(L"audioChannels", JsonValue::CreateStringValue(WriteEnum(settings.AudioChannels,
            {{L"Stereo", AudioChannelConfig::Stereo}, {L"Surround51", AudioChannelConfig::Surround51}, {L"Surround71", AudioChannelConfig::Surround71}})));
        json.Insert(L"preferredMouseMode", JsonValue::CreateStringValue(WriteEnum(settings.PreferredMouseMode,
            {{L"ControllerMouse", RemoteMouseMode::ControllerMouse}, {L"VirtualMouse", RemoteMouseMode::VirtualMouse}, {L"SmartMode", RemoteMouseMode::SmartMode}})));
        json.Insert(L"captureSysKeys", JsonValue::CreateStringValue(WriteEnum(settings.CaptureSysKeys,
            {{L"Off", CaptureSysKeysMode::Off}, {L"FullscreenOnly", CaptureSysKeysMode::FullscreenOnly}, {L"Always", CaptureSysKeysMode::Always}})));
        json.Insert(L"uiDisplayMode", JsonValue::CreateStringValue(WriteEnum(settings.UiDisplayMode,
            {{L"Windowed", UiWindowDisplayMode::Windowed}, {L"Maximized", UiWindowDisplayMode::Maximized}, {L"Fullscreen", UiWindowDisplayMode::Fullscreen}})));
        json.Insert(L"uiTheme", JsonValue::CreateStringValue(WriteEnum(settings.UiTheme,
            {{L"Light", AppThemePreference::Light}, {L"Dark", AppThemePreference::Dark}, {L"System", AppThemePreference::System}})));
        json.Insert(L"uiBackgroundType", JsonValue::CreateNumberValue(static_cast<std::int32_t>(settings.BackgroundType)));
        json.Insert(L"uiMicaType", JsonValue::CreateNumberValue(static_cast<std::int32_t>(settings.MicaType)));
        json.Insert(L"uiAcrylicType", JsonValue::CreateNumberValue(static_cast<std::int32_t>(settings.AcrylicType)));
        json.Insert(L"uiBackdropUseFallback", JsonValue::CreateBooleanValue(settings.BackdropUseFallback));
        json.Insert(L"useBackgroundAccent", JsonValue::CreateBooleanValue(settings.UseBackgroundAccent));
        json.Insert(L"themeAccentArgb", settings.ThemeAccentArgb
            ? JsonValue::CreateNumberValue(static_cast<double>(*settings.ThemeAccentArgb)) : JsonValue::CreateNullValue());
        json.Insert(L"uiBackdropFallbackColor", JsonValue::CreateNumberValue(static_cast<double>(settings.BackdropFallbackColor)));
        json.Insert(L"uiBackdropTintColor", JsonValue::CreateNumberValue(static_cast<double>(settings.BackdropTintColor)));
        json.Insert(L"uiBackdropLuminosityOpacity", JsonValue::CreateNumberValue(settings.BackdropLuminosityOpacity));
        json.Insert(L"uiBackdropTintOpacity", JsonValue::CreateNumberValue(settings.BackdropTintOpacity));
        json.Insert(L"uiBackdropEnableWhenInactive", JsonValue::CreateBooleanValue(settings.BackdropEnableWhenInactive));
        json.Insert(L"applyBackgroundToSecondaryWindows", JsonValue::CreateBooleanValue(settings.ApplyBackgroundToSecondaryWindows));
        json.Insert(L"fileTransferDirection", JsonValue::CreateStringValue(WriteEnum(settings.FileTransferDirection,
            {{L"Bidirectional", FileTransferDirection::Bidirectional}, {L"ControllerToHostOnly", FileTransferDirection::ControllerToHostOnly}, {L"HostToControllerOnly", FileTransferDirection::HostToControllerOnly}})));
#undef WRITE_BOOL
#undef WRITE_INT
#undef WRITE_STRING
#undef WIDEN
#undef WIDEN_IMPL
        WriteFileAtomically(dataDirectory_ / L"settings.json", Serialize(json));
        if (!serviceHostMode_) SyncProfileFileToService(dataDirectory_ / L"settings.json", L"settings.json");
    }

    void SettingsService::SaveNetworkOsd(bool enabled, NetworkOsdSize size) const
    {
        using namespace winrt::Windows::Data::Json;
        const auto path = dataDirectory_ / L"settings.json";
        auto json = Parse(ReadFile(path));
        if (!json) json = JsonObject{};
        json.Insert(L"showNetworkOsd", JsonValue::CreateBooleanValue(enabled));
        json.Insert(L"networkOsdSize", JsonValue::CreateStringValue(WriteEnum(size,
            {{L"Small", NetworkOsdSize::Small}, {L"Medium", NetworkOsdSize::Medium}, {L"Large", NetworkOsdSize::Large}})));
        WriteFileAtomically(path, Serialize(json));
    }

    void SettingsService::SaveOsdDetailLevel(OsdDetailLevel level) const
    {
        using namespace winrt::Windows::Data::Json;
        const auto path = dataDirectory_ / L"settings.json";
        auto json = Parse(ReadFile(path));
        if (!json) json = JsonObject{};
        json.Insert(L"osdDetailLevel", JsonValue::CreateStringValue(WriteEnum(level,
            {{L"Compact", OsdDetailLevel::Compact}, {L"Standard", OsdDetailLevel::Standard}, {L"Detailed", OsdDetailLevel::Detailed}})));
        WriteFileAtomically(path, Serialize(json));
    }

    void SettingsService::SaveDismissedAnnouncements(std::span<const std::wstring> ids) const
    {
        using namespace winrt::Windows::Data::Json;
        const auto path = dataDirectory_ / L"settings.json";
        auto json = Parse(ReadFile(path));
        if (!json) json = JsonObject{};
        JsonArray dismissed;
        for (const std::wstring& id : ids) dismissed.Append(JsonValue::CreateStringValue(id));
        json.Insert(L"dismissedAnnouncementIds", dismissed);
        WriteFileAtomically(path, Serialize(json));
    }

    void SettingsService::SaveOsdPositionLocked(bool locked) const
    {
        using namespace winrt::Windows::Data::Json;
        const auto path = dataDirectory_ / L"settings.json";
        auto json = Parse(ReadFile(path));
        if (!json) json = JsonObject{};
        json.Insert(L"osdPositionLocked", JsonValue::CreateBooleanValue(locked));
        WriteFileAtomically(path, Serialize(json));
    }

    void SettingsService::SaveSessionOsdLayout(std::wstring_view deviceId, RemoteOsdLayout const& layout) const
    {
        using namespace winrt::Windows::Data::Json;
        const std::wstring id = NormalizeOsdDeviceId(deviceId);
        if (id.empty()) return;
        const auto path = dataDirectory_ / L"settings.json";
        auto json = Parse(ReadFile(path));
        if (!json) json = JsonObject{};
        JsonObject layouts = json.HasKey(L"remoteSessionOsdLayouts") &&
            json.GetNamedValue(L"remoteSessionOsdLayouts").ValueType() == JsonValueType::Object
            ? json.GetNamedObject(L"remoteSessionOsdLayouts") : JsonObject{};
        if (layout.Performance || layout.Network) layouts.Insert(id, WriteOsdLayout(layout));
        else if (layouts.HasKey(id)) layouts.Remove(id);
        json.Insert(L"remoteSessionOsdLayouts", layouts);
        WriteFileAtomically(path, Serialize(json));
    }

    void SettingsService::SavePerformanceOverlay(bool enabled) const
    {
        using namespace winrt::Windows::Data::Json;
        const auto path = dataDirectory_ / L"settings.json";
        auto json = Parse(ReadFile(path));
        if (!json) json = JsonObject{};
        json.Insert(L"showPerformanceOverlay", JsonValue::CreateBooleanValue(enabled));
        WriteFileAtomically(path, Serialize(json));
    }

    void SettingsService::SaveLastAnnouncedUpdateVersion(std::wstring_view version) const
    {
        using namespace winrt::Windows::Data::Json;
        const auto path = dataDirectory_ / L"settings.json";
        auto json = Parse(ReadFile(path));
        if (!json) json = JsonObject{};
        json.Insert(L"lastAnnouncedUpdateVersion", JsonValue::CreateStringValue(version));
        WriteFileAtomically(path, Serialize(json));
    }

    std::optional<OsmiumVirtualDisplayPlacement> SettingsService::GetExtendedDisplayPlacement(std::wstring_view deviceId) const
    {
        const auto id = DeviceIdentity::NormalizeDeviceId(deviceId);
        if (id.empty()) return std::nullopt;
        std::lock_guard lock(extendedDisplayPlacementsMutex);
        const auto positions = Parse(ReadFile(dataDirectory_ / L"extended-display-positions.json"));
        if (!positions) return std::nullopt;
        const auto value = positions.GetNamedValue(winrt::hstring(id), nullptr);
        if (!value || value.ValueType() != winrt::Windows::Data::Json::JsonValueType::Object) return std::nullopt;
        const auto item = value.GetObject();
        const auto read = [&](winrt::hstring const& key) -> std::optional<int>
        {
            const auto field = item.GetNamedValue(key, nullptr);
            if (!field || field.ValueType() != winrt::Windows::Data::Json::JsonValueType::Number) return std::nullopt;
            const auto number = field.GetNumber();
            if (!std::isfinite(number) || std::trunc(number) != number ||
                number < std::numeric_limits<int>::min() || number > std::numeric_limits<int>::max()) return std::nullopt;
            return static_cast<int>(number);
        };
        const auto left = read(L"left"), top = read(L"top"), width = read(L"width"), height = read(L"height");
        if (!left || !top || !width || !height || *width <= 0 || *height <= 0) return std::nullopt;
        return OsmiumVirtualDisplayPlacement{*left, *top, *width, *height};
    }

    void SettingsService::SaveExtendedDisplayPlacement(std::wstring_view deviceId, OsmiumVirtualDisplayPlacement const& placement) const
    {
        const auto id = DeviceIdentity::NormalizeDeviceId(deviceId);
        if (id.empty() || placement.width <= 0 || placement.height <= 0) return;
        std::lock_guard lock(extendedDisplayPlacementsMutex);
        const auto path = dataDirectory_ / L"extended-display-positions.json";
        auto positions = Parse(ReadFile(path));
        if (!positions) positions = JsonObject{};
        const auto key = winrt::hstring(id);
        const auto previous = positions.GetNamedValue(key, nullptr);
        if (previous && previous.ValueType() == winrt::Windows::Data::Json::JsonValueType::Object)
        {
            const auto item = previous.GetObject();
            if (ReadInteger(item, L"left", std::numeric_limits<long long>::min()) == placement.left &&
                ReadInteger(item, L"top", std::numeric_limits<long long>::min()) == placement.top &&
                ReadInteger(item, L"width", 0) == placement.width && ReadInteger(item, L"height", 0) == placement.height) return;
        }
        JsonObject item;
        WriteNumber(item, L"left", placement.left);
        WriteNumber(item, L"top", placement.top);
        WriteNumber(item, L"width", placement.width);
        WriteNumber(item, L"height", placement.height);
        positions.Insert(key, item);
        WriteFileAtomically(path, Serialize(positions));
    }

    void SettingsService::SaveDeviceName(winrt::hstring const& deviceName) const
    {
        if (deviceName.empty() || deviceName.size() > 64) winrt::throw_hresult(E_INVALIDARG);
        auto identity = ReadEncryptedIdentity(IdentityFilePath());
        if (!identity) identity = Parse(ReadFile(dataDirectory_ / L"identity.json"));
        if (!identity) identity = JsonObject{};
        identity.Insert(L"deviceName", winrt::Windows::Data::Json::JsonValue::CreateStringValue(deviceName));
        SaveIdentity(identity, IdentityFilePath(), serviceHostMode_);
    }

    bool SettingsService::AdoptAssignedDeviceId(std::wstring_view deviceId, std::wstring_view deviceSecret) const
    {
        const auto normalized = DeviceIdentity::NormalizeDeviceId(deviceId);
        if (normalized.size() < 6 || normalized.size() > 12) return false;

        auto identity = ReadEncryptedIdentity(IdentityFilePath());
        if (!identity) identity = Parse(ReadFile(dataDirectory_ / L"identity.json"));
        if (!identity) identity = JsonObject{};

        bool changed{};
        if (DeviceIdentity::NormalizeDeviceId(ReadString(identity, L"deviceId")) != normalized)
        {
            identity.Insert(L"deviceId", winrt::Windows::Data::Json::JsonValue::CreateStringValue(normalized));
            changed = true;
        }
        std::wstring secret(deviceSecret);
        while (!secret.empty() && std::iswspace(secret.front())) secret.erase(secret.begin());
        while (!secret.empty() && std::iswspace(secret.back())) secret.pop_back();
        if (secret.size() >= 16 && ReadString(identity, L"deviceSecret") != secret)
        {
            identity.Insert(L"deviceSecret", winrt::Windows::Data::Json::JsonValue::CreateStringValue(secret));
            changed = true;
        }
        if (!changed) return false;

        // Persist the server-assigned identity through the same encrypted path as normal settings edits.
        // 同步到服务身份文件由 SaveIdentity 处理，避免主程序和后台服务继续使用不同设备 ID。
        SaveIdentity(identity, IdentityFilePath(), serviceHostMode_);
        DeleteFileW((dataDirectory_ / L"identity.json").c_str());
        return true;
    }

    void SettingsService::SaveLanguagePreference(winrt::hstring const& language) const
    {
        if (language != L"auto" && language != L"en-US" && language != L"zh-CN") winrt::throw_hresult(E_INVALIDARG);
        SaveStringPreference(L"language", language);
    }

    void SettingsService::SaveThemePreference(winrt::hstring const& theme) const
    {
        if (theme != L"Light" && theme != L"Dark" && theme != L"System") winrt::throw_hresult(E_INVALIDARG);
        SaveStringPreference(L"uiTheme", theme);
    }

    void SettingsService::SaveStringPreference(wchar_t const* key, winrt::hstring const& value) const
    {
        auto settings = Parse(ReadFile(dataDirectory_ / L"settings.json"));
        if (!settings) settings = JsonObject{};
        settings.Insert(winrt::hstring{ key }, winrt::Windows::Data::Json::JsonValue::CreateStringValue(value));
        WriteFileAtomically(dataDirectory_ / L"settings.json", Serialize(settings));
        if (!serviceHostMode_) SyncProfileFileToService(dataDirectory_ / L"settings.json", L"settings.json");
    }

    void SettingsService::SaveAccessCodeSettings(winrt::hstring const& fixedCode, bool useFixedCode,
        winrt::hstring const& refreshPolicy) const
    {
        if (fixedCode.size() > 128) winrt::throw_hresult(E_INVALIDARG);
        if (refreshPolicy != L"ManualOnly" && refreshPolicy != L"AfterEachSession" &&
            refreshPolicy != L"OnAppStartup") winrt::throw_hresult(E_INVALIDARG);
        auto identity = ReadEncryptedIdentity(IdentityFilePath());
        if (!identity) identity = Parse(ReadFile(dataDirectory_ / L"identity.json"));
        if (!identity) identity = JsonObject{};
        identity.Insert(L"fixedAccessCode", winrt::Windows::Data::Json::JsonValue::CreateStringValue(fixedCode));
        identity.Insert(L"useFixedAccessCode", winrt::Windows::Data::Json::JsonValue::CreateBooleanValue(useFixedCode));
        identity.Insert(L"refreshPolicy", winrt::Windows::Data::Json::JsonValue::CreateStringValue(refreshPolicy));
        SaveIdentity(identity, IdentityFilePath(), serviceHostMode_);
    }

    std::wstring SettingsService::RegenerateTemporaryAccessCode() const
    {
        auto identity = ReadEncryptedIdentity(IdentityFilePath());
        if (!identity) identity = Parse(ReadFile(dataDirectory_ / L"identity.json"));
        if (!identity) identity = JsonObject{};
        const auto previous = ReadString(identity, L"temporaryAccessCode");
        std::wstring next;
        int attempt{};
        do
        {
            next = DeviceIdentity::GenerateAccessCode();
        }
        while (next == previous && attempt++ < 4);
        identity.Insert(L"temporaryAccessCode", winrt::Windows::Data::Json::JsonValue::CreateStringValue(next));
        SaveIdentity(identity, IdentityFilePath(), serviceHostMode_);
        return next;
    }
}
