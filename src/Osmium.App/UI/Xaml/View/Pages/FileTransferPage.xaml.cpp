#include "XamlWorkaround.h"
#include "UI/Xaml/View/Pages/FileTransferPage.xaml.h"
import winrt.Windows.ApplicationModel.DataTransfer;
import winrt.Windows.Storage;
import winrt.Windows.System;
import Osmium.Core.LocalizationService;
#include "Generated Files/UI/Xaml/View/Pages/FileTransferPage.xaml.g.hpp"
#if __has_include("UI/Xaml/View/Pages/FileTransferPage.g.cpp")
#include "UI/Xaml/View/Pages/FileTransferPage.g.cpp"
#endif

namespace winrt::Osmium::UI::Xaml::View::Pages::implementation
{
    FileTransferPage::FileTransferPage() : FileTransferPage(winrt::Osmium::ViewModels::FileTransferViewModel{})
    {
    }

    FileTransferPage::FileTransferPage(winrt::Osmium::ViewModels::FileTransferViewModel const& viewModel)
        : m_viewModel(viewModel)
    {
        InitializeComponent();
    }

    void FileTransferPage::Path_KeyDown(winrt::Windows::Foundation::IInspectable const& sender,
                                       Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& args)
    {
        if (args.Key() != winrt::Windows::System::VirtualKey::Enter) return;
        if (const auto input = sender.try_as<Microsoft::UI::Xaml::Controls::TextBox>())
        {
            args.Handled(true);
            m_viewModel.RequestNamedAction(unbox_value<hstring>(input.Tag()) + input.Text());
        }
    }

    void FileTransferPage::Volume_SelectionChanged(winrt::Windows::Foundation::IInspectable const& sender,
                                                  Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&)
    {
        if (const auto selector = sender.try_as<Microsoft::UI::Xaml::Controls::ComboBox>(); selector && selector.SelectedItem())
        {
            const auto path = unbox_value<hstring>(selector.SelectedItem());
            selector.SelectedIndex(-1);
            m_viewModel.RequestNamedAction(unbox_value<hstring>(selector.Tag()) + path);
        }
    }

    void FileTransferPage::LocalCommand_Click(winrt::Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const&)
    {
        if (auto button = sender.try_as<Microsoft::UI::Xaml::Controls::AppBarButton>())
            m_viewModel.RequestNamedAction(unbox_value_or<hstring>(button.Tag(), L""));
    }

    void FileTransferPage::LocalFiles_SelectionChanged(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&)
    {
        if (!LocalFiles()) return;
        std::vector<hstring> names;
        for (auto const& item : LocalFiles().SelectedItems())
            if (auto row = item.try_as<winrt::Osmium::ViewModels::FileTransferEntryRow>()) names.push_back(row.Name());
        m_viewModel.SelectedLocalNames().ReplaceAll(names);
    }

    void FileTransferPage::RemoteFiles_SelectionChanged(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&)
    {
        if (!RemoteFiles()) return;
        std::vector<hstring> names;
        winrt::Osmium::ViewModels::FileTransferEntryRow selected{nullptr};
        for (auto const& item : RemoteFiles().SelectedItems())
            if (auto row = item.try_as<winrt::Osmium::ViewModels::FileTransferEntryRow>())
            {
                names.push_back(row.Name());
                selected = row;
            }
        m_viewModel.SelectedRemoteNames().ReplaceAll(names);
        m_viewModel.SelectedWorkspaceEntries(names.size() == 1 ? selected : nullptr);
    }

    void FileTransferPage::LocalFiles_DoubleTapped(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs const&)
    {
        if (m_viewModel.SelectedLocalNames().Size() == 1) m_viewModel.RequestNamedAction(L"OpenLocalWorkspaceSelection");
    }

    void FileTransferPage::RemoteFiles_DoubleTapped(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs const&)
    {
        const auto selected = m_viewModel.SelectedWorkspaceEntries();
        if (selected && selected.IsDirectory()) m_viewModel.RequestNamedAction(L"OpenWorkspaceSelection");
    }

    void FileTransferPage::LocalFiles_KeyDown(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& args)
    {
        using winrt::Windows::System::VirtualKey;
        if (args.Key() == VirtualKey::Enter && m_viewModel.SelectedLocalNames().Size() == 1)
            m_viewModel.RequestNamedAction(L"OpenLocalWorkspaceSelection");
        else if (args.Key() == VirtualKey::F5)
            m_viewModel.RequestNamedAction(L"RefreshLocalWorkspace");
        else return;
        args.Handled(true);
    }

    void FileTransferPage::RemoteFiles_KeyDown(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& args)
    {
        using winrt::Windows::System::VirtualKey;
        if (args.Key() == VirtualKey::Enter)
        {
            auto selected = m_viewModel.SelectedWorkspaceEntries();
            if (!selected || !selected.IsDirectory()) return;
            m_viewModel.RequestNamedAction(L"OpenWorkspaceSelection");
        }
        else if (args.Key() == VirtualKey::F5)
            m_viewModel.RequestNamedAction(L"RefreshWorkspace");
        else return;
        args.Handled(true);
    }

    void FileTransferPage::RemotePane_DragOver(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const& args)
    {
        using namespace winrt::Windows::ApplicationModel::DataTransfer;
        const bool accept = m_viewModel.CanUpload() && args.DataView().Contains(StandardDataFormats::StorageItems());
        args.AcceptedOperation(accept ? DataPackageOperation::Copy : DataPackageOperation::None);
        if (DropTargetHint()) DropTargetHint().Opacity(accept ? 1.0 : 0.65);
        args.Handled(true);
    }

    void FileTransferPage::RemotePane_DragLeave(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const& args)
    {
        if (DropTargetHint()) DropTargetHint().Opacity(0.65);
        args.Handled(true);
    }

    winrt::fire_and_forget FileTransferPage::RemotePane_Drop(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::DragEventArgs args)
    {
        using namespace winrt::Windows::ApplicationModel::DataTransfer;
        using ::Osmium::Core::LocalizationService;
        auto lifetime = get_strong();
        auto deferral = args.GetDeferral();
        args.Handled(true);
        if (DropTargetHint()) DropTargetHint().Opacity(0.65);
        try
        {
            args.AcceptedOperation(DataPackageOperation::None);
            if (m_viewModel.CanUpload() && args.DataView().Contains(StandardDataFormats::StorageItems()))
            {
                const auto revision = m_viewModel.WorkspaceRevision();
                const auto path = m_viewModel.WorkspaceRemotePath();
                auto items = co_await args.DataView().GetStorageItemsAsync();
                if (Visibility() == Microsoft::UI::Xaml::Visibility::Visible &&
                    revision == m_viewModel.WorkspaceRevision() && path == m_viewModel.WorkspaceRemotePath() &&
                    m_viewModel.CanUpload())
                {
                    std::vector<hstring> paths;
                    for (auto const& item : items)
                    {
                        auto localPath = item.Path();
                        if (!localPath.empty()) paths.push_back(std::move(localPath));
                    }
                    if (!paths.empty())
                    {
                        m_viewModel.DroppedWorkspaceFiles().ReplaceAll(paths);
                        args.AcceptedOperation(DataPackageOperation::Copy);
                        m_viewModel.RequestNamedAction(L"UploadDroppedWorkspaceFiles");
                    }
                }
                else m_viewModel.WorkspaceStatus(LocalizationService::GetString(L"FileTransfer_DropTargetChanged"));
            }
        }
        catch (...)
        {
            m_viewModel.WorkspaceStatus(LocalizationService::GetString(L"FileTransfer_DropFailed"));
        }
        deferral.Complete();
    }

    void FileTransferPage::BrowserPanes_SizeChanged(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const&)
    {
        UpdateBrowserLayout();
    }

    void FileTransferPage::BrowserTabs_SelectionChanged(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&)
    {
        UpdateBrowserLayout();
    }

    void FileTransferPage::UpdateBrowserLayout()
    {
        using namespace Microsoft::UI::Xaml;
        using Microsoft::UI::Xaml::Controls::Grid;
        if (!BrowserPanes() || !BrowserTabs() || !LocalPane() || !RemotePane() || !RemotePaneColumn() || BrowserPanes().ActualWidth() <= 0) return;
        const bool compact = BrowserPanes().ActualWidth() < 620;
        const bool remote = BrowserTabs().SelectedIndex() == 1;
        BrowserTabs().Visibility(compact ? Visibility::Visible : Visibility::Collapsed);
        RemotePaneColumn().Width({compact ? 0.0 : 1.0, compact ? GridUnitType::Pixel : GridUnitType::Star});
        Grid::SetColumn(RemotePane(), compact ? 0 : 1);
        LocalPane().Visibility(compact && remote ? Visibility::Collapsed : Visibility::Visible);
        RemotePane().Visibility(compact && !remote ? Visibility::Collapsed : Visibility::Visible);
    }

    void FileTransferPage::CancelJob_Click(winrt::Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const& args)
    {
        m_viewModel.RequestAction(sender, args);
    }
}
