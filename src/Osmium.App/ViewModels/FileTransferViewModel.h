#pragma once

import winrt_base;
import winrt.Windows.Foundation;
import winrt.Windows.Foundation.Collections;
import winrt.Microsoft.UI.Xaml;
import winrt.Microsoft.UI.Xaml.Data;
#include "ViewModels/FileTransferViewModel.g.h"

namespace winrt::Osmium::ViewModels::implementation
{
    struct FileTransferViewModel : FileTransferViewModelT<FileTransferViewModel>
    {
        using Entry = winrt::Osmium::ViewModels::FileTransferEntryRow;
        using Entries = Windows::Foundation::Collections::IObservableVector<Entry>;
        using Strings = Windows::Foundation::Collections::IObservableVector<hstring>;

        FileTransferViewModel() = default;
        uint64_t WorkspaceRevision() const noexcept { return m_workspaceRevision; }
        void WorkspaceRevision(uint64_t value) noexcept { m_workspaceRevision = value; }
        Strings DroppedWorkspaceFiles() const { return m_droppedWorkspaceFiles; }
        hstring WorkspaceRemotePath() const { return m_workspaceRemotePath; }
        void WorkspaceRemotePath(hstring const& value);
        hstring WorkspaceNewFolder() const { return m_workspaceNewFolder; }
        void WorkspaceNewFolder(hstring const& value);
        hstring WorkspaceUploadPath() const { return m_workspaceUploadPath; }
        void WorkspaceUploadPath(hstring const& value);
        hstring ConnectionStatus() const { return m_connectionStatus; }
        hstring TargetLabel() const { return m_targetLabel; }
        bool CanBrowse() const noexcept { return m_canBrowse; }
        bool CanUpload() const noexcept { return m_canUpload; }
        bool CanOpenSelection() const noexcept { return m_canOpenSelection; }
        Microsoft::UI::Xaml::Visibility EnableTransferVisibility() const noexcept { return m_enableTransferVisibility; }
        Microsoft::UI::Xaml::Visibility TargetActionsVisibility() const noexcept { return m_targetActionsVisibility; }
        void UpdateWorkspaceAccess(hstring const& targetLabel, hstring const& connectionStatus, bool targeted, bool canEnable, bool canBrowse, bool canUpload, bool canOpenSelection);
        hstring WorkspaceStatus() const { return m_workspaceStatus; }
        void WorkspaceStatus(hstring const& value);
        hstring FileTransferQueueStatus() const { return m_fileTransferQueueStatus; }
        void FileTransferQueueStatus(hstring const& value);
        hstring RemotePageLabel() const { return m_remotePageLabel; }
        bool CanGoToPreviousRemotePage() const noexcept { return m_canGoPrevious; }
        bool CanGoToNextRemotePage() const noexcept { return m_canGoNext; }
        bool CanGoToRemoteParent() const noexcept { return m_canGoParent; }
        void UpdateRemotePaging(hstring const& pageLabel, bool canGoPrevious, bool canGoNext, bool canGoParent);
        Entries WorkspaceEntries() const { return m_workspaceEntries; }
        Entries LocalEntries() const { return m_localEntries; }
        Strings SelectedLocalNames() const { return m_selectedLocalNames; }
        Strings SelectedRemoteNames() const { return m_selectedRemoteNames; }
        Strings LocalVolumes() const { return m_localVolumes; }
        Strings RemoteVolumes() const { return m_remoteVolumes; }
        hstring LocalPath() const { return m_localPath; }
        hstring LocalStatus() const { return m_localStatus; }
        bool CanOpenLocal() const noexcept { return m_canOpenLocal; }
        bool CanGoLocalParent() const noexcept { return m_canGoLocalParent; }
        bool CanUploadLocalSelection() const noexcept { return m_canUploadLocalSelection; }
        bool CanDownloadSelection() const noexcept { return m_canDownloadSelection; }
        void UpdateLocalAccess(hstring const& path, hstring const& status, bool canOpen, bool canParent, bool canUploadSelection, bool canDownloadSelection);
        Entry SelectedWorkspaceEntries() const { return m_selectedWorkspaceEntries; }
        void SelectedWorkspaceEntries(Entry const& value);
        using JobRows = Windows::Foundation::Collections::IObservableVector<winrt::Osmium::ViewModels::FileTransferJobRow>;
        JobRows TransferQueue() const { return m_transferQueue; }
        int32_t ParallelismIndex() const noexcept { return m_parallelismIndex; }
        void ParallelismIndex(int32_t value);
        double BatchPercent() const noexcept { return m_batchPercent; }
        hstring BatchPercentText() const { return m_batchPercentText; }
        bool CanCancelAll() const noexcept { return m_canCancelAll; }
        bool CanClearFinished() const noexcept { return m_canClearFinished; }
        void UpdateBatch(double percent, hstring const& percentText, bool canCancel, bool canClear);
        Strings WorkspaceUploadFiles() const { return m_workspaceUploadFiles; }
        void RequestAction(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const& args)
        {
            m_actions.RequestAction(sender, args);
        }
        void RequestNamedAction(hstring const& action) { m_actions.RequestNamedAction(action); }
        event_token ActionRequested(Windows::Foundation::EventHandler<Windows::Foundation::IInspectable> const& handler)
        {
            return m_actions.ActionRequested(handler);
        }
        void ActionRequested(event_token const& token) noexcept { m_actions.ActionRequested(token); }
        event_token PropertyChanged(Microsoft::UI::Xaml::Data::PropertyChangedEventHandler const& handler) { return m_propertyChanged.add(handler); }
        void PropertyChanged(event_token const& token) noexcept { m_propertyChanged.remove(token); }

    private:
        uint64_t m_workspaceRevision{};
        Strings m_droppedWorkspaceFiles{single_threaded_observable_vector<hstring>()};
        hstring m_workspaceRemotePath{};
        hstring m_workspaceNewFolder{};
        hstring m_workspaceUploadPath{};
        hstring m_workspaceStatus{};
        hstring m_connectionStatus, m_targetLabel;
        bool m_canBrowse{}, m_canUpload{}, m_canOpenSelection{};
        Microsoft::UI::Xaml::Visibility m_enableTransferVisibility{Microsoft::UI::Xaml::Visibility::Collapsed};
        Microsoft::UI::Xaml::Visibility m_targetActionsVisibility{Microsoft::UI::Xaml::Visibility::Collapsed};
        hstring m_fileTransferQueueStatus{};
        hstring m_remotePageLabel;
        bool m_canGoPrevious{};
        bool m_canGoNext{};
        bool m_canGoParent{};
        winrt::Osmium::ViewModels::PageActionViewModel m_actions;
        Entries m_workspaceEntries{single_threaded_observable_vector<Entry>()};
        Entries m_localEntries{single_threaded_observable_vector<Entry>()};
        Strings m_selectedLocalNames{single_threaded_observable_vector<hstring>()};
        Strings m_selectedRemoteNames{single_threaded_observable_vector<hstring>()};
        Strings m_localVolumes{single_threaded_observable_vector<hstring>()};
        Strings m_remoteVolumes{single_threaded_observable_vector<hstring>()};
        hstring m_localPath, m_localStatus;
        bool m_canOpenLocal{}, m_canGoLocalParent{}, m_canUploadLocalSelection{}, m_canDownloadSelection{};
        Entry m_selectedWorkspaceEntries{nullptr};
        JobRows m_transferQueue{single_threaded_observable_vector<winrt::Osmium::ViewModels::FileTransferJobRow>()};
        int32_t m_parallelismIndex{2};
        double m_batchPercent{};
        hstring m_batchPercentText{L"0.00%"};
        bool m_canCancelAll{}, m_canClearFinished{};
        Strings m_workspaceUploadFiles{single_threaded_observable_vector<hstring>()};
        event<Microsoft::UI::Xaml::Data::PropertyChangedEventHandler> m_propertyChanged;
    };
}

namespace winrt::Osmium::ViewModels::factory_implementation
{
    struct FileTransferViewModel : FileTransferViewModelT<FileTransferViewModel, implementation::FileTransferViewModel> {};
}
