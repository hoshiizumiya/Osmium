module;

#include <windows.h>
#include <shlobj.h>
#include "XamlWorkaround.h"
#include "UI/Xaml/View/Pages/FileTransferPage.xaml.h"

module Osmium.App;

import winrt.Microsoft.Windows.Storage.Pickers;
import winrt.Microsoft.UI.Xaml;
import Osmium.Core.AuxTransferDelivery;
import Osmium.Core.FileWorkspaceQueue;
import Osmium.Core.FileWorkspaceStorage;
import Osmium.Core.LocalizationService;
import Osmium.Core.RemoteSessionCoordinator;
import Osmium.Core.SettingsService;
import Osmium.Core.Engine;
import Osmium.Core.DeviceIdentity;
import Osmium.Core.FileWorkspacePaths;

namespace winrt::Osmium::implementation
{
    std::wstring App::WorkspaceChildPath(std::wstring_view parent, std::wstring_view child)
    {
        if (parent.empty()) return std::wstring(child);
        if (child.empty()) return std::wstring(parent);
        auto path = std::wstring(parent);
        if (!path.ends_with(L'/') && !path.ends_with(L'\\')) path += L'/';
        path += child;
        return path;
    }

    namespace
    {
        std::wstring TransferSize(std::int64_t size);

        winrt::Osmium::ViewModels::FileTransferEntryRow MakeWorkspaceEntry(::Osmium::Core::WorkspaceEntry const& entry)
        {
            std::wstring modified = L"—";
            try
            {
                const auto time = std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{entry.Modified}};
                modified = std::format(L"{:%Y-%m-%d %H:%M}", std::chrono::floor<std::chrono::minutes>(std::chrono::current_zone()->to_local(time)));
            }
            catch (...) {}
            return {hstring(entry.Name), entry.Directory, hstring(entry.Directory ? L"—" : TransferSize(entry.Size)), hstring(modified)};
        }

        std::filesystem::path KnownLocalFolder(REFKNOWNFOLDERID id)
        {
            PWSTR raw{};
            const auto result = SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw);
            const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> folder(raw, CoTaskMemFree);
            return SUCCEEDED(result) && folder ? std::filesystem::path(folder.get()) : std::filesystem::path{};
        }
    }

    void App::ResetWorkspaceListing()
    {
        m_fileTransferViewModel.WorkspaceRevision(++m_workspaceBrowseRevision);
        m_workspaceLoading = false;
        m_workspaceCanUpload = false;
        m_workspaceCanDownload = false;
        m_workspaceListingSession.clear();
        m_workspaceListedPath.clear();
        m_workspaceParent.reset();
        m_workspacePageOffsets.clear();
        m_workspaceNextOffset.reset();
        m_workspaceEntryTypes.clear();
        m_fileTransferViewModel.SelectedWorkspaceEntries(nullptr);
        m_fileTransferViewModel.SelectedRemoteNames().Clear();
        m_fileTransferViewModel.WorkspaceEntries().Clear();
        UpdateWorkspacePaging();
    }

    std::wstring App::CurrentWorkspaceSessionId() const
    {
        if (!m_remoteSessions || m_exiting) return {};
        if (!m_workspaceTargetDeviceId.empty() &&
            (!m_account || !m_account->IsLoggedIn() || m_account->IsLocked() || m_quickLaunchSigningOut)) return {};
        if (!m_workspaceWindow || m_workspaceConnectionId.empty()) return {};
        const auto ready = m_remoteSessions->WorkspaceSessionId(m_workspaceTargetDeviceId);
        return ready == m_workspaceConnectionId ? ready : std::wstring{};
    }

    bool App::CanBrowseWorkspace(std::wstring_view sessionId) const
    {
        return !sessionId.empty() && sessionId == CurrentWorkspaceSessionId();
    }

    bool App::CanUploadWorkspace(std::wstring_view sessionId) const
    {
        if (sessionId.empty() || m_workspaceLoading || sessionId != m_workspaceListingSession ||
            std::wstring_view(m_fileTransferViewModel.WorkspaceRemotePath()) != m_workspaceListedPath || !m_workspaceCanUpload) return false;
        return CanBrowseWorkspace(sessionId);
    }

    bool App::CanDownloadWorkspace(std::wstring_view sessionId) const
    {
        if (sessionId.empty() || m_workspaceLoading || sessionId != m_workspaceListingSession ||
            std::wstring_view(m_fileTransferViewModel.WorkspaceRemotePath()) != m_workspaceListedPath || !m_workspaceCanDownload) return false;
        return CanBrowseWorkspace(sessionId);
    }

    void App::OpenPeerFileWorkspace(std::wstring_view deviceId, std::wstring_view name)
    {
        const auto target = ::Osmium::Core::DeviceIdentity::NormalizeDeviceId(deviceId);
        if (target.empty()) return;
        if (m_workspaceWindow && m_workspaceTargetDeviceId == target)
        {
            m_workspaceWindow.Activate();
            return;
        }
        if (m_workspaceWindow) m_workspaceWindow.Close();
        m_workspaceTargetDeviceId = target;
        m_workspaceTargetName = name;
        m_workspaceConnectionFailed = false;
        ResetWorkspaceListing();
        m_fileTransferViewModel.WorkspaceRemotePath(L"");
        m_fileTransferViewModel.WorkspaceUploadPath(L"");
        m_fileTransferViewModel.WorkspaceUploadFiles().Clear();
        m_fileTransferViewModel.WorkspaceNewFolder(L"");
        m_fileTransferViewModel.WorkspaceStatus(L"");

        m_workspaceWindow = winrt::Microsoft::UI::Xaml::Window();
        const auto title = ::Osmium::Core::LocalizationService::GetString(L"Xaml_FileTransfer_Title_Text/Text");
        m_workspaceWindow.Title(title.empty() ? std::wstring(name) : title + L" · " + std::wstring(name));
        using Page = winrt::Osmium::UI::Xaml::View::Pages::implementation::FileTransferPage;
        m_workspaceWindow.Content(winrt::make<Page>(m_fileTransferViewModel));
        ApplyThemeToWindow(m_workspaceWindow);
        m_workspaceWindow.Closed([weak = get_weak()](auto const& sender, auto const&)
        {
            if (auto app = weak.get(); app && sender.template try_as<winrt::Microsoft::UI::Xaml::Window>() == app->m_workspaceWindow)
            {
                auto id = std::exchange(app->m_workspaceConnectionId, {});
                app->m_workspaceWindow = nullptr;
                app->m_workspaceTargetDeviceId.clear();
                app->m_workspaceTargetName.clear();
                app->m_workspaceObservedSession.clear();
                app->m_fileTransferViewModel.RemoteVolumes().Clear();
                app->m_workspaceAttempted = false;
                app->m_workspaceConnectionFailed = false;
                app->m_workspaceConnecting = false;
                app->ResetWorkspaceListing();
                if (!id.empty() && app->m_remoteSessions) app->m_remoteSessions->Cancel(id);
            }
        });
        m_workspaceWindow.Activate();
        ConnectWorkspace();
    }

    winrt::fire_and_forget App::ConnectWorkspace()
    {
        if (m_exiting || !m_workspaceWindow || m_workspaceTargetDeviceId.empty() ||
            m_workspaceConnecting || !m_workspaceConnectionId.empty()) co_return;
        if (!m_remoteSessions || !m_signaling || !m_signaling->IsConnected())
        {
            m_workspaceConnectionFailed = true;
            m_workspaceConnectionError = ::Osmium::Core::LocalizationService::GetString(L"Conn_Offline");
            RefreshWorkspaceConnection();
            co_return;
        }

        const auto lifetime = get_strong();
        const auto window = m_workspaceWindow;
        const auto target = m_workspaceTargetDeviceId;
        const winrt::apartment_context uiThread;
        m_workspaceConnecting = true;
        m_workspaceConnectionFailed = false;
        m_workspaceConnectionError.clear();
        RefreshWorkspaceConnection();

        ::Osmium::Core::RemoteConnectResult result;
        try
        {
            co_await winrt::resume_background();
            result = m_remoteSessions->Connect(target, {}, false, false, true, true);
        }
        catch (...) {}

        try { co_await uiThread; }
        catch (...)
        {
            if (result.accepted) m_remoteSessions->Cancel(result.sessionId);
            co_return;
        }
        if (m_exiting || m_workspaceWindow != window)
        {
            if (result.accepted) m_remoteSessions->Cancel(result.sessionId);
            co_return;
        }
        m_workspaceConnecting = false;
        m_workspaceConnectionFailed = !result.accepted || !m_remoteSessions->HasClientSession(result.sessionId);
        if (!m_workspaceConnectionFailed) m_workspaceConnectionId = result.sessionId;
        else if (!result.accepted) m_workspaceConnectionError = result.message;
        RefreshWorkspaceConnection();
    }

    winrt::Microsoft::UI::WindowId App::WorkspacePickerWindow() const
    {
        return m_workspaceWindow ? m_workspaceWindow.AppWindow().Id() : m_window.AppWindow().Id();
    }

    void App::RefreshWorkspaceConnection()
    {
        using ::Osmium::Core::LocalizationService;
        const auto sessionId = CurrentWorkspaceSessionId();
        if (sessionId != m_workspaceObservedSession)
        {
            m_workspaceObservedSession = sessionId;
            m_fileTransferViewModel.RemoteVolumes().Clear();
            m_workspaceAttempted = false;
            ResetWorkspaceListing();
            m_fileTransferViewModel.WorkspaceRemotePath(L"");
            m_fileTransferViewModel.WorkspaceStatus(L"");
        }

        const bool targeted = static_cast<bool>(m_workspaceWindow);
        const auto& deviceName = m_workspaceTargetName;
        std::wstring label;
        if (targeted && !deviceName.empty())
        {
            const std::array args{deviceName};
            label = LocalizationService::Format(L"FileTransfer_RemoteTitleFmt", args);
        }
        const bool ready = CanBrowseWorkspace(sessionId);
        const bool canEnable = targeted && m_workspaceConnectionFailed;
        const auto status = ready ? L"FileTransfer_Connected" : canEnable ? L"FileTransfer_ChannelUnavailable" :
            targeted ? L"FileTransfer_Connecting" : L"FileTransfer_ConnectFirst";

        if (!ready)
        {
            m_workspaceAttempted = false;
            if (m_workspaceLoading || !m_workspaceListingSession.empty()) ResetWorkspaceListing();
        }
        const bool canBrowse = ready && !m_workspaceLoading;
        const bool canUpload = canBrowse && !m_workspacePreparingUploads && CanUploadWorkspace(sessionId);
        const auto selection = m_fileTransferViewModel.SelectedWorkspaceEntries();
        bool canOpen{};
        if (canBrowse && selection && sessionId == m_workspaceListingSession &&
            std::wstring_view(m_fileTransferViewModel.WorkspaceRemotePath()) == m_workspaceListedPath)
        {
            const auto found = m_workspaceEntryTypes.find(std::wstring(selection.Name()));
            canOpen = found != m_workspaceEntryTypes.end() && (found->second.first || (!m_localWorkspaceReading && !m_localWorkspacePath.empty() && CanDownloadWorkspace(sessionId)));
        }

        const auto statusText = canEnable && !m_workspaceConnectionError.empty()
            ? m_workspaceConnectionError : LocalizationService::GetString(status);
        m_fileTransferViewModel.UpdateWorkspaceAccess(label, statusText, targeted, canEnable, canBrowse, canUpload, canOpen);
        UpdateWorkspacePaging();
        if ((m_workspaceWindow || m_window.SelectedSection() == L"FileTransfer") && !m_localWorkspaceInitialized)
        {
            m_localWorkspaceInitialized = true;
            std::vector<hstring> volumes;
            for (auto const& volume : ::Osmium::Core::AvailableWorkspaceVolumes()) volumes.emplace_back(volume.native());
            m_fileTransferViewModel.LocalVolumes().ReplaceAll(volumes);
            try
            {
                auto path = KnownLocalFolder(FOLDERID_Profile);
                if (!path.empty()) ReadLocalWorkspace(std::move(path));
                else m_localWorkspaceStatus = LocalizationService::GetString(L"FileTransfer_LocalReadFailed");
            }
            catch (...) { m_localWorkspaceStatus = LocalizationService::GetString(L"FileTransfer_LocalReadFailed"); }
        }
        RefreshLocalWorkspaceAccess();
        if (ready && !m_workspaceAttempted && !m_workspaceLoading && (m_workspaceWindow || m_window.SelectedSection() == L"FileTransfer"))
        {
            m_workspaceAttempted = true;
            RefreshWorkspace();
        }
    }

    void App::UpdateWorkspacePaging()
    {
        if (m_workspacePageOffsets.empty())
        {
            m_fileTransferViewModel.UpdateRemotePaging(L"", false, false, false);
            return;
        }
        const std::array arguments{ std::to_wstring(m_workspacePageOffsets.size()) };
        const auto label = ::Osmium::Core::LocalizationService::Format(L"FileTransfer_RemotePageFmt", arguments);
        const bool canPage = m_fileTransferViewModel.CanBrowse() && !m_workspaceLoading &&
            std::wstring_view(m_fileTransferViewModel.WorkspaceRemotePath()) == m_workspaceListedPath;
        m_fileTransferViewModel.UpdateRemotePaging(label, canPage && m_workspacePageOffsets.size() > 1,
            canPage && m_workspaceNextOffset.has_value(), canPage && m_workspaceParent.has_value());
    }

    void App::ChangeWorkspacePage(bool next)
    {
        if (next ? !m_fileTransferViewModel.CanGoToNextRemotePage() : !m_fileTransferViewModel.CanGoToPreviousRemotePage()) return;
        auto offsets = m_workspacePageOffsets;
        if (next) offsets.push_back(*m_workspaceNextOffset);
        else offsets.pop_back();
        RefreshWorkspace(std::move(offsets));
    }

    winrt::fire_and_forget App::RefreshWorkspace(std::vector<int> offsets)
    {
        using ::Osmium::Core::LocalizationService;
        auto lifetime = get_strong();
        const auto sessionId = CurrentWorkspaceSessionId();
        if (!CanBrowseWorkspace(sessionId) || m_workspaceLoading)
        {
            if (!m_workspaceLoading) m_fileTransferViewModel.WorkspaceStatus(LocalizationService::GetString(sessionId.empty() ? L"FileTransfer_ConnectFirst" : L"FileTransfer_TransferDenied"));
            co_return;
        }

        const auto path = std::wstring(m_fileTransferViewModel.WorkspaceRemotePath());
        if (offsets.empty() || sessionId != m_workspaceListingSession || path != m_workspaceListedPath)
        {
            ResetWorkspaceListing();
            offsets = { 0 };
        }
        m_workspaceAttempted = true;
        m_workspaceLoading = true;
        const auto revision = ++m_workspaceBrowseRevision;
        m_fileTransferViewModel.WorkspaceRevision(revision);
        m_fileTransferViewModel.UpdateWorkspaceAccess(m_fileTransferViewModel.TargetLabel(), m_fileTransferViewModel.ConnectionStatus(), !m_workspaceTargetDeviceId.empty(), false, false, false, false);
        m_fileTransferViewModel.UpdateRemotePaging(m_fileTransferViewModel.RemotePageLabel(), false, false, false);
        m_fileTransferViewModel.WorkspaceStatus(LocalizationService::GetString(L"FileTransfer_RemoteLoading"));
        const winrt::apartment_context uiThread;
        co_await winrt::resume_background();

        std::optional<::Osmium::Core::WorkspaceFolderPage> page;
        try
        {
            page = m_remoteSessions->ListWorkspace(sessionId, path, offsets.back());
        }
        catch (...)
        {
        }

        co_await uiThread;
        if (m_exiting || revision != m_workspaceBrowseRevision) co_return;
        m_workspaceLoading = false;
        if (CurrentWorkspaceSessionId() != sessionId || !CanBrowseWorkspace(sessionId))
        {
            ResetWorkspaceListing();
            m_fileTransferViewModel.WorkspaceStatus(LocalizationService::GetString(L"FileTransfer_DirectDisconnected"));
            co_return;
        }
        if (std::wstring_view(m_fileTransferViewModel.WorkspaceRemotePath()) != path)
        {
            ResetWorkspaceListing();
            m_fileTransferViewModel.WorkspaceStatus(L"");
            co_return;
        }
        if (!page)
        {
            ResetWorkspaceListing();
            RefreshWorkspaceConnection();
            m_fileTransferViewModel.WorkspaceStatus(LocalizationService::GetString(L"FileTransfer_RemoteReadFailed"));
            co_return;
        }

        m_workspaceListingSession = sessionId;
        m_workspaceCanUpload = page->CanUpload;
        m_workspaceCanDownload = page->CanDownload;
        m_workspaceListedPath = page->Path;
        m_workspaceParent = page->Parent;
        if (!page->Volumes.empty())
        {
            std::vector<hstring> volumes;
            for (auto const& volume : page->Volumes) volumes.emplace_back(volume.second);
            m_fileTransferViewModel.RemoteVolumes().ReplaceAll(volumes);
        }
        m_workspaceNextOffset = page->Next && *page->Next > offsets.back() ? page->Next : std::nullopt;
        m_workspacePageOffsets = std::move(offsets);
        m_fileTransferViewModel.WorkspaceRemotePath(page->Path);
        m_fileTransferViewModel.SelectedWorkspaceEntries(nullptr);
        m_fileTransferViewModel.SelectedRemoteNames().Clear();
        m_workspaceEntryTypes.clear();
        std::vector<winrt::Osmium::ViewModels::FileTransferEntryRow> entries;
        entries.reserve(page->Entries.size());
        for (auto const& entry : page->Entries)
        {
            m_workspaceEntryTypes[entry.Name] = { entry.Directory, entry.Size };
            entries.push_back(MakeWorkspaceEntry(entry));
        }
        m_fileTransferViewModel.WorkspaceEntries().ReplaceAll(entries);
        RefreshWorkspaceConnection();
        m_fileTransferViewModel.WorkspaceStatus(LocalizationService::GetString(page->CanUpload || page->CanDownload
            ? L"FileTransfer_RemoteFolderLoaded" : L"FileTransfer_TransferDenied"));
    }

    void App::OpenWorkspaceSelection()
    {
        const auto item = m_fileTransferViewModel.SelectedWorkspaceEntries();
        const auto sessionId = CurrentWorkspaceSessionId();
        if (!item || !CanBrowseWorkspace(sessionId) || m_workspaceLoading || sessionId != m_workspaceListingSession ||
            std::wstring_view(m_fileTransferViewModel.WorkspaceRemotePath()) != m_workspaceListedPath) return;

        const auto name = std::wstring(item.Name());
        const auto found = m_workspaceEntryTypes.find(name);
        if (found == m_workspaceEntryTypes.end()) return;
        if (found->second.first)
        {
            m_fileTransferViewModel.WorkspaceRemotePath(WorkspaceChildPath(m_workspaceListedPath, name));
            RefreshWorkspace();
        }
        else DownloadWorkspaceSelection();
    }

    void App::DownloadWorkspaceSelection()
    {
        using ::Osmium::Core::LocalizationService;
        const auto sessionId = CurrentWorkspaceSessionId();
        if (!CanDownloadWorkspace(sessionId) || m_localWorkspaceReading || m_localWorkspacePath.empty()) return;
        std::vector<::Osmium::Core::WorkspaceEntry> entries;
        for (auto const& selected : m_fileTransferViewModel.SelectedRemoteNames())
        {
            const auto name = std::wstring(selected);
            const auto found = m_workspaceEntryTypes.find(name);
            if (found != m_workspaceEntryTypes.end() && !found->second.first)
                entries.push_back({name, false, found->second.second, 0});
        }
        if (entries.empty()) return;
        try
        {
            auto jobs = ::Osmium::Core::BuildWorkspaceDownloadPlan(entries, m_workspaceListedPath, m_localWorkspacePath,
                static_cast<std::int64_t>(m_settingsModel.FileTransferMaxSizeMb) * 1024 * 1024);
            if (!m_fileWorkspaceQueue) throw std::runtime_error("File transfer queue is unavailable");
            for (auto& job : jobs) job.SessionId = sessionId;
            m_fileWorkspaceQueue->Enqueue(jobs);
            m_fileTransferViewModel.WorkspaceStatus(LocalizationService::GetString(L"FileTransfer_Queued"));
            RefreshFileWorkspaceQueue();
        }
        catch (...)
        {
            m_fileTransferViewModel.WorkspaceStatus(LocalizationService::GetString(L"FileTransfer_DestinationUnavailable"));
        }
    }

    void App::RefreshLocalWorkspaceAccess()
    {
        auto const selection = m_fileTransferViewModel.SelectedLocalNames();
        bool canOpen{};
        if (!m_localWorkspaceReading && selection.Size() == 1)
        {
            const auto found = m_localWorkspaceEntryTypes.find(std::wstring(selection.GetAt(0)));
            canOpen = found != m_localWorkspaceEntryTypes.end() && found->second;
        }
        bool canDownload{};
        if (!m_localWorkspaceReading && !m_localWorkspacePath.empty() && CanDownloadWorkspace(CurrentWorkspaceSessionId()))
        {
            for (auto const& name : m_fileTransferViewModel.SelectedRemoteNames())
            {
                const auto found = m_workspaceEntryTypes.find(std::wstring(name));
                if (found != m_workspaceEntryTypes.end() && !found->second.first) { canDownload = true; break; }
            }
        }
        const auto parent = m_localWorkspacePath.parent_path();
        m_fileTransferViewModel.UpdateLocalAccess(m_localWorkspacePath.native(), m_localWorkspaceStatus, canOpen,
            !m_localWorkspaceReading && !parent.empty() && parent != m_localWorkspacePath,
            !m_localWorkspaceReading && !m_workspacePreparingUploads && m_fileTransferViewModel.CanUpload() && selection.Size() > 0, canDownload);
    }

    winrt::fire_and_forget App::ReadLocalWorkspace(std::filesystem::path path)
    {
        using ::Osmium::Core::LocalizationService;
        auto lifetime = get_strong();
        if (path.empty() || m_exiting) co_return;
        const auto revision = ++m_localWorkspaceReadRevision;
        m_localWorkspaceReading = true;
        m_localWorkspaceStatus = LocalizationService::GetString(L"FileTransfer_ReadingLocalFolder");
        RefreshLocalWorkspaceAccess();
        const winrt::apartment_context uiThread;
        co_await winrt::resume_background();
        std::optional<std::vector<::Osmium::Core::WorkspaceEntry>> entries;
        try { entries = ::Osmium::Core::ReadWorkspaceDirectory(path); }
        catch (...) {}
        co_await uiThread;
        if (m_exiting || revision != m_localWorkspaceReadRevision) co_return;
        m_localWorkspaceReading = false;
        if (!entries)
        {
            m_localWorkspaceStatus = LocalizationService::GetString(L"FileTransfer_LocalReadFailed");
            RefreshLocalWorkspaceAccess();
            co_return;
        }
        m_localWorkspacePath = std::move(path);
        m_localWorkspaceEntryTypes.clear();
        m_fileTransferViewModel.SelectedLocalNames().Clear();
        std::vector<winrt::Osmium::ViewModels::FileTransferEntryRow> rows;
        rows.reserve(entries->size());
        for (auto const& entry : *entries)
        {
            m_localWorkspaceEntryTypes[entry.Name] = entry.Directory;
            rows.push_back(MakeWorkspaceEntry(entry));
        }
        m_fileTransferViewModel.LocalEntries().ReplaceAll(rows);
        m_localWorkspaceStatus = rows.empty() ? hstring(LocalizationService::GetString(L"FileTransfer_EmptyFolder")) : hstring{};
        RefreshLocalWorkspaceAccess();
    }

    winrt::fire_and_forget App::ChooseLocalWorkspaceFolder()
    {
        auto lifetime = get_strong();
        try
        {
            winrt::Microsoft::Windows::Storage::Pickers::FolderPicker picker{WorkspacePickerWindow()};
            const auto selected = co_await picker.PickSingleFolderAsync();
            if (selected && !m_exiting) ReadLocalWorkspace(std::filesystem::path(selected.Path().c_str()));
        }
        catch (...)
        {
            if (!m_exiting)
            {
                m_localWorkspaceStatus = ::Osmium::Core::LocalizationService::GetString(L"FileTransfer_FolderPickerFailed");
                RefreshLocalWorkspaceAccess();
            }
        }
    }

    void App::OpenLocalWorkspaceSelection()
    {
        const auto selection = m_fileTransferViewModel.SelectedLocalNames();
        if (m_localWorkspaceReading || selection.Size() != 1) return;
        const auto name = std::wstring(selection.GetAt(0));
        const auto found = m_localWorkspaceEntryTypes.find(name);
        if (found != m_localWorkspaceEntryTypes.end() && found->second) ReadLocalWorkspace(m_localWorkspacePath / name);
    }

    void App::UploadLocalWorkspaceSelection()
    {
        if (m_localWorkspaceReading || m_localWorkspacePath.empty()) return;
        std::vector<std::filesystem::path> sources;
        for (auto const& selected : m_fileTransferViewModel.SelectedLocalNames())
        {
            const auto name = std::wstring(selected);
            if (m_localWorkspaceEntryTypes.contains(name)) sources.emplace_back(m_localWorkspacePath / name);
        }
        QueueWorkspaceUpload(std::move(sources));
    }

    winrt::fire_and_forget App::CreateWorkspaceFolder()
    {
        auto lifetime = get_strong();
        const auto sessionId = CurrentWorkspaceSessionId();
        if (!CanUploadWorkspace(sessionId))
        {
            m_fileTransferViewModel.WorkspaceStatus(::Osmium::Core::LocalizationService::GetString(L"FileTransfer_ChooseDestination"));
            co_return;
        }
        const auto name = m_fileTransferViewModel.WorkspaceNewFolder();
        if (!::Osmium::Core::IsPortableWorkspaceName(name))
        {
            m_fileTransferViewModel.WorkspaceStatus(::Osmium::Core::LocalizationService::GetString(L"FileTransfer_InvalidFolderName"));
            co_return;
        }
        const auto path = WorkspaceChildPath(m_workspaceListedPath, name);
        m_fileTransferViewModel.WorkspaceStatus(::Osmium::Core::LocalizationService::GetString(L"Ui_StateCreatingFolder"));
        const winrt::apartment_context uiThread;
        co_await winrt::resume_background();

        hstring error;
        try
        {
            m_remoteSessions->CreateWorkspaceFolderRemote(sessionId, path);
        }
        catch (std::exception const& exception)
        {
            error = winrt::to_hstring(exception.what());
        }
        catch (...)
        {
            error = L"Folder creation failed.";
        }

        co_await uiThread;
        if (m_exiting || CurrentWorkspaceSessionId() != sessionId) co_return;
        if (!error.empty())
        {
            m_fileTransferViewModel.WorkspaceStatus(error);
            co_return;
        }
        if (m_fileTransferViewModel.WorkspaceNewFolder() == name) m_fileTransferViewModel.WorkspaceNewFolder(L"");
        RefreshWorkspace();
    }

    void App::OpenWorkspaceParent()
    {
        if (m_workspaceLoading || !CanBrowseWorkspace(CurrentWorkspaceSessionId())) return;
        if (!m_workspaceParent) return;
        m_fileTransferViewModel.WorkspaceRemotePath(*m_workspaceParent);
        RefreshWorkspace();
    }

    winrt::fire_and_forget App::ChooseWorkspaceFile()
    {
        auto lifetime = get_strong();
        try
        {
            winrt::Microsoft::Windows::Storage::Pickers::FileOpenPicker picker{ WorkspacePickerWindow() };
            picker.FileTypeFilter().Append(L"*");
            const auto selected = co_await picker.PickSingleFileAsync();
            if (selected && !m_exiting) m_fileTransferViewModel.WorkspaceUploadPath(selected.Path());
        }
        catch (winrt::hresult_error const& error)
        {
            if (!m_exiting) m_fileTransferViewModel.WorkspaceStatus(error.message());
        }
    }

    winrt::fire_and_forget App::ChooseWorkspaceFiles()
    {
        auto lifetime = get_strong();
        try
        {
            winrt::Microsoft::Windows::Storage::Pickers::FileOpenPicker picker{ WorkspacePickerWindow() };
            picker.FileTypeFilter().Append(L"*");
            const auto selection = co_await picker.PickMultipleFilesAsync();
            if (!selection || selection.Size() == 0 || m_exiting) co_return;
            std::vector<hstring> paths;
            paths.reserve(selection.Size());
            for (auto const& file : selection) paths.push_back(file.Path());
            m_fileTransferViewModel.WorkspaceUploadFiles().ReplaceAll(paths);
        }
        catch (winrt::hresult_error const& error)
        {
            if (!m_exiting) m_fileTransferViewModel.WorkspaceStatus(error.message());
        }
    }

    void App::UploadWorkspaceFile()
    {
        QueueWorkspaceUpload({std::filesystem::path(m_fileTransferViewModel.WorkspaceUploadPath().c_str())});
    }

    void App::UploadChosenWorkspaceFiles()
    {
        std::vector<std::filesystem::path> sources;
        for (auto const& path : m_fileTransferViewModel.WorkspaceUploadFiles()) sources.emplace_back(path.c_str());
        QueueWorkspaceUpload(std::move(sources));
    }

    winrt::fire_and_forget App::QueueWorkspaceUpload(std::vector<std::filesystem::path> sources)
    {
        using ::Osmium::Core::LocalizationService;
        auto lifetime = get_strong();
        const auto sessionId = CurrentWorkspaceSessionId();
        if (m_workspacePreparingUploads) co_return;
        if (!CanUploadWorkspace(sessionId))
        {
            m_fileTransferViewModel.WorkspaceStatus(LocalizationService::GetString(L"FileTransfer_ChooseDestination"));
            co_return;
        }
        if (sources.empty() || sources.front().empty())
        {
            m_fileTransferViewModel.WorkspaceStatus(LocalizationService::GetString(L"FileTransfer_NoTransferableFiles"));
            co_return;
        }

        const auto path = m_workspaceListedPath;
        const auto revision = m_workspaceBrowseRevision;
        const auto maximum = static_cast<std::int64_t>(m_settingsModel.FileTransferMaxSizeMb) * 1024 * 1024;
        m_workspacePreparingUploads = true;
        m_fileTransferViewModel.WorkspaceStatus(LocalizationService::GetString(L"FileTransfer_ReadingUploadFiles"));
        RefreshWorkspaceConnection();
        const winrt::apartment_context uiThread;
        co_await winrt::resume_background();
        std::vector<::Osmium::Core::FileJobInput> jobs;
        try { jobs = ::Osmium::Core::BuildWorkspaceUploadPlan(sources, path, maximum); }
        catch (...) {}
        co_await uiThread;
        m_workspacePreparingUploads = false;
        if (m_exiting) co_return;
        RefreshWorkspaceConnection();
        if (revision != m_workspaceBrowseRevision || CurrentWorkspaceSessionId() != sessionId || path != m_workspaceListedPath || !CanUploadWorkspace(sessionId))
            co_return;
        if (jobs.empty() || !m_fileWorkspaceQueue)
        {
            m_fileTransferViewModel.WorkspaceStatus(LocalizationService::GetString(L"FileTransfer_SelectedFilesReadFailed"));
            co_return;
        }
        for (auto& job : jobs) job.SessionId = sessionId;
        m_fileWorkspaceQueue->Enqueue(jobs);
        m_fileTransferViewModel.WorkspaceStatus(LocalizationService::GetString(L"FileTransfer_Queued"));
        RefreshFileWorkspaceQueue();
    }

    namespace
    {
        using ::Osmium::Core::FileJobSnapshot;
        using ::Osmium::Core::FileJobState;
        using ::Osmium::Core::LocalizationService;

        double TransferPercentage(long double bytes, long double total, bool complete)
        {
            return complete ? 100.0 : total <= 0 ? 0.0 : static_cast<double>(std::clamp(100 * bytes / total, 0.0L, 99.99L));
        }

        std::wstring TransferSize(std::int64_t size)
        {
            if (size >= 1'000'000'000'000LL) return std::format(L"{:.2f} TB", size / 1e12);
            if (size >= 1'000'000'000LL) return std::format(L"{:.2f} GB", size / 1e9);
            if (size >= 1'000'000LL) return std::format(L"{:.2f} MB", size / 1e6);
            if (size >= 1'000LL) return std::format(L"{:.2f} KB", size / 1e3);
            return std::format(L"{} B", size);
        }

        std::wstring TransferSpeed(double speed, long double remaining)
        {
            std::wstring time = L"—";
            if (speed >= 1 && remaining > 0)
            {
                const auto seconds = static_cast<int64_t>(std::min(remaining / speed, 365.0L * 24 * 3600));
                if (seconds >= 86400)
                {
                    const std::array args{std::to_wstring((seconds + 86399) / 86400)};
                    time = LocalizationService::Format(L"FileTransfer_DurationDaysFmt", args);
                }
                else if (seconds >= 3600) time = std::format(L"{:02}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60);
                else time = std::format(L"{:02}:{:02}", seconds / 60, seconds % 60);
            }
            const std::array<std::wstring, 2> arguments{std::format(L"{:.2f}", speed / 1e6), time};
            return LocalizationService::Format(L"FileTransfer_SpeedAndEtaFmt", arguments);
        }

        std::wstring TransferStatus(FileJobSnapshot const& job)
        {
            switch (job.State)
            {
            case FileJobState::Queued: return LocalizationService::GetString(L"FileTransfer_Queued");
            case FileJobState::Transferring: return LocalizationService::GetString(job.CancellationRequested ? L"FileTransfer_Cancelling" :
                job.Bytes >= job.Size ? L"FileTransfer_WaitingForSave" : L"FileTransfer_Transferring");
            case FileJobState::Completed: return LocalizationService::GetString(L"FileTransfer_Saved");
            case FileJobState::Cancelled: return LocalizationService::GetString(L"FileTransfer_Cancelled");
            case FileJobState::Failed: break;
            }
            const auto code = job.Error.value_or(L"");
            if (code == L"direct" || code == L"session") return LocalizationService::GetString(L"FileTransfer_DirectDisconnected");
            if (code == L"unsupported") return LocalizationService::GetString(L"FileTransfer_UpdateRemote");
            if (code == L"denied") return LocalizationService::GetString(L"FileTransfer_TransferDenied");
            if (code == L"target") return LocalizationService::GetString(L"FileTransfer_DestinationUnavailable");
            if (code == L"source" || code == L"changed") return LocalizationService::GetString(L"FileTransfer_SourceUnavailable");
            if (code == L"size") return LocalizationService::GetString(L"FileTransfer_SizeRejected");
            if (code == L"busy") return LocalizationService::GetString(L"FileTransfer_RemoteQueueFull");
            if (code == L"timeout") return LocalizationService::GetString(L"FileTransfer_RemoteTimeout");
            return LocalizationService::GetString(L"FileTransfer_TransferFailed");
        }
    }

    void App::SaveFileTransferParallelism()
    {
        if (!m_identityInitialized || m_exiting || !m_fileTransferViewModel) return;
        const auto value = m_fileTransferViewModel.ParallelismIndex() + 1;
        if (value == m_settingsModel.ParallelFileTransfers) return;
        try
        {
            const ::Osmium::Core::SettingsService settings(::Osmium::Core::ExecutableDirectory());
            auto preferences = settings.ReadSettings();
            preferences.ParallelFileTransfers = value;
            settings.SaveSettings(preferences);
            m_settingsModel.ParallelFileTransfers = value;
            if (m_fileWorkspaceQueue) m_fileWorkspaceQueue->SetParallelism(value);
        }
        catch (...)
        {
            m_fileTransferViewModel.ParallelismIndex(std::clamp(m_settingsModel.ParallelFileTransfers, 1, ::Osmium::Core::FileWorkspaceQueue::MaxParallelFiles) - 1);
            m_fileTransferViewModel.WorkspaceStatus(LocalizationService::GetString(L"FileTransfer_SaveConcurrencyFailed"));
        }
    }

    void App::RefreshFileWorkspaceQueue()
    {
        if (m_remoteSessions && !m_workspaceConnectionId.empty())
            m_remoteSessions->ExpireWorkspaceHandshake(m_workspaceConnectionId);
        RefreshWorkspaceConnection();
        if (!m_fileWorkspaceQueue) return;
        const auto jobs = m_fileWorkspaceQueue->Snapshot();
        auto rows = m_fileTransferViewModel.TransferQueue();
        std::map<int64_t, winrt::Osmium::ViewModels::FileTransferJobRow> existing;
        std::set<int64_t> ids;
        for (auto const& job : jobs) ids.insert(job.Id);
        std::erase_if(m_workspaceSeenCompletedJobs, [&](auto id) { return !ids.contains(id); });
        for (uint32_t index = rows.Size(); index > 0; --index)
        {
            const auto row = rows.GetAt(index - 1);
            if (!ids.contains(row.Id())) rows.RemoveAt(index - 1);
            else existing.emplace(row.Id(), row);
        }

        const auto batch = jobs.empty() ? 0 : jobs.back().Batch;
        size_t count{}, completed{}, failed{}, cancelled{};
        long double total{}, sent{}, remaining{};
        double speed{};
        bool active{}, canCancel{};
        for (auto const& job : jobs)
        {
            const bool cancellable = job.Active() && !job.CancellationRequested;
            active |= job.Active();
            canCancel |= cancellable;
            const auto found = existing.find(job.Id);
            auto row = found == existing.end() ? winrt::Osmium::ViewModels::FileTransferJobRow(job.Id,
                hstring((job.Upload ? L"↑ " : L"↓ ") + job.Name)) : found->second;
            const auto bytes = std::clamp(job.Bytes, int64_t{}, std::max(int64_t{}, job.Size));
            const auto percent = TransferPercentage(static_cast<long double>(bytes), static_cast<long double>(job.Size), job.State == FileJobState::Completed);
            auto metrics = TransferStatus(job) + L" · " + TransferSize(bytes) + L" / " + TransferSize(job.Size);
            if (job.Active()) metrics += L" · " + TransferSpeed(job.Speed, static_cast<long double>(std::max(int64_t{}, job.Size - bytes)));
            row.Update(job.Source + L" → " + job.Destination, metrics, percent, std::format(L"{:.2f}%", percent), cancellable);
            if (found == existing.end()) rows.Append(row);

            if (job.Batch != batch) continue;
            ++count;
            completed += job.State == FileJobState::Completed;
            failed += job.State == FileJobState::Failed;
            cancelled += job.State == FileJobState::Cancelled;
            total += static_cast<long double>(std::max(int64_t{}, job.Size));
            sent += static_cast<long double>(bytes);
            if (job.Active())
            {
                remaining += static_cast<long double>(std::max(int64_t{}, job.Size - bytes));
                speed += job.Speed;
            }
        }
        const auto percent = TransferPercentage(sent, total, count != 0 && completed == count);
        m_fileTransferViewModel.UpdateBatch(percent, std::format(L"{:.2f}%", percent), canCancel, !active && !jobs.empty());
        const std::array counts{std::to_wstring(completed), std::to_wstring(count)};
        auto summary = LocalizationService::Format(L"FileTransfer_CompletedCountFmt", counts);
        if (failed)
        {
            const std::array args{std::to_wstring(failed)};
            summary += LocalizationService::Format(L"FileTransfer_FailedCountSuffixFmt", args);
        }
        if (cancelled)
        {
            const std::array args{std::to_wstring(cancelled)};
            summary += LocalizationService::Format(L"FileTransfer_CancelledCountSuffixFmt", args);
        }
        if (active) summary += L" · " + TransferSpeed(speed, remaining);
        m_fileTransferViewModel.FileTransferQueueStatus(jobs.empty() ? LocalizationService::GetString(L"FileTransfer_EmptyQueue") : summary);

        if (!active && (m_workspaceWindow || m_window.SelectedSection() == L"FileTransfer") &&
            !m_workspaceLoading && !m_workspacePreparingUploads && !m_localWorkspaceReading)
        {
            bool refreshLocal{}, refreshRemote{};
            const auto sessionId = CurrentWorkspaceSessionId();
            for (auto const& job : jobs)
            {
                if (job.State != FileJobState::Completed || !m_workspaceSeenCompletedJobs.insert(job.Id).second) continue;
                if (job.Upload)
                    refreshRemote |= !sessionId.empty() && job.SessionId == sessionId;
                else
                    refreshLocal |= !m_localWorkspacePath.empty() && std::filesystem::path(job.Destination).parent_path() == m_localWorkspacePath;
            }
            if (refreshLocal && m_fileTransferViewModel.SelectedLocalNames().Size() == 0)
                ReadLocalWorkspace(m_localWorkspacePath);
            if (refreshRemote && CanBrowseWorkspace(sessionId) &&
                m_fileTransferViewModel.SelectedRemoteNames().Size() == 0 &&
                std::wstring_view(m_fileTransferViewModel.WorkspaceRemotePath()) == m_workspaceListedPath)
                RefreshWorkspace(m_workspacePageOffsets);
        }
    }

    void App::HandleFileTransferAction(winrt::hstring const& action)
    {
        if (action == L"ConnectWorkspace") ConnectWorkspace();
        else if (const std::wstring_view command{action}; command.starts_with(L"GoRemote:"))
        {
            if (!CanBrowseWorkspace(CurrentWorkspaceSessionId())) return;
            m_fileTransferViewModel.WorkspaceRemotePath(command.substr(9));
            RefreshWorkspace();
        }
        else if (command.starts_with(L"GoLocal:"))
        {
            const std::filesystem::path path{command.substr(8)};
            if (path.is_absolute() && !m_localWorkspaceReading) ReadLocalWorkspace(path);
        }
        else if (action == L"RefreshWorkspace") RefreshWorkspace();
        else if (action == L"PreviousWorkspacePage") ChangeWorkspacePage(false);
        else if (action == L"NextWorkspacePage") ChangeWorkspacePage(true);
        else if (action == L"ParentWorkspace") OpenWorkspaceParent();
        else if (action == L"ChooseWorkspaceFile") ChooseWorkspaceFile();
        else if (action == L"ChooseWorkspaceFiles") ChooseWorkspaceFiles();
        else if (action == L"OpenWorkspaceSelection") OpenWorkspaceSelection();
        else if (action == L"DownloadWorkspaceSelection") DownloadWorkspaceSelection();
        else if (action == L"ChooseLocalWorkspaceFolder") ChooseLocalWorkspaceFolder();
        else if (action == L"OpenLocalWorkspaceSelection") OpenLocalWorkspaceSelection();
        else if (action == L"ParentLocalWorkspace" && !m_localWorkspaceReading)
        {
            const auto parent = m_localWorkspacePath.parent_path();
            if (!parent.empty() && parent != m_localWorkspacePath) ReadLocalWorkspace(parent);
        }
        else if (action == L"RefreshLocalWorkspace" && !m_localWorkspaceReading) ReadLocalWorkspace(m_localWorkspacePath);
        else if (action == L"UploadLocalWorkspaceSelection") UploadLocalWorkspaceSelection();
        else if (action == L"CreateWorkspaceFolder") CreateWorkspaceFolder();
        else if (action == L"UploadWorkspaceFile") UploadWorkspaceFile();
        else if (action == L"UploadChosenWorkspaceFiles") UploadChosenWorkspaceFiles();
        else if (action == L"UploadDroppedWorkspaceFiles")
        {
            std::vector<std::filesystem::path> sources;
            for (auto const& path : m_fileTransferViewModel.DroppedWorkspaceFiles())
                sources.emplace_back(path.c_str());
            m_fileTransferViewModel.DroppedWorkspaceFiles().Clear();
            QueueWorkspaceUpload(std::move(sources));
        }
        else if (action == L"ClearChosenWorkspaceFiles") m_fileTransferViewModel.WorkspaceUploadFiles().Clear();
        else if (std::wstring_view(action).starts_with(L"CancelJob:") && m_fileWorkspaceQueue)
        {
            try
            {
                const auto id = std::wstring(std::wstring_view(action).substr(10));
                size_t consumed{};
                const auto value = std::stoll(id, &consumed);
                if (consumed == id.size() && value > 0) m_fileWorkspaceQueue->Cancel(value);
            }
            catch (std::exception const&) {}
            RefreshFileWorkspaceQueue();
        }
        else if (action == L"CancelFileTransfers" && m_fileWorkspaceQueue)
        {
            m_fileWorkspaceQueue->Cancel();
            RefreshFileWorkspaceQueue();
        }
        else if (action == L"ClearFileTransfers" && m_fileWorkspaceQueue)
        {
            m_fileWorkspaceQueue->ClearFinished();
            RefreshFileWorkspaceQueue();
        }
    }
}
