module;

#include <windows.h>
#include <shellapi.h>
#include "XamlWorkaround.h"
#include <wil/resource.h>
#include "ViewModels/SettingsViewModel.h"

module Osmium.App;

import std;
import winrt_base;
import winrt.Osmium.ViewModels;
import winrt.Osmium.UI.Xaml.View.Windows;
import Osmium.Core.SettingsService;
import Osmium.Core.Engine;
import Osmium.Core.NativeEngineApi;
import Osmium.Core.TextEncoding;
import Osmium.Core.OsmiumSettings;
import Osmium.Core.LocalizationService;
import Osmium.UI.Xaml.Services.ByteSizeFormatter;
import Osmium.Core.LoggingService;
import Osmium.Core.WindowsPowerManagement;
import Osmium.Core.WakeOnLan;
import Osmium.Core.RemotePowerService;
import Osmium.Core.RemoteSessionCoordinator;
import Osmium.Core.LanRemoteService;
import Osmium.Core.SignalingClient;
import Osmium.Core.ServiceAutoStart;
import Osmium.Core.BossKeyController;
import Osmium.Core.StartupService;

namespace winrt::Osmium::implementation
{
    void App::HandleSettingsAction(winrt::hstring const& action)
    {
        if (action == L"SignIn") m_window.NavigateToAccount(L"");
        else if (action == L"CheckForUpdates") CheckForUpdates();
        else if (action == L"RegenerateAccessCode") RegenerateAccessCode();
        else if (action == L"InstallService") RunServiceInstaller(true);
        else if (action == L"UninstallService") RunServiceInstaller(false);
        else if (action == L"ChoosePrivacyWallpaper") ChoosePrivacyWallpaper();
        else if (action == L"ResetPrivacyWallpaper") ResetPrivacyWallpaper();
        else if (action == L"ChooseBackgroundFile") ChooseWindowBackground(false);
        else if (action == L"ChooseBackgroundUrl") ChooseWindowBackground(true);
        else if (action == L"RemoveBackground") RemoveWindowBackground();
        else if (action == L"SaveAccent") SaveManualWindowAccent();
        else if (action == L"ResetAccent") ResetWindowAccent();
        else if (action == L"SaveLocalDeviceAlias") SaveDeviceName(m_settingsViewModel.LocalDeviceAlias());
        else if (action == L"SavePreferences") SavePreferences();
        else if (action == L"RestartForLanguage") RestartForLanguage();
        else if (action == L"ResetAdvancedDefaults") ResetAdvancedSettings();
        else if (action == L"ShowCachedWallpaper") ShowCachedWallpaper();
        else if (action == L"DeleteCachedWallpaper") DeleteCachedWallpaper();
        else if (action == L"SaveShellCredential") SaveShellCredential();
        else if (action == L"LoadShellCredential") LoadShellCredential();
        else if (action == L"ClearLogs") UpdateLocalLogs(true);
        else if (action == L"OpenLogDirectory") OpenLogDirectory();
        else if (action == L"WakeDevice") WakeDevice();
        else if (action == L"ConfigureBossKey") ConfigureBossKey();
    }

    void App::UpdateSystemServiceStatus(SystemServiceStatus status)
    {
        m_systemServiceStatus = status;
        if (!m_settingsViewModel) return;
        std::wstring_view key;
        switch (status)
        {
        case SystemServiceStatus::Unknown: return;
        case SystemServiceStatus::Running: key = L"Home_ServiceRunning"; break;
        case SystemServiceStatus::Missing: key = L"Host_SystemServiceMissing"; break;
        case SystemServiceStatus::Installing: key = L"Home_ServiceInstalling"; break;
        case SystemServiceStatus::Removing: key = L"Home_ServiceRemoving"; break;
        case SystemServiceStatus::Installed: key = L"Home_ServiceInstalled"; break;
        case SystemServiceStatus::Removed: key = L"Home_ServiceRemoved"; break;
        case SystemServiceStatus::Failed: key = L"Home_ServiceFailed"; break;
        }
        m_settingsViewModel.SystemServiceStatus(::Osmium::Core::LocalizationService::GetString(key));
    }

    void App::HandleSettingsPropertyChanged(hstring const& name)
    {
        constexpr std::array<std::wstring_view, 26> mediaProperties{
            L"VideoWidth", L"VideoFrameRate", L"VideoBitrate", L"AutoAdjustBitrate", L"UnlockBitrate",
            L"StreamWindowModeIndex", L"RemoteDisplayModeIndex", L"VideoCodecIndex", L"VideoDecoderIndex",
            L"EncoderGpuIndex", L"DecoderGpuIndex", L"AudioChannelsIndex", L"EnableVsync", L"EnableFramePacing",
            L"EnableHdr", L"EnableYuv444", L"ShowConnectionWarnings", L"ShowConfigurationWarnings",
            L"ShowPerformanceOverlay", L"MuteOnFocusLoss", L"MuteHostSpeakers", L"AbsoluteMouseMode",
            L"AbsoluteTouchMode", L"SwapMouseButtons", L"ReverseScrollDirection", L"MultiController"};
        if (m_settingsViewModelInitialized && !m_exiting && name == L"SharedClipboardMaxSizeMb")
        {
            SaveSharedClipboardLimit();
            return;
        }
        if (m_settingsViewModelInitialized && !m_exiting &&
            (name == L"HostNotifyOnConnect" || name == L"HostFlashTaskbarOnConnect" ||
             name == L"HostPopupWindowOnConnect" || name == L"HostPopupWindowOnlyNonSameAccount"))
        {
            SaveHostNotificationPreferences();
            return;
        }
        if (m_settingsViewModelInitialized && !m_exiting && name == L"OsdPositionLocked")
        {
            SaveOsdPositionPreference();
            return;
        }
        if (m_settingsViewModelInitialized && !m_exiting &&
            (name == L"CloseToTray" || name == L"HideToTrayOnMinimize" || name == L"ConfirmRemoteWindowClose" ||
             name == L"ShowLaunchAnimation" || name == L"KeepAwake" || name == L"UiDisplayModeIndex"))
        {
            SaveGeneralPreferences();
            return;
        }
        if (m_settingsViewModelInitialized && !m_refreshingGpuOptions && !m_exiting &&
            (std::ranges::find(mediaProperties, std::wstring_view(name)) != mediaProperties.end() ||
             name == L"SwapFaceButtons" || name == L"GamepadMouse" || name == L"BackgroundGamepad"))
        {
            SaveMediaPreferences(name == L"ShowPerformanceOverlay");
            return;
        }
        if (m_settingsViewModelInitialized && !m_restoringHostVideoPreferences && (name == L"HostCodecIndex" || name == L"HostEncoderIndex" ||
            name == L"HostResolutionIndex" || name == L"HostMaxFps" || name == L"HostMaxBitrate" ||
            name == L"HostLimitVideoRates" || name == L"HostFixedFrameRate"))
            SaveHostVideoPreferences();
        else if (name == L"ShowSameAccountDevicesInSidebar" || name == L"ShowLocalDeviceInSidebar")
            SaveSidebarPreference(name);
        else if (name == L"HostDisplayBehaviorIndex")
            SaveHostDisplayBehavior();
        else if (name == L"LanguageIndex")
            SaveLanguagePreference();
        else if (name == L"ThemeIndex")
            SaveThemePreference();
        else if (name == L"UseBackgroundAccent")
            SaveBackgroundAccentPreference();
        else if (name == L"AdvancedSettingsUnlocked")
            HandleAdvancedSettingsUnlockedChanged();
        else if (std::wstring_view(name).starts_with(L"Adv") && !std::wstring_view(name).starts_with(L"Advanced"))
            SaveAdvancedSettings();
    }

    winrt::fire_and_forget App::RefreshVideoDisplayOptions()
    {
        [[maybe_unused]] const ::winrt::com_ptr<App> lifetime = get_strong();
        if (m_exiting || !m_engine || !m_settingsViewModel || m_displayOptionsLoading) co_return;
        m_displayOptionsLoading = true;
        ::Osmium::Core::Engine* const engine = m_engine.get();
        const ::winrt::apartment_context uiThread;
        std::vector<::OsmiumDisplayInfo> displays;
        bool failed = false;
        std::string failure;
        co_await ::winrt::resume_background();
        try
        {
            const WorkerApartment apartment;
            // Native enumeration changes the calling thread's DPI context.
            const DPI_AWARENESS_CONTEXT context = GetThreadDpiAwarenessContext();
            const auto restoreDpi = wil::scope_exit([context]
            {
                if (context) SetThreadDpiAwarenessContext(context);
            });
            displays = engine->ReadDisplays();
        }
        catch (const ::winrt::hresult_error& error) { failed = true; failure = ::winrt::to_string(error.message()); }
        catch (const std::exception& error) { failed = true; failure = error.what(); }
        catch (...) { failed = true; failure = "Could not enumerate displays."; }
        try { co_await uiThread; }
        catch (const ::winrt::hresult_error& error)
        {
            OutputDebugStringW(error.message().c_str());
            co_return;
        }
        m_displayOptionsLoading = false;
        if (m_exiting) co_return;
        if (failed)
        {
            if (m_logging) m_logging->Warn(failure);
            co_return;
        }

        try
        {
            using SettingsImplementation = ::winrt::Osmium::ViewModels::implementation::SettingsViewModel;
            std::vector<SettingsImplementation::NativeDisplayMode> modes;
            modes.reserve(displays.size());
            for (const ::OsmiumDisplayInfo& display : displays)
                modes.push_back({display.index, display.width, display.height, display.refreshRate});
            ::winrt::get_self<SettingsImplementation>(m_settingsViewModel)->SetNativeDisplayModes(modes);
        }
        catch (const ::winrt::hresult_error& error)
        {
            if (m_logging) m_logging->Warn("Could not update display options: " + ::winrt::to_string(error.message()));
        }
        catch (const std::exception& error) { if (m_logging) m_logging->Warn(error.what()); }
    }

    winrt::fire_and_forget App::RefreshGpuOptions()
    {
        [[maybe_unused]] const ::winrt::com_ptr<App> lifetime = get_strong();
        if (m_exiting || !m_engine || !m_settingsViewModel || m_settingsViewModel.GpuOptionsLoading()) co_return;
        m_settingsViewModel.GpuOptionsLoading(true);
        ::Osmium::Core::Engine* const engine = m_engine.get();
        const ::winrt::apartment_context uiThread;
        std::vector<::OsmiumGpuInfo> graphics;
        bool failed = false;
        std::string failure;
        co_await ::winrt::resume_background();
        try
        {
            const WorkerApartment apartment;
            graphics = engine->ReadGraphics();
        }
        catch (const ::winrt::hresult_error& error) { failed = true; failure = ::winrt::to_string(error.message()); }
        catch (const std::exception& error) { failed = true; failure = error.what(); }
        catch (...) { failed = true; failure = "Could not enumerate graphics adapters."; }
        try { co_await uiThread; }
        catch (const ::winrt::hresult_error& error)
        {
            OutputDebugStringW(error.message().c_str());
            co_return;
        }
        m_settingsViewModel.GpuOptionsLoading(false);
        if (m_exiting) co_return;
        if (failed)
        {
            if (m_logging) m_logging->Warn(failure);
            co_return;
        }

        m_refreshingGpuOptions = true;
        const auto resetRefreshing = wil::scope_exit([this] { m_refreshingGpuOptions = false; });
        try
        {
            std::vector<std::wstring> names;
            names.reserve(graphics.size());
            for (const ::OsmiumGpuInfo& gpu : graphics) names.push_back(::Osmium::Core::DecodeUtf8(gpu.name));
            for (const bool encoder : {true, false})
            {
                const ::winrt::Windows::Foundation::Collections::IObservableVector<::winrt::Osmium::ViewModels::ListEntry> options =
                    encoder ? m_settingsViewModel.EncoderGpuOptions() : m_settingsViewModel.DecoderGpuOptions();
                std::wstring selectedId = encoder ? m_settingsModel.PreferredEncoderGpuId : m_settingsModel.PreferredDecoderGpuId;
                std::wstring selectedName = encoder ? m_settingsModel.PreferredEncoderGpuName : m_settingsModel.PreferredDecoderGpuName;
                const int selectedIndex = encoder ? m_settingsViewModel.EncoderGpuIndex() : m_settingsViewModel.DecoderGpuIndex();
                if (selectedIndex >= 0 && static_cast<std::uint32_t>(selectedIndex) < options.Size())
                {
                    const ::winrt::Osmium::ViewModels::ListEntry selected = options.GetAt(selectedIndex);
                    selectedId = selected.Id();
                    selectedName = selected.Subtitle();
                }
                if (_wcsicmp(selectedId.c_str(), L"auto") == 0) { selectedId.clear(); selectedName.clear(); }
                options.Clear();
                options.Append(::winrt::Osmium::ViewModels::ListEntry{L"", ::Osmium::Core::LocalizationService::GetString(L"Set_GpuAuto")});
                int match = selectedId.empty() ? 0 : -1;
                for (std::size_t index = 0; index < graphics.size(); ++index)
                {
                    const ::OsmiumGpuInfo& gpu = graphics[index];
                    const std::wstring id = ::Osmium::Core::DecodeUtf8(gpu.id);
                    const std::wstring& name = names[index];
                    std::wstring display = name.empty() ? id : name;
                    if (!name.empty())
                    {
                        const auto sameName = [&name](const std::wstring& other) { return _wcsicmp(name.c_str(), other.c_str()) == 0; };
                        if (std::ranges::count_if(names, sameName) > 1)
                        {
                            const auto ordinal = std::ranges::count_if(std::span(names).first(index + 1), sameName);
                            display += L" #" + std::to_wstring(ordinal);
                        }
                    }
                    if (encoder ? !gpu.supportsHardwareEncode : !gpu.supportsHardwareDecode)
                        display += ::Osmium::Core::LocalizationService::GetString(
                            encoder ? L"Set_GpuNoHwEncodeSuffix" : L"Set_GpuNoHwDecodeSuffix");
                    const ::winrt::Osmium::ViewModels::ListEntry entry{hstring(id), hstring(display)};
                    entry.Subtitle(name);
                    options.Append(entry);
                    if (_wcsicmp(id.c_str(), selectedId.c_str()) == 0) match = static_cast<int>(options.Size()) - 1;
                }
                if (match < 0)
                {
                    const std::wstring label = selectedName.empty()
                        ? ::Osmium::Core::LocalizationService::GetString(L"Set_GpuUnavailableGeneric")
                        : ::Osmium::Core::LocalizationService::Format(L"Set_GpuUnavailableNamedFmt", std::array{selectedName});
                    const ::winrt::Osmium::ViewModels::ListEntry entry{hstring(selectedId), hstring(label)};
                    entry.Subtitle(selectedName);
                    options.Append(entry);
                    match = static_cast<int>(options.Size()) - 1;
                }
                if (encoder) m_settingsViewModel.EncoderGpuIndex(match);
                else m_settingsViewModel.DecoderGpuIndex(match);
            }
        }
        catch (const ::winrt::hresult_error& error)
        {
            if (m_logging) m_logging->Warn("Could not refresh graphics adapters: " + ::winrt::to_string(error.message()));
        }
        catch (const std::exception& error)
        {
            if (m_logging) m_logging->Warn(error.what());
        }
    }

    void App::OnSettingsOpened()
    {
        RefreshShellCredentialList();
        m_settingsViewModel.LocalDeviceAlias(m_overviewViewModel.DeviceName());
        RefreshVideoDisplayOptions();
        RefreshGpuOptions();
        m_settingsViewModel.WallpaperDeviceId(m_deviceId);
        if (m_logging) UpdateLocalLogs(false);
    }

    void App::RefreshLocalLogStatus()
    {
        using ::Osmium::Core::LocalizationService;
        if (m_localLogStats)
        {
            const std::wstring size = ::Osmium::UI::Xaml::Services::FormatByteSize(m_localLogStats->second);
            m_settingsViewModel.LogSizeText(size);
            m_settingsViewModel.LogDescription(LocalizationService::Format(L"Set_LocalLogsDescFmt",
                std::array<std::wstring, 2>{std::to_wstring(m_localLogStats->first), size}));
        }
        else
        {
            m_settingsViewModel.LogSizeText(L"—");
            m_settingsViewModel.LogDescription(LocalizationService::GetString(L"Set_LocalLogsDesc"));
        }
        switch (m_localLogStatus)
        {
        case LocalLogStatus::None:
            return;
        case LocalLogStatus::Statistics:
            m_settingsViewModel.LogStatus(L"");
            return;
        case LocalLogStatus::Empty:
            m_settingsViewModel.LogStatus(LocalizationService::GetString(L"Set_LocalLogsEmpty"));
            return;
        case LocalLogStatus::Failed:
            m_settingsViewModel.LogStatus(LocalizationService::GetString(L"Set_LocalLogsClearFailed"));
            return;
        case LocalLogStatus::ReadFailed:
            m_settingsViewModel.LogStatus(LocalizationService::GetString(L"Set_LocalLogsReadFailed"));
            return;
        case LocalLogStatus::OpenFailed:
            m_settingsViewModel.LogStatus(LocalizationService::GetString(L"Set_LocalLogsOpenFailed"));
            return;
        case LocalLogStatus::Cleared:
            const std::array arguments{std::to_wstring(m_localLogResult.first),
                ::Osmium::UI::Xaml::Services::FormatByteSize(m_localLogResult.second)};
            m_settingsViewModel.LogStatus(LocalizationService::Format(
                L"Set_LocalLogsClearedFmt", arguments));
            return;
        }
    }

    winrt::fire_and_forget App::OpenLogDirectory()
    {
        [[maybe_unused]] const ::winrt::com_ptr<App> lifetime = get_strong();
        std::filesystem::path directory;
        try
        {
            if (!m_logging)
            {
                const ::Osmium::Core::SettingsService settings(::Osmium::Core::ExecutableDirectory());
                m_logging = std::make_unique<::Osmium::Core::LoggingService>(settings.DataDirectory());
            }
            directory = m_logging->LogDirectory();
        }
        catch (const std::exception& error)
        {
            if (m_logging) m_logging->Warn(error.what());
            m_localLogStatus = LocalLogStatus::OpenFailed;
            RefreshLocalLogStatus();
            co_return;
        }

        const ::winrt::apartment_context uiThread;
        co_await ::winrt::resume_background();
        std::error_code error;
        std::filesystem::create_directories(directory, error);
        try { co_await uiThread; }
        catch (const ::winrt::hresult_error& failure)
        {
            OutputDebugStringW(failure.message().c_str());
            co_return;
        }
        if (m_exiting) co_return;

        const INT_PTR result = error ? 0 : reinterpret_cast<INT_PTR>(
            ShellExecuteW(nullptr, L"open", directory.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
        if (error || result <= 32)
        {
            if (m_logging) m_logging->Warn("Could not open local log directory: " +
                (error ? error.message() : std::to_string(result)));
            m_localLogStatus = LocalLogStatus::OpenFailed;
            RefreshLocalLogStatus();
        }
        else if (m_localLogStatus == LocalLogStatus::OpenFailed && m_logging)
        {
            UpdateLocalLogs(false);
        }
    }

    winrt::fire_and_forget App::UpdateLocalLogs(bool clear)
    {
        [[maybe_unused]] const ::winrt::com_ptr<App> lifetime = get_strong();
        if (m_exiting || m_settingsViewModel.LocalLogBusy()) co_return;
        try
        {
            if (!m_logging)
            {
                const ::Osmium::Core::SettingsService settings(::Osmium::Core::ExecutableDirectory());
                m_logging = std::make_unique<::Osmium::Core::LoggingService>(settings.DataDirectory());
            }
        }
        catch (const std::exception& error)
        {
            OutputDebugStringA(error.what());
            m_localLogStatus = clear ? LocalLogStatus::Failed : LocalLogStatus::ReadFailed;
            RefreshLocalLogStatus();
            co_return;
        }

        m_settingsViewModel.LocalLogBusy(true);
        const ::winrt::apartment_context uiThread;
        ::Osmium::Core::LoggingService* const logging = m_logging.get();
        std::pair<int, std::uintmax_t> result{};
        std::optional<std::pair<int, std::uintmax_t>> stats;
        std::optional<std::string> clearFailure, statsFailure;
        co_await ::winrt::resume_background();
        if (clear)
        {
            try { result = logging->ClearLogs(); }
            catch (const std::exception& error) { clearFailure = error.what(); }
            catch (...) { clearFailure = "Could not clear local logs."; }
        }
        // Refresh statistics even when clearing fails, and keep the two results independent.
        try { stats = logging->StorageStats(); }
        catch (const std::exception& error) { statsFailure = error.what(); }
        catch (...) { statsFailure = "Could not read local log statistics."; }

        try { co_await uiThread; }
        catch (const ::winrt::hresult_error& error)
        {
            OutputDebugStringW(error.message().c_str());
            co_return;
        }
        if (m_exiting) co_return;
        m_settingsViewModel.LocalLogBusy(false);
        m_localLogStats = stats;
        if (clearFailure) logging->Warn(*clearFailure);
        if (statsFailure) logging->Warn(*statsFailure);
        if (clearFailure) m_localLogStatus = LocalLogStatus::Failed;
        else if (clear)
        {
            m_localLogResult = result;
            m_localLogStatus = result.first == 0 && result.second == 0 ? LocalLogStatus::Empty : LocalLogStatus::Cleared;
        }
        else m_localLogStatus = stats ? LocalLogStatus::Statistics : LocalLogStatus::ReadFailed;
        RefreshLocalLogStatus();
    }

    void App::LoadMediaPreferences()
    {
        const bool initialized = std::exchange(m_settingsViewModelInitialized, false);
        const auto restore = wil::scope_exit([this, initialized] { m_settingsViewModelInitialized = initialized; });
        m_settingsViewModel.SetVideoResolution(m_settingsModel.TargetWidth, m_settingsModel.TargetHeight);
        m_settingsViewModel.SetVideoFrameRate(m_settingsModel.Fps);
        m_settingsViewModel.VideoCodecIndex(static_cast<int>(m_settingsModel.VideoCodec));
        m_settingsViewModel.VideoDecoderIndex(static_cast<int>(m_settingsModel.VideoDecoderMode));
        m_settingsViewModel.AudioChannelsIndex(static_cast<int>(m_settingsModel.AudioChannels));
        m_settingsViewModel.StreamWindowModeIndex(static_cast<int>(m_settingsModel.WindowMode));
        const int displayMode = static_cast<int>(m_settingsModel.DisplayMode);
        m_settingsViewModel.RemoteDisplayModeIndex(displayMode <= 2 ? displayMode : -1);
        m_settingsViewModel.EnableVsync(m_settingsModel.EnableVsync);
        m_settingsViewModel.EnableFramePacing(m_settingsModel.EnableFramePacing);
        m_settingsViewModel.EnableHdr(m_settingsModel.EnableHdr);
        m_settingsViewModel.EnableYuv444(m_settingsModel.EnableYuv444);
        m_settingsViewModel.ShowConnectionWarnings(m_settingsModel.ShowConnectionWarnings);
        m_settingsViewModel.ShowConfigurationWarnings(m_settingsModel.ShowConfigurationWarnings);
        m_settingsViewModel.SetVideoBitrate(m_settingsModel.BitrateKbps, m_settingsModel.AutoAdjustBitrate, m_settingsModel.UnlockBitrate);
        m_settingsViewModel.ShowPerformanceOverlay(m_settingsModel.ShowPerformanceOverlay);
        m_settingsViewModel.MuteHostSpeakers(m_settingsModel.MuteHostSpeakers);
        m_settingsViewModel.AbsoluteMouseMode(m_settingsModel.AbsoluteMouseMode);
        m_settingsViewModel.AbsoluteTouchMode(m_settingsModel.AbsoluteTouchMode);
        m_settingsViewModel.SwapMouseButtons(m_settingsModel.SwapMouseButtons);
        m_settingsViewModel.ReverseScrollDirection(m_settingsModel.ReverseScrollDirection);
        m_settingsViewModel.MultiController(m_settingsModel.MultiController);
        m_settingsViewModel.SwapFaceButtons(m_settingsModel.SwapFaceButtons);
        m_settingsViewModel.GamepadMouse(m_settingsModel.GamepadMouse);
        m_settingsViewModel.BackgroundGamepad(m_settingsModel.BackgroundGamepad);
        m_settingsViewModel.MuteOnFocusLoss(m_settingsModel.MuteOnFocusLoss);

        for (const bool encoder : {true, false})
        {
            const ::winrt::Windows::Foundation::Collections::IObservableVector<::winrt::Osmium::ViewModels::ListEntry> options =
                encoder ? m_settingsViewModel.EncoderGpuOptions() : m_settingsViewModel.DecoderGpuOptions();
            if (!options || !options.Size()) continue;
            const std::wstring& id = encoder ? m_settingsModel.PreferredEncoderGpuId : m_settingsModel.PreferredDecoderGpuId;
            int selected = -1;
            for (std::uint32_t index = 0; index < options.Size(); ++index)
            {
                const ::winrt::Osmium::ViewModels::ListEntry item = options.GetAt(index);
                if (_wcsicmp(item.Id().c_str(), id.c_str()) == 0 || (index == 0 && (id.empty() || _wcsicmp(id.c_str(), L"auto") == 0)))
                {
                    selected = static_cast<int>(index);
                    break;
                }
            }
            if (encoder) m_settingsViewModel.EncoderGpuIndex(selected);
            else m_settingsViewModel.DecoderGpuIndex(selected);
        }
    }

    void App::LoadSettingsViewModel(::Osmium::Core::LocalProfile const& profile)
    {
        m_settingsViewModel.AutoStart(::Osmium::Core::IsAutoStartEnabled());
        m_settingsViewModel.ServiceAutoStart(::Osmium::Core::IsServiceAutoStartEnabled());
        m_settingsViewModel.CloseToTray(m_settingsModel.CloseToTray);
        m_settingsViewModel.HideToTrayOnMinimize(m_settingsModel.HideToTrayOnMinimize);
        m_settingsViewModel.ConfirmRemoteWindowClose(m_settingsModel.ConfirmRemoteWindowClose);
        m_settingsViewModel.ShowSameAccountDevicesInSidebar(m_settingsModel.ShowSameAccountDevicesInSidebar);
        m_settingsViewModel.ShowLocalDeviceInSidebar(m_settingsModel.ShowLocalDeviceInSidebar);
        m_settingsViewModel.ConnectionModeIndex(static_cast<int>(m_settingsModel.ConnectionMode));
        m_settingsViewModel.AutomaticRelayFallback(m_settingsModel.AutomaticRelayFallback);
        m_settingsViewModel.ShowLaunchAnimation(m_settingsModel.ShowLaunchAnimation);
        LoadMediaPreferences();
        m_settingsViewModel.OsdPositionLocked(m_settingsModel.OsdPositionLocked);
        m_settingsViewModel.BossKeyText(hstring(::Osmium::Core::BossKeyController::Format(
            m_settingsModel.BossKeyModifiers, m_settingsModel.BossKeyVirtualKey)));
        m_settingsViewModel.AllowRemoteControl(m_settingsModel.AllowRemoteControl);
        m_settingsViewModel.RequireApproval(profile.AccessMode() == ::Osmium::Core::HostAccessMode::Approval);
        m_settingsViewModel.EnableEncryption(m_settingsModel.EnableEncryption);
        m_settingsViewModel.HostCaptureAudio(m_settingsModel.HostCaptureAudio);
        m_settingsViewModel.HostAllowInputControl(m_settingsModel.HostAllowInputControl);
        m_settingsViewModel.HostCaptureCursor(m_settingsModel.HostCaptureCursor);
        m_settingsViewModel.HostAllowRemoteDriverMgmt(m_settingsModel.HostAllowRemoteDriverMgmt);
        m_settingsViewModel.HostRequireDriverConfirm(m_settingsModel.HostRequireDriverConfirm);
        m_settingsViewModel.HostAllowRemotePower(m_settingsModel.HostAllowRemotePower);
        m_settingsViewModel.HostAllowQuickLaunch(m_settingsModel.HostAllowQuickLaunch);
        m_settingsViewModel.HostAllowFileTransfer(m_settingsModel.HostAllowFileTransfer);
        m_settingsViewModel.HostAllowVirtualKeyboard(m_settingsModel.HostAllowVirtualKeyboard);
        m_settingsViewModel.HostWakeDisplayOnConnect(m_settingsModel.HostWakeDisplayOnConnect);
        m_settingsViewModel.HostDisableEnergySaver(m_settingsModel.HostDisableEnergySaverDuringSession);
        m_settingsViewModel.KeepAwake(m_settingsModel.KeepAwake);
        m_settingsViewModel.HostNotifyOnConnect(m_settingsModel.HostNotifyOnConnect);
        m_settingsViewModel.HostFlashTaskbarOnConnect(m_settingsModel.HostFlashTaskbarOnConnect);
        m_settingsViewModel.HostLockWindowDuringRemote(m_settingsModel.HostLockWindowDuringRemote);
        m_settingsViewModel.HostLockScreenAfterSession(m_settingsModel.HostLockScreenAfterSession);
        m_settingsViewModel.HostPopupWindowOnConnect(m_settingsModel.HostPopupWindowOnConnect);
        m_settingsViewModel.HostPopupWindowOnlyNonSameAccount(
            m_settingsModel.HostPopupWindowOnConnect && m_settingsModel.HostPopupWindowOnlyNonSameAccount);
        m_settingsViewModel.HostUsePrivacyWallpaper(m_settingsModel.HostUsePrivacyWallpaper);
        m_settingsViewModel.EnableSharedClipboard(m_settingsModel.EnableSharedClipboard);
        m_settingsViewModel.SharedClipboardImages(m_settingsModel.SharedClipboardSyncImages);
        m_settingsViewModel.SharedClipboardMaxSizeMb(m_settingsModel.SharedClipboardMaxSizeMb);
        m_settingsViewModel.HostAllowPrivacyScreen(m_settingsModel.HostAllowPrivacyScreen);
        m_settingsViewModel.SetHostResolution(m_settingsModel.HostMaxWidth, m_settingsModel.HostMaxHeight);
        m_settingsViewModel.HostMaxFps(m_settingsModel.HostMaxFps);
        m_settingsViewModel.HostLimitVideoRates(m_settingsModel.HostLimitVideoRates);
        m_settingsViewModel.HostFixedFrameRate(m_settingsModel.HostFixedFrameRate);
        m_settingsViewModel.HostDisplayBehaviorIndex(static_cast<std::int32_t>(m_settingsModel.HostDisplayBehaviorMode));
        if (m_overviewViewModel.DeviceName() != profile.deviceName)
            m_settingsViewModel.LocalDeviceAlias(profile.deviceName);
        m_settingsViewModel.HostCodecIndex(static_cast<int32_t>(m_settingsModel.HostCodec));
        m_settingsViewModel.HostEncoderIndex(static_cast<int32_t>(m_settingsModel.HostEncoderMode));
        m_settingsViewModel.HostMaxBitrate(m_settingsModel.HostMaxBitrateKbps);
        m_settingsViewModel.FixedAccessCode(profile.fixedAccessCode);
        m_settingsViewModel.UseFixedAccessCode(profile.AccessMode() == ::Osmium::Core::HostAccessMode::Fixed);
        m_settingsViewModel.RefreshPolicyIndex(profile.refreshPolicy == L"ManualOnly" ? 0 :
                                               profile.refreshPolicy == L"OnAppStartup" ? 2 : 1);
        m_settingsViewModelInitialized = true;
    }

    void App::SaveSharedClipboardLimit()
    {
        const int limit = static_cast<int>(m_settingsViewModel.SharedClipboardMaxSizeMb());
        if (limit == m_settingsModel.SharedClipboardMaxSizeMb) return;
        try
        {
            const ::Osmium::Core::SettingsService service(::Osmium::Core::ExecutableDirectory());
            ::Osmium::Core::OsmiumSettings settings = service.ReadSettings();
            settings.SharedClipboardMaxSizeMb = limit;
            service.SaveSettings(settings);
            m_settingsModel.SharedClipboardMaxSizeMb = limit;
        }
        catch (const ::winrt::hresult_error& error)
        {
            m_settingsViewModel.SharedClipboardMaxSizeMb(m_settingsModel.SharedClipboardMaxSizeMb);
            ShowErrorDialog(error.message());
            return;
        }
        catch (const std::exception& error)
        {
            m_settingsViewModel.SharedClipboardMaxSizeMb(m_settingsModel.SharedClipboardMaxSizeMb);
            ShowErrorDialog(::winrt::to_hstring(error.what()));
            return;
        }
        if (!m_remoteSessions) return;
        try { m_remoteSessions->UpdateSettings(m_settingsModel); }
        catch (const ::winrt::hresult_error& error)
        {
            if (m_logging) m_logging->Warn(::winrt::to_string(error.message()));
        }
        catch (const std::exception& error) { if (m_logging) m_logging->Warn(error.what()); }
    }

    void App::ApplyOsdPositionLock(bool locked)
    {
        const auto apply = [locked](::winrt::Osmium::UI::Xaml::View::Windows::RemoteSessionWindow const& window)
        {
            if (window) window.SetOsdPositionLocked(locked);
        };
        apply(m_remoteSessionWindow);
        apply(m_pendingRemoteConnectionWindow);
        for (const auto& [id, window] : m_clientSessionWindows) apply(window);
    }

    void App::SaveOsdPositionPreference()
    {
        const bool locked = m_settingsViewModel.OsdPositionLocked();
        if (locked == m_settingsModel.OsdPositionLocked) return;
        try
        {
            const ::Osmium::Core::SettingsService settings(::Osmium::Core::ExecutableDirectory());
            settings.SaveOsdPositionLocked(locked);
            m_settingsModel.OsdPositionLocked = locked;
        }
        catch (const ::winrt::hresult_error& error)
        {
            m_settingsViewModel.OsdPositionLocked(m_settingsModel.OsdPositionLocked);
            ShowErrorDialog(error.message());
        }
        catch (const std::exception& error)
        {
            m_settingsViewModel.OsdPositionLocked(m_settingsModel.OsdPositionLocked);
            ShowErrorDialog(::winrt::to_hstring(error.what()));
        }
        ApplyOsdPositionLock(m_settingsModel.OsdPositionLocked);
    }

    void App::SaveGeneralPreferences()
    {
        ::winrt::hstring failure;
        try
        {
            const ::Osmium::Core::SettingsService service(::Osmium::Core::ExecutableDirectory());
            ::Osmium::Core::OsmiumSettings settings = service.ReadSettings();
            const ::Osmium::Core::UiWindowDisplayMode mode = static_cast<::Osmium::Core::UiWindowDisplayMode>(
                std::clamp(m_settingsViewModel.UiDisplayModeIndex(), 0, 2));
            const bool closeChanged = settings.ConfirmRemoteWindowClose != m_settingsViewModel.ConfirmRemoteWindowClose();
            const bool awakeChanged = settings.KeepAwake != m_settingsViewModel.KeepAwake();
            const bool modeChanged = settings.UiDisplayMode != mode;
            settings.CloseToTray = m_settingsViewModel.CloseToTray();
            settings.HideToTrayOnMinimize = m_settingsViewModel.HideToTrayOnMinimize();
            settings.ConfirmRemoteWindowClose = m_settingsViewModel.ConfirmRemoteWindowClose();
            settings.ShowLaunchAnimation = m_settingsViewModel.ShowLaunchAnimation();
            settings.KeepAwake = m_settingsViewModel.KeepAwake();
            settings.UiDisplayMode = mode;
            service.SaveSettings(settings);
            m_settingsModel.CloseToTray = settings.CloseToTray;
            m_settingsModel.HideToTrayOnMinimize = settings.HideToTrayOnMinimize;
            m_settingsModel.ConfirmRemoteWindowClose = settings.ConfirmRemoteWindowClose;
            m_settingsModel.ShowLaunchAnimation = settings.ShowLaunchAnimation;
            m_settingsModel.KeepAwake = settings.KeepAwake;
            m_settingsModel.UiDisplayMode = mode;
            if (closeChanged) ApplyRemoteClosePreference();
            if (awakeChanged && m_sleepPrevention) m_sleepPrevention->SetEnabled(settings.KeepAwake);
            if (modeChanged) ApplyUiDisplayMode();
            return;
        }
        catch (const ::winrt::hresult_error& error) { failure = error.message(); }
        catch (const std::exception& error) { failure = ::winrt::to_hstring(error.what()); }
        {
            // Updating the bindings must not trigger another save while restoring the last applied values.
            const bool initialized = std::exchange(m_settingsViewModelInitialized, false);
            const auto restore = wil::scope_exit([this, initialized] { m_settingsViewModelInitialized = initialized; });
            m_settingsViewModel.CloseToTray(m_settingsModel.CloseToTray);
            m_settingsViewModel.HideToTrayOnMinimize(m_settingsModel.HideToTrayOnMinimize);
            m_settingsViewModel.ConfirmRemoteWindowClose(m_settingsModel.ConfirmRemoteWindowClose);
            m_settingsViewModel.ShowLaunchAnimation(m_settingsModel.ShowLaunchAnimation);
            m_settingsViewModel.KeepAwake(m_settingsModel.KeepAwake);
            m_settingsViewModel.UiDisplayModeIndex(static_cast<int32_t>(m_settingsModel.UiDisplayMode));
        }
        ShowErrorDialog(failure);
    }

    void App::SaveHostNotificationPreferences()
    {
        const bool notify = m_settingsViewModel.HostNotifyOnConnect();
        const bool flash = m_settingsViewModel.HostFlashTaskbarOnConnect();
        const bool popup = m_settingsViewModel.HostPopupWindowOnConnect();
        const bool onlyOther = popup && m_settingsViewModel.HostPopupWindowOnlyNonSameAccount();
        if (notify == m_settingsModel.HostNotifyOnConnect && flash == m_settingsModel.HostFlashTaskbarOnConnect &&
            popup == m_settingsModel.HostPopupWindowOnConnect && onlyOther == m_settingsModel.HostPopupWindowOnlyNonSameAccount) return;

        const auto restore = [this]
        {
            const bool initialized = std::exchange(m_settingsViewModelInitialized, false);
            const auto reset = wil::scope_exit([this, initialized] { m_settingsViewModelInitialized = initialized; });
            m_settingsViewModel.HostNotifyOnConnect(m_settingsModel.HostNotifyOnConnect);
            m_settingsViewModel.HostFlashTaskbarOnConnect(m_settingsModel.HostFlashTaskbarOnConnect);
            m_settingsViewModel.HostPopupWindowOnConnect(m_settingsModel.HostPopupWindowOnConnect);
            m_settingsViewModel.HostPopupWindowOnlyNonSameAccount(
                m_settingsModel.HostPopupWindowOnConnect && m_settingsModel.HostPopupWindowOnlyNonSameAccount);
        };
        if ((m_remoteSessions && m_remoteSessions->IsHostStreaming()) || ::Osmium::Core::IsServiceHostStreaming())
        {
            restore();
            return;
        }
        try
        {
            const ::Osmium::Core::SettingsService service(::Osmium::Core::ExecutableDirectory());
            ::Osmium::Core::OsmiumSettings settings = service.ReadSettings();
            settings.HostNotifyOnConnect = notify;
            settings.HostFlashTaskbarOnConnect = flash;
            settings.HostPopupWindowOnConnect = popup;
            settings.HostPopupWindowOnlyNonSameAccount = onlyOther;
            service.SaveSettings(settings);
            m_settingsModel.HostNotifyOnConnect = notify;
            m_settingsModel.HostFlashTaskbarOnConnect = flash;
            m_settingsModel.HostPopupWindowOnConnect = popup;
            m_settingsModel.HostPopupWindowOnlyNonSameAccount = onlyOther;
        }
        catch (const ::winrt::hresult_error& error)
        {
            restore();
            ShowErrorDialog(error.message());
        }
        catch (const std::exception& error)
        {
            restore();
            ShowErrorDialog(::winrt::to_hstring(error.what()));
        }
    }

    bool App::ApplyMediaPreferences(::Osmium::Core::OsmiumSettings& settings)
    {
        bool changed = false;
        const auto assign = [&changed]<typename T>(T& field, T value)
        {
            if (field == value) return;
            field = std::move(value);
            changed = true;
        };
        assign(settings.MuteHostSpeakers, m_settingsViewModel.MuteHostSpeakers());
        assign(settings.AbsoluteMouseMode, m_settingsViewModel.AbsoluteMouseMode());
        assign(settings.AbsoluteTouchMode, m_settingsViewModel.AbsoluteTouchMode());
        assign(settings.SwapMouseButtons, m_settingsViewModel.SwapMouseButtons());
        assign(settings.ReverseScrollDirection, m_settingsViewModel.ReverseScrollDirection());
        assign(settings.MultiController, m_settingsViewModel.MultiController());
        assign(settings.SwapFaceButtons, m_settingsViewModel.SwapFaceButtons());
        assign(settings.GamepadMouse, m_settingsViewModel.GamepadMouse());
        assign(settings.BackgroundGamepad, m_settingsViewModel.BackgroundGamepad());
        assign(settings.MuteOnFocusLoss, m_settingsViewModel.MuteOnFocusLoss());
        assign(settings.EnableVsync, m_settingsViewModel.EnableVsync());
        assign(settings.EnableFramePacing, m_settingsViewModel.EnableFramePacing());
        assign(settings.EnableHdr, m_settingsViewModel.EnableHdr());
        assign(settings.EnableYuv444, m_settingsViewModel.EnableYuv444());
        assign(settings.ShowConnectionWarnings, m_settingsViewModel.ShowConnectionWarnings());
        assign(settings.ShowConfigurationWarnings, m_settingsViewModel.ShowConfigurationWarnings());
        if (settings.TargetWidth != m_settingsViewModel.VideoWidth() || settings.TargetHeight != m_settingsViewModel.VideoHeight())
            assign(settings.ClientScalePercent, 100);
        assign(settings.TargetWidth, m_settingsViewModel.VideoWidth());
        assign(settings.TargetHeight, m_settingsViewModel.VideoHeight());
        assign(settings.Fps, m_settingsViewModel.VideoFrameRate());
        assign(settings.BitrateKbps, static_cast<int32_t>(m_settingsViewModel.VideoBitrate()));
        assign(settings.AutoAdjustBitrate, m_settingsViewModel.AutoAdjustBitrate());
        assign(settings.UnlockBitrate, m_settingsViewModel.UnlockBitrate());
        const ::winrt::Windows::Foundation::Collections::IObservableVector<::winrt::Osmium::ViewModels::ListEntry> encoders =
            m_settingsViewModel.EncoderGpuOptions();
        const ::winrt::Windows::Foundation::Collections::IObservableVector<::winrt::Osmium::ViewModels::ListEntry> decoders =
            m_settingsViewModel.DecoderGpuOptions();
        const int encoderIndex = m_settingsViewModel.EncoderGpuIndex(), decoderIndex = m_settingsViewModel.DecoderGpuIndex();
        if (encoderIndex >= 0 && static_cast<std::uint32_t>(encoderIndex) < encoders.Size())
        {
            const ::winrt::Osmium::ViewModels::ListEntry selected = encoders.GetAt(encoderIndex);
            assign(settings.PreferredEncoderGpuId, std::wstring(selected.Id()));
            assign(settings.PreferredEncoderGpuName, std::wstring(selected.Subtitle()));
        }
        if (decoderIndex >= 0 && static_cast<std::uint32_t>(decoderIndex) < decoders.Size())
        {
            const ::winrt::Osmium::ViewModels::ListEntry selected = decoders.GetAt(decoderIndex);
            assign(settings.PreferredDecoderGpuId, std::wstring(selected.Id()));
            assign(settings.PreferredDecoderGpuName, std::wstring(selected.Subtitle()));
        }
        assign(settings.VideoCodec, static_cast<::Osmium::Core::VideoCodecPreference>(
            std::clamp(m_settingsViewModel.VideoCodecIndex(), 0, 3)));
        assign(settings.VideoDecoderMode, static_cast<::Osmium::Core::HardwarePreference>(
            std::clamp(m_settingsViewModel.VideoDecoderIndex(), 0, 2)));
        assign(settings.AudioChannels, static_cast<::Osmium::Core::AudioChannelConfig>(
            std::clamp(m_settingsViewModel.AudioChannelsIndex(), 0, 2)));
        const int windowMode = m_settingsViewModel.StreamWindowModeIndex(), displayMode = m_settingsViewModel.RemoteDisplayModeIndex();
        if (windowMode >= 0 && windowMode <= 2) assign(settings.WindowMode, static_cast<::Osmium::Core::StreamWindowMode>(windowMode));
        if (displayMode >= 0 && displayMode <= 2) assign(settings.DisplayMode, static_cast<::Osmium::Core::RemoteDisplayMode>(displayMode));
        return changed;
    }

    void App::SaveMediaPreferences(bool performanceOverlay)
    {
        bool saved = false;
        ::winrt::hstring failure;
        try
        {
            const ::Osmium::Core::SettingsService service(::Osmium::Core::ExecutableDirectory());
            if (performanceOverlay)
            {
                const bool enabled = m_settingsViewModel.ShowPerformanceOverlay();
                if (m_settingsModel.ShowPerformanceOverlay != enabled)
                {
                    service.SavePerformanceOverlay(enabled);
                    m_settingsModel.ShowPerformanceOverlay = enabled;
                }
                return;
            }
            ::Osmium::Core::OsmiumSettings settings = service.ReadSettings();
            if (!ApplyMediaPreferences(settings)) return;
            service.SaveSettings(settings);
            saved = true;
            ApplyMediaPreferences(m_settingsModel);
            ApplyConnectionWarningPreference();
            if (m_remoteSessions) m_remoteSessions->UpdateSettings(m_settingsModel);
        }
        catch (const ::winrt::hresult_error& error) { failure = error.message(); }
        catch (const std::exception& error) { failure = ::winrt::to_hstring(error.what()); }
        if (!saved)
        {
            if (performanceOverlay)
            {
                const bool initialized = std::exchange(m_settingsViewModelInitialized, false);
                const auto restore = wil::scope_exit([this, initialized] { m_settingsViewModelInitialized = initialized; });
                m_settingsViewModel.ShowPerformanceOverlay(m_settingsModel.ShowPerformanceOverlay);
            }
            else LoadMediaPreferences();
        }
        ShowErrorDialog(failure);
    }

    void App::SavePreferences()
    {
        try
        {
            const auto languageIndex = m_settingsViewModel.LanguageIndex();
            const winrt::hstring language = languageIndex == 1 ? L"zh-CN" : languageIndex == 2 ? L"en-US" : L"auto";
            const bool performanceOverlayChanged = m_settingsViewModel.ShowPerformanceOverlay() != m_settingsModel.ShowPerformanceOverlay;
            const ::Osmium::Core::SettingsService settings(::Osmium::Core::ExecutableDirectory());
            m_settingsModel = settings.ReadSettings();
            const bool hostSettingsLocked = (m_remoteSessions && m_remoteSessions->IsHostStreaming()) ||
                ::Osmium::Core::IsServiceHostStreaming();
            m_settingsModel.Language = std::wstring(language);
            m_settingsModel.UiTheme = m_settingsViewModel.ThemeIndex() == 1 ? ::Osmium::Core::AppThemePreference::Dark :
                m_settingsViewModel.ThemeIndex() == 2 ? ::Osmium::Core::AppThemePreference::System : ::Osmium::Core::AppThemePreference::Light;
            m_settingsModel.UiDisplayMode = static_cast<::Osmium::Core::UiWindowDisplayMode>(
                std::clamp(m_settingsViewModel.UiDisplayModeIndex(), 0, 2));
            m_settingsModel.ConnectionMode = static_cast<::Osmium::Core::RemoteConnectionMode>(std::clamp(m_settingsViewModel.ConnectionModeIndex(), 0, 3));
            m_settingsModel.CloseToTray = m_settingsViewModel.CloseToTray();
            m_settingsModel.HideToTrayOnMinimize = m_settingsViewModel.HideToTrayOnMinimize();
            m_settingsModel.ConfirmRemoteWindowClose = m_settingsViewModel.ConfirmRemoteWindowClose();
            if (!hostSettingsLocked)
            {
                m_settingsModel.AllowRemoteControl = m_settingsViewModel.AllowRemoteControl();
                m_settingsModel.RequireApprovalDialog = m_settingsViewModel.RequireApproval() && !m_settingsViewModel.UseFixedAccessCode();
                m_settingsModel.EnableEncryption = m_settingsViewModel.EnableEncryption();
                m_settingsModel.HostCaptureAudio = m_settingsViewModel.HostCaptureAudio();
                m_settingsModel.HostAllowInputControl = m_settingsViewModel.HostAllowInputControl();
                m_settingsModel.HostCaptureCursor = m_settingsViewModel.HostCaptureCursor();
                m_settingsModel.HostAllowRemoteDriverMgmt = m_settingsViewModel.HostAllowRemoteDriverMgmt();
                m_settingsModel.HostRequireDriverConfirm = m_settingsViewModel.HostRequireDriverConfirm();
                m_settingsModel.HostAllowRemotePower = m_settingsViewModel.HostAllowRemotePower();
                m_settingsModel.HostAllowQuickLaunch = m_settingsViewModel.HostAllowQuickLaunch();
                m_settingsModel.HostAllowFileTransfer = m_settingsViewModel.HostAllowFileTransfer();
                m_settingsModel.HostAllowVirtualKeyboard = m_settingsViewModel.HostAllowVirtualKeyboard();
                m_settingsModel.HostWakeDisplayOnConnect = m_settingsViewModel.HostWakeDisplayOnConnect();
                m_settingsModel.HostDisableEnergySaverDuringSession = m_settingsViewModel.HostDisableEnergySaver();
            }
            m_settingsModel.KeepAwake = m_settingsViewModel.KeepAwake();
            if (!hostSettingsLocked)
            {
                m_settingsModel.HostNotifyOnConnect = m_settingsViewModel.HostNotifyOnConnect();
                m_settingsModel.HostFlashTaskbarOnConnect = m_settingsViewModel.HostFlashTaskbarOnConnect();
                m_settingsModel.HostLockWindowDuringRemote = m_settingsViewModel.HostLockWindowDuringRemote();
                m_settingsModel.HostLockScreenAfterSession = m_settingsViewModel.HostLockScreenAfterSession();
                m_settingsModel.HostPopupWindowOnConnect = m_settingsViewModel.HostPopupWindowOnConnect();
                m_settingsModel.HostPopupWindowOnlyNonSameAccount = m_settingsViewModel.HostPopupWindowOnlyNonSameAccount();
                m_settingsModel.HostUsePrivacyWallpaper = m_settingsViewModel.HostUsePrivacyWallpaper();
            }
            m_settingsModel.EnableSharedClipboard = m_settingsViewModel.EnableSharedClipboard();
            m_settingsModel.SharedClipboardSyncImages = m_settingsViewModel.SharedClipboardImages();
            m_settingsModel.SharedClipboardMaxSizeMb = static_cast<int>(m_settingsViewModel.SharedClipboardMaxSizeMb());
            if (!hostSettingsLocked)
            {
                m_settingsModel.HostAllowPrivacyScreen = m_settingsViewModel.HostAllowPrivacyScreen();
                m_settingsModel.HostMaxWidth = m_settingsViewModel.HostMaxWidth();
                m_settingsModel.HostMaxHeight = m_settingsViewModel.HostMaxHeight();
                m_settingsModel.HostDisplayBehaviorMode = static_cast<::Osmium::Core::HostDisplayBehavior>(
                    std::clamp(m_settingsViewModel.HostDisplayBehaviorIndex(), 0, 4));
            }
            m_settingsModel.AutomaticRelayFallback = m_settingsViewModel.AutomaticRelayFallback();
            m_settingsModel.ShowLaunchAnimation = m_settingsViewModel.ShowLaunchAnimation();
            if (performanceOverlayChanged) m_settingsModel.ShowPerformanceOverlay = m_settingsViewModel.ShowPerformanceOverlay();
            else m_settingsViewModel.ShowPerformanceOverlay(m_settingsModel.ShowPerformanceOverlay);
            ApplyMediaPreferences(m_settingsModel);
            if (!hostSettingsLocked)
            {
                m_settingsModel.HostFixedFrameRate = m_settingsViewModel.HostFixedFrameRate();
                m_settingsModel.HostLimitVideoRates = m_settingsViewModel.HostLimitVideoRates();
                m_settingsModel.HostMaxFps = m_settingsViewModel.HostMaxFps();
                m_settingsModel.HostMaxBitrateKbps = static_cast<int32_t>(m_settingsViewModel.HostMaxBitrate());
            }
            settings.SaveSettings(m_settingsModel);
            ApplyRemoteClosePreference();
            ApplyConnectionWarningPreference();
            if (m_settingsModel.Language != m_appliedLanguagePreference || m_localizationRefreshIncomplete)
                ApplyLanguagePreference(m_settingsModel.Language);
            else
                RefreshLocalizedState();
            if (m_sleepPrevention) m_sleepPrevention->SetEnabled(m_settingsModel.KeepAwake);
            ApplyUiDisplayMode();
            m_uiDisplayModeInitialized = true;
            UpdateQuickLaunchPolicy();
            if (m_remotePower) m_remotePower->UpdateSettings(m_settingsModel);
            const winrt::hstring policy = m_settingsViewModel.RefreshPolicyIndex() == 0 ? L"ManualOnly" :
                m_settingsViewModel.RefreshPolicyIndex() == 2 ? L"OnAppStartup" : L"AfterEachSession";
            if (!hostSettingsLocked)
                settings.SaveAccessCodeSettings(m_settingsViewModel.FixedAccessCode(), m_settingsViewModel.UseFixedAccessCode(), policy);
            const auto localProfile = settings.ReadLocalProfile();
            UpdateLocalDeviceCard(localProfile);
            ::Osmium::Core::SetAutoStartEnabled(m_settingsViewModel.AutoStart());
            if (m_remoteSessions) m_remoteSessions->UpdateProfile(localProfile);
            if (m_lanRemote) m_lanRemote->UpdateLocalName(
                std::wstring(localProfile.deviceName.c_str(), localProfile.deviceName.size()));
            if (m_remoteSessions) m_remoteSessions->UpdateSettings(m_settingsModel);
            if (m_signaling)
            {
                const auto power = ::Osmium::Core::CollectLocalPowerProfile(localProfile.hostAllowRemotePower);
                m_signaling->UpdateStatus(localProfile.allowRemoteControl, localProfile.hostAllowInputControl,
                                          m_settingsModel.AllowStandaloneFiles(localProfile.allowRemoteControl, localProfile.hostAllowInputControl),
                                          power.allowRemotePower, localProfile.hostAllowQuickLaunch,
                                          localProfile.deviceName, power.macAddresses, power.broadcastAddresses, power.wolReady);
            }
            if (!hostSettingsLocked && m_settingsViewModel.ServiceAutoStart() != ::Osmium::Core::IsServiceAutoStartEnabled())
                RequestServiceAutoStart(m_settingsViewModel.ServiceAutoStart(), settings);
            ApplyThemeToManagedWindows();
        }
        catch (const ::winrt::hresult_error& error)
        {
            ShowErrorDialog(error.message());
        }
        catch (const std::exception& error)
        {
            ShowErrorDialog(::winrt::to_hstring(error.what()));
        }
    }

    void App::SaveHostVideoPreferences()
    {
        if (m_exiting) return;
        const ::Osmium::Core::VideoCodecPreference codec = static_cast<::Osmium::Core::VideoCodecPreference>(m_settingsViewModel.HostCodecIndex());
        const ::Osmium::Core::HardwarePreference encoder = static_cast<::Osmium::Core::HardwarePreference>(m_settingsViewModel.HostEncoderIndex());
        const int width = m_settingsViewModel.HostMaxWidth(), height = m_settingsViewModel.HostMaxHeight();
        const int fps = m_settingsViewModel.HostMaxFps(), bitrate = static_cast<int>(m_settingsViewModel.HostMaxBitrate());
        const bool limits = m_settingsViewModel.HostLimitVideoRates(), fixed = m_settingsViewModel.HostFixedFrameRate();
        if (codec == m_settingsModel.HostCodec && encoder == m_settingsModel.HostEncoderMode &&
            width == m_settingsModel.HostMaxWidth && height == m_settingsModel.HostMaxHeight &&
            fps == m_settingsModel.HostMaxFps && bitrate == m_settingsModel.HostMaxBitrateKbps &&
            limits == m_settingsModel.HostLimitVideoRates && fixed == m_settingsModel.HostFixedFrameRate) return;
        const auto restore = [this]
        {
            m_restoringHostVideoPreferences = true;
            const auto reset = wil::scope_exit([this] { m_restoringHostVideoPreferences = false; });
            m_settingsViewModel.HostCodecIndex(static_cast<int32_t>(m_settingsModel.HostCodec));
            m_settingsViewModel.HostEncoderIndex(static_cast<int32_t>(m_settingsModel.HostEncoderMode));
            m_settingsViewModel.SetHostResolution(m_settingsModel.HostMaxWidth, m_settingsModel.HostMaxHeight);
            m_settingsViewModel.HostMaxFps(m_settingsModel.HostMaxFps);
            m_settingsViewModel.HostMaxBitrate(m_settingsModel.HostMaxBitrateKbps);
            m_settingsViewModel.HostLimitVideoRates(m_settingsModel.HostLimitVideoRates);
            m_settingsViewModel.HostFixedFrameRate(m_settingsModel.HostFixedFrameRate);
        };
        if ((m_remoteSessions && m_remoteSessions->IsHostStreaming()) || ::Osmium::Core::IsServiceHostStreaming())
        {
            restore();
            return;
        }
        try
        {
            const ::Osmium::Core::SettingsService service(::Osmium::Core::ExecutableDirectory());
            ::Osmium::Core::OsmiumSettings settings = service.ReadSettings();
            settings.HostCodec = codec;
            settings.HostEncoderMode = encoder;
            settings.HostMaxWidth = width;
            settings.HostMaxHeight = height;
            settings.HostMaxFps = fps;
            settings.HostMaxBitrateKbps = bitrate;
            settings.HostLimitVideoRates = limits;
            settings.HostFixedFrameRate = fixed;
            service.SaveSettings(settings);
            m_settingsModel.HostCodec = codec;
            m_settingsModel.HostEncoderMode = encoder;
            m_settingsModel.HostMaxWidth = width;
            m_settingsModel.HostMaxHeight = height;
            m_settingsModel.HostMaxFps = fps;
            m_settingsModel.HostMaxBitrateKbps = bitrate;
            m_settingsModel.HostLimitVideoRates = limits;
            m_settingsModel.HostFixedFrameRate = fixed;
            if (m_remoteSessions)
            {
                try { m_remoteSessions->UpdateSettings(settings); }
                catch (...) { if (m_logging) m_logging->Warn("Could not update host video preferences"); }
            }
        }
        catch (const ::winrt::hresult_error& error)
        {
            restore();
            ShowErrorDialog(error.message());
        }
        catch (const std::exception& error)
        {
            restore();
            ShowErrorDialog(::winrt::to_hstring(error.what()));
        }
    }

    void App::SaveHostDisplayBehavior()
    {
        if (!m_identityInitialized || m_exiting) return;
        const auto previous = m_settingsModel.HostDisplayBehaviorMode;
        const auto mode = static_cast<::Osmium::Core::HostDisplayBehavior>(
            std::clamp(m_settingsViewModel.HostDisplayBehaviorIndex(), 0, 4));
        if (mode == previous) return;
        if ((m_remoteSessions && m_remoteSessions->IsHostStreaming()) || ::Osmium::Core::IsServiceHostStreaming())
        {
            m_settingsViewModel.HostDisplayBehaviorIndex(static_cast<std::int32_t>(previous));
            return;
        }

        try
        {
            const ::Osmium::Core::SettingsService service(::Osmium::Core::ExecutableDirectory());
            auto settings = service.ReadSettings();
            settings.HostDisplayBehaviorMode = mode;
            service.SaveSettings(settings);
            m_settingsModel.HostDisplayBehaviorMode = mode;
            if (m_remoteSessions)
            {
                try
                {
                    m_remoteSessions->UpdateSettings(settings);
                }
                catch (...)
                {
                    if (m_logging) m_logging->Warn("Could not update the remote session host display behavior");
                }
            }
        }
        catch (...)
        {
            m_settingsViewModel.HostDisplayBehaviorIndex(static_cast<std::int32_t>(previous));
            ShowErrorDialog(::Osmium::Core::LocalizationService::GetString(L"Settings_HostDisplayBehaviorSaveFailed"));
        }
    }

}
