#include "XamlWorkaround.h"
#include "ViewModels/FileTransferViewModel.h"
#if __has_include("ViewModels/FileTransferViewModel.g.cpp")
#include "ViewModels/FileTransferViewModel.g.cpp"
#endif

namespace winrt::Osmium::ViewModels::implementation
{
    void FileTransferViewModel::WorkspaceRemotePath(hstring const& value)
    {
        if (m_workspaceRemotePath == value) return;
        m_workspaceRemotePath = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"WorkspaceRemotePath"});
    }

    void FileTransferViewModel::WorkspaceNewFolder(hstring const& value)
    {
        if (m_workspaceNewFolder == value) return;
        m_workspaceNewFolder = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"WorkspaceNewFolder"});
    }

    void FileTransferViewModel::WorkspaceUploadPath(hstring const& value)
    {
        if (m_workspaceUploadPath == value) return;
        m_workspaceUploadPath = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"WorkspaceUploadPath"});
    }

    void FileTransferViewModel::UpdateWorkspaceAccess(hstring const& targetLabel, hstring const& connectionStatus, bool targeted, bool canEnable, bool canBrowse, bool canUpload, bool canOpenSelection)
    {
        using Microsoft::UI::Xaml::Data::PropertyChangedEventArgs;
        using Microsoft::UI::Xaml::Visibility;
        const auto set = [this](auto& field, auto const& value, wchar_t const* name)
        {
            if (field == value) return;
            field = value;
            m_propertyChanged(*this, PropertyChangedEventArgs{name});
        };
        set(m_targetLabel, targetLabel, L"TargetLabel");
        set(m_connectionStatus, connectionStatus, L"ConnectionStatus");
        set(m_canBrowse, canBrowse, L"CanBrowse");
        set(m_canUpload, canUpload, L"CanUpload");
        set(m_canOpenSelection, canOpenSelection, L"CanOpenSelection");
        set(m_enableTransferVisibility, canEnable ? Visibility::Visible : Visibility::Collapsed, L"EnableTransferVisibility");
        set(m_targetActionsVisibility, targeted ? Visibility::Visible : Visibility::Collapsed, L"TargetActionsVisibility");
    }

    void FileTransferViewModel::WorkspaceStatus(hstring const& value)
    {
        if (m_workspaceStatus == value) return;
        m_workspaceStatus = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"WorkspaceStatus"});
    }

    void FileTransferViewModel::FileTransferQueueStatus(hstring const& value)
    {
        if (m_fileTransferQueueStatus == value) return;
        m_fileTransferQueueStatus = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"FileTransferQueueStatus"});
    }

    void FileTransferViewModel::UpdateLocalAccess(hstring const& path, hstring const& status, bool canOpen, bool canParent, bool canUploadSelection, bool canDownloadSelection)
    {
        using Microsoft::UI::Xaml::Data::PropertyChangedEventArgs;
        const auto set = [this](auto& field, auto const& value, wchar_t const* name)
        {
            if (field == value) return;
            field = value;
            m_propertyChanged(*this, PropertyChangedEventArgs{name});
        };
        set(m_localPath, path, L"LocalPath");
        set(m_localStatus, status, L"LocalStatus");
        set(m_canOpenLocal, canOpen, L"CanOpenLocal");
        set(m_canGoLocalParent, canParent, L"CanGoLocalParent");
        set(m_canUploadLocalSelection, canUploadSelection, L"CanUploadLocalSelection");
        set(m_canDownloadSelection, canDownloadSelection, L"CanDownloadSelection");
    }

    void FileTransferViewModel::SelectedWorkspaceEntries(Entry const& value)
    {
        if (m_selectedWorkspaceEntries == value) return;
        m_selectedWorkspaceEntries = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"SelectedWorkspaceEntries"});
    }

    void FileTransferViewModel::ParallelismIndex(int32_t value)
    {
        if (value < 0 || value >= 8 || m_parallelismIndex == value) return;
        m_parallelismIndex = value;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{L"ParallelismIndex"});
    }

    void FileTransferViewModel::UpdateBatch(double percent, hstring const& percentText, bool canCancel, bool canClear)
    {
        using Microsoft::UI::Xaml::Data::PropertyChangedEventArgs;
        if (std::exchange(m_batchPercent, percent) != percent)
            m_propertyChanged(*this, PropertyChangedEventArgs{L"BatchPercent"});
        if (m_batchPercentText != percentText)
        {
            m_batchPercentText = percentText;
            m_propertyChanged(*this, PropertyChangedEventArgs{L"BatchPercentText"});
        }
        if (std::exchange(m_canCancelAll, canCancel) != canCancel)
            m_propertyChanged(*this, PropertyChangedEventArgs{L"CanCancelAll"});
        if (std::exchange(m_canClearFinished, canClear) != canClear)
            m_propertyChanged(*this, PropertyChangedEventArgs{L"CanClearFinished"});
    }

    void FileTransferViewModel::UpdateRemotePaging(hstring const& pageLabel, bool canGoPrevious, bool canGoNext, bool canGoParent)
    {
        using Microsoft::UI::Xaml::Data::PropertyChangedEventArgs;
        if (m_remotePageLabel != pageLabel)
        {
            m_remotePageLabel = pageLabel;
            m_propertyChanged(*this, PropertyChangedEventArgs{ L"RemotePageLabel" });
        }
        if (std::exchange(m_canGoPrevious, canGoPrevious) != canGoPrevious)
            m_propertyChanged(*this, PropertyChangedEventArgs{ L"CanGoToPreviousRemotePage" });
        if (std::exchange(m_canGoNext, canGoNext) != canGoNext)
            m_propertyChanged(*this, PropertyChangedEventArgs{ L"CanGoToNextRemotePage" });
        if (std::exchange(m_canGoParent, canGoParent) != canGoParent)
            m_propertyChanged(*this, PropertyChangedEventArgs{ L"CanGoToRemoteParent" });
    }
}
