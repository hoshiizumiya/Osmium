#pragma once

import winrt.Windows.Foundation;
import winrt.Osmium.ViewModels;
import winrt.Microsoft.UI.Xaml.Controls;
import winrt.Microsoft.UI.Xaml.Input;
#include "UI/Xaml/View/Pages/FileTransferPage.g.h"

namespace winrt::Osmium::UI::Xaml::View::Pages::implementation
{
    struct FileTransferPage : FileTransferPageT<FileTransferPage>
    {
        FileTransferPage();
        explicit FileTransferPage(winrt::Osmium::ViewModels::FileTransferViewModel const& viewModel);
        void Path_KeyDown(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
        void Volume_SelectionChanged(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void LocalCommand_Click(winrt::Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const& args);
        void LocalFiles_SelectionChanged(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void RemoteFiles_SelectionChanged(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void LocalFiles_DoubleTapped(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs const&);
        void RemoteFiles_DoubleTapped(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs const&);
        void LocalFiles_KeyDown(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
        void RemoteFiles_KeyDown(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
        void RemotePane_DragOver(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        void RemotePane_DragLeave(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        winrt::fire_and_forget RemotePane_Drop(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::DragEventArgs args);
        void BrowserPanes_SizeChanged(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const&);
        void BrowserTabs_SelectionChanged(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void CancelJob_Click(winrt::Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const& args);
        winrt::Osmium::ViewModels::FileTransferViewModel ViewModel() const { return m_viewModel; }

    private:
        void UpdateBrowserLayout();
        winrt::Osmium::ViewModels::FileTransferViewModel m_viewModel;
    };
}

namespace winrt::Osmium::UI::Xaml::View::Pages::factory_implementation
{
    struct FileTransferPage : FileTransferPageT<FileTransferPage, implementation::FileTransferPage> {};
}
