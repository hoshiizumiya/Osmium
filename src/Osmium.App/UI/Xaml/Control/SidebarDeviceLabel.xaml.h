#pragma once

import winrt.Microsoft.UI.Xaml;
import winrt.Microsoft.UI.Xaml.Controls;

#include "UI/Xaml/Control/SidebarDeviceLabel.g.h"

namespace winrt::Osmium::UI::Xaml::Control::implementation
{
    struct SidebarDeviceLabel : SidebarDeviceLabelT<SidebarDeviceLabel>
    {
        SidebarDeviceLabel();
        void Update(winrt::hstring const& label, winrt::hstring const& glyph,
                    bool hasPresence, bool isOnline, bool isLocal);
    };
}

namespace winrt::Osmium::UI::Xaml::Control::factory_implementation
{
    struct SidebarDeviceLabel : SidebarDeviceLabelT<SidebarDeviceLabel, implementation::SidebarDeviceLabel> {};
}
