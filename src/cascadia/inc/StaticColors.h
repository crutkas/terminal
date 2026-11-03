// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Text.h>

// Windows.UI.Colors and Windows.UI.Text.FontWeights are activated from the
// system Windows.UI.Xaml.dll. Calling them from a WinUI 3 process loads the
// entire legacy XAML runtime, so use these compile-time values instead.
namespace StaticColors
{
    inline constexpr winrt::Windows::UI::Color Transparent{ 0x00, 0xFF, 0xFF, 0xFF };
    inline constexpr winrt::Windows::UI::Color Black{ 0xFF, 0x00, 0x00, 0x00 };
    inline constexpr winrt::Windows::UI::Color White{ 0xFF, 0xFF, 0xFF, 0xFF };
    inline constexpr winrt::Windows::UI::Color Gray{ 0xFF, 0x80, 0x80, 0x80 };
}

namespace StaticFontWeights
{
    inline constexpr winrt::Windows::UI::Text::FontWeight Normal{ 400 };
    inline constexpr winrt::Windows::UI::Text::FontWeight Bold{ 700 };
}
