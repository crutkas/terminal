// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "GlobalAppearanceViewModel.h"
#include "GlobalAppearanceViewModel.g.cpp"
#include "EnumEntry.h"

using namespace winrt;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Navigation;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::Terminal::Settings::Model;
using namespace winrt::Windows::Foundation::Collections;

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    constexpr std::wstring_view systemThemeName{ L"system" };
    constexpr std::wstring_view darkThemeName{ L"dark" };
    constexpr std::wstring_view lightThemeName{ L"light" };
    constexpr std::wstring_view legacySystemThemeName{ L"legacySystem" };
    constexpr std::wstring_view legacyDarkThemeName{ L"legacyDark" };
    constexpr std::wstring_view legacyLightThemeName{ L"legacyLight" };

    GlobalAppearanceViewModel::GlobalAppearanceViewModel(Model::GlobalAppSettings globalSettings, Model::WindowSettings windowSettings) :
        _GlobalSettings{ globalSettings },
        _WindowSettings{ windowSettings },
        _ThemeList{ single_threaded_observable_vector<Model::Theme>() }
    {
        INITIALIZE_BINDABLE_ENUM_SETTING(NewTabPosition, NewTabPosition, NewTabPosition, L"Globals_NewTabPosition", L"Content");
        INITIALIZE_BINDABLE_ENUM_SETTING(TabWidthMode, TabViewWidthMode, winrt::Microsoft::UI::Xaml::Controls::TabViewWidthMode, L"Globals_TabWidthMode", L"Content");
        _UpdateThemeList();
    }

    // Function Description:
    // - Updates the list of all themes available to choose from.
    void GlobalAppearanceViewModel::_UpdateThemeList()
    {
        // Themes come out of a hash map, so give the tiles a stable, sensible
        // order: Dark, Light, Use Windows theme, user themes, then legacy ones.
        const auto rank = [](const winrt::hstring& name) {
            if (name == darkThemeName)
            {
                return 0;
            }
            if (name == lightThemeName)
            {
                return 1;
            }
            if (name == systemThemeName)
            {
                return 2;
            }
            if (name == legacyDarkThemeName || name == legacyLightThemeName || name == legacySystemThemeName)
            {
                return 4;
            }
            return 3;
        };

        std::vector<Model::Theme> themes;
        for (const auto& pair : _GlobalSettings.Themes())
        {
            themes.emplace_back(pair.Value());
        }
        std::stable_sort(themes.begin(), themes.end(), [&](const auto& a, const auto& b) {
            const auto ra = rank(a.Name());
            const auto rb = rank(b.Name());
            return ra != rb ? ra < rb : a.Name() < b.Name();
        });

        _ThemeList.Clear();
        for (const auto& theme : themes)
        {
            _ThemeList.Append(theme);
        }
    }

    winrt::Windows::Foundation::IInspectable GlobalAppearanceViewModel::CurrentTheme()
    {
        return _GlobalSettings.CurrentTheme(_WindowSettings);
    }

    // Get the name out of the newly selected item, stash that as the Theme name
    // set for the globals. That controls which theme is actually the current
    // theme.
    void GlobalAppearanceViewModel::CurrentTheme(const winrt::Windows::Foundation::IInspectable& tag)
    {
        if (const auto& theme{ tag.try_as<Model::Theme>() })
        {
            _WindowSettings.Theme(Model::ThemePair{ theme.Name() });
        }
    }

    // Method Description:
    // - Convert the names of the inbox themes to some more descriptive,
    //   well-known values. If the passed in theme isn't an inbox one, then just
    //   return its set Name.
    //    - "light" becomes "Light"
    //    - "dark" becomes "Dark"
    //    - "system" becomes "Use Windows theme"
    // - These values are all localized based on the app language.
    // Arguments:
    // - theme: the theme to get the display name for.
    // Return Value:
    // - the potentially localized name to use for this Theme.
    // Theme tiles draw a tiny window. "System" themes are split half light, half dark.
    static Media::Brush _themePreviewBrush(const Model::Theme& theme, const winrt::Windows::UI::Color& light, const winrt::Windows::UI::Color& dark)
    {
        const auto requested = theme ? theme.RequestedTheme() : ElementTheme::Default;
        if (requested == ElementTheme::Light)
        {
            return Media::SolidColorBrush{ light };
        }
        if (requested == ElementTheme::Dark)
        {
            return Media::SolidColorBrush{ dark };
        }
        Media::LinearGradientBrush split{};
        split.StartPoint({ 0, 0 });
        split.EndPoint({ 1, 0 });
        Media::GradientStop s1{}, s2{}, s3{}, s4{};
        s1.Color(light);
        s1.Offset(0);
        s2.Color(light);
        s2.Offset(0.5);
        s3.Color(dark);
        s3.Offset(0.5);
        s4.Color(dark);
        s4.Offset(1);
        split.GradientStops().Append(s1);
        split.GradientStops().Append(s2);
        split.GradientStops().Append(s3);
        split.GradientStops().Append(s4);
        return split;
    }

    Media::Brush GlobalAppearanceViewModel::ThemePreviewChrome(const Model::Theme& theme)
    {
        return _themePreviewBrush(theme, winrt::Windows::UI::Color{ 255, 0xEE, 0xEE, 0xEE }, winrt::Windows::UI::Color{ 255, 0x20, 0x20, 0x20 });
    }

    Media::Brush GlobalAppearanceViewModel::ThemePreviewTerminal(const Model::Theme& theme)
    {
        return _themePreviewBrush(theme, winrt::Windows::UI::Color{ 255, 0xFA, 0xFA, 0xFA }, winrt::Windows::UI::Color{ 255, 0x28, 0x2C, 0x34 });
    }

    Media::Brush GlobalAppearanceViewModel::ThemePreviewText(const Model::Theme& theme)
    {
        return _themePreviewBrush(theme, winrt::Windows::UI::Color{ 255, 0x38, 0x3A, 0x42 }, winrt::Windows::UI::Color{ 255, 0xDC, 0xDF, 0xE4 });
    }

    winrt::hstring GlobalAppearanceViewModel::ThemeNameConverter(const Model::Theme& theme)
    {
        if (theme.Name() == darkThemeName)
        {
            return RS_(L"Globals_ThemeDark/Content");
        }
        else if (theme.Name() == lightThemeName)
        {
            return RS_(L"Globals_ThemeLight/Content");
        }
        else if (theme.Name() == systemThemeName)
        {
            return RS_(L"Globals_ThemeSystem/Content");
        }
        else if (theme.Name() == legacyDarkThemeName)
        {
            return RS_(L"Globals_ThemeDarkLegacy/Content");
        }
        else if (theme.Name() == legacyLightThemeName)
        {
            return RS_(L"Globals_ThemeLightLegacy/Content");
        }
        else if (theme.Name() == legacySystemThemeName)
        {
            return RS_(L"Globals_ThemeSystemLegacy/Content");
        }
        return theme.Name();
    }

    bool GlobalAppearanceViewModel::InvertedDisableAnimations()
    {
        return !_WindowSettings.DisableAnimations();
    }

    void GlobalAppearanceViewModel::InvertedDisableAnimations(bool value)
    {
        _WindowSettings.DisableAnimations(!value);
    }

    void GlobalAppearanceViewModel::ShowTitlebarToggled(const winrt::Windows::Foundation::IInspectable& /* sender */, const RoutedEventArgs& /* args */)
    {
        // Set AlwaysShowTabs to true if ShowTabsInTitlebar was toggled OFF -> ON
        if (!ShowTabsInTitlebar())
        {
            AlwaysShowTabs(true);
        }
    }
}
