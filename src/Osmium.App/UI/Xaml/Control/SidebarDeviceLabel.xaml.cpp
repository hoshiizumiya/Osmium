#include "XamlWorkaround.h"
#include "UI/Xaml/Control/SidebarDeviceLabel.xaml.h"
#include "Generated Files/UI/Xaml/Control/SidebarDeviceLabel.xaml.g.hpp"
#if __has_include("UI/Xaml/Control/SidebarDeviceLabel.g.cpp")
#include "UI/Xaml/Control/SidebarDeviceLabel.g.cpp"
#endif

import winrt.Microsoft.UI.Xaml;

namespace winrt::Osmium::UI::Xaml::Control::implementation
{
    SidebarDeviceLabel::SidebarDeviceLabel()
    {
        InitializeComponent();
    }

    void SidebarDeviceLabel::Update(winrt::hstring const& label, winrt::hstring const& glyph,
                                    bool hasPresence, bool isOnline, bool isLocal)
    {
        using namespace Microsoft::UI::Xaml;
        DeviceName().Text(label);
        DeviceGlyph().Glyph(glyph);
        LocalBadge().Visibility(isLocal ? Visibility::Visible : Visibility::Collapsed);
        VisualStateManager::GoToState(*this, !hasPresence ? L"NoPresence" : isOnline ? L"Online" : L"Offline", false);
    }
}
