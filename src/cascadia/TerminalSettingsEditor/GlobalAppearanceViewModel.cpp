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
        _ThemeList{ single_threaded_observable_vector<Model::Theme>() },
        _OtherThemeList{ single_threaded_observable_vector<Model::Theme>() }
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
        _OtherThemeList.Clear();
        for (const auto& theme : themes)
        {
            _ThemeList.Append(theme);
            if (rank(theme.Name()) > 2)
            {
                _OtherThemeList.Append(theme);
            }
        }
    }

    // Only a plain `"theme": "<name>"` counts as picking one of the theme cards;
    // a dark/light pair of different themes leaves every card unselected.
    bool GlobalAppearanceViewModel::_isOnlyThemeSelected(std::wstring_view name) const
    {
        const auto pair{ _WindowSettings.Theme() };
        return pair && pair.DarkName() == name && pair.LightName() == name;
    }

    void GlobalAppearanceViewModel::_selectTheme(const winrt::hstring& name)
    {
        _WindowSettings.Theme(Model::ThemePair{ name });
        _NotifyChanges(L"CurrentTheme", L"CurrentOtherTheme", L"IsLightThemeSelected", L"IsDarkThemeSelected", L"IsSystemThemeSelected");
    }

    bool GlobalAppearanceViewModel::IsLightThemeSelected() { return _isOnlyThemeSelected(lightThemeName); }
    bool GlobalAppearanceViewModel::IsDarkThemeSelected() { return _isOnlyThemeSelected(darkThemeName); }
    bool GlobalAppearanceViewModel::IsSystemThemeSelected() { return _isOnlyThemeSelected(systemThemeName); }

    // Radio buttons write back `false` when another card gets checked; only a
    // card becoming checked changes the setting.
    void GlobalAppearanceViewModel::IsLightThemeSelected(bool value)
    {
        if (value && !IsLightThemeSelected())
        {
            _selectTheme(winrt::hstring{ lightThemeName });
        }
    }

    void GlobalAppearanceViewModel::IsDarkThemeSelected(bool value)
    {
        if (value && !IsDarkThemeSelected())
        {
            _selectTheme(winrt::hstring{ darkThemeName });
        }
    }

    void GlobalAppearanceViewModel::IsSystemThemeSelected(bool value)
    {
        if (value && !IsSystemThemeSelected())
        {
            _selectTheme(winrt::hstring{ systemThemeName });
        }
    }

    // The current theme if it's one of the "More themes" entries, otherwise null,
    // so the list shows its placeholder while a theme card is selected.
    winrt::Windows::Foundation::IInspectable GlobalAppearanceViewModel::CurrentOtherTheme()
    {
        const auto current{ _GlobalSettings.CurrentTheme(_WindowSettings) };
        for (const auto& theme : _OtherThemeList)
        {
            if (theme == current)
            {
                return theme;
            }
        }
        return nullptr;
    }

    void GlobalAppearanceViewModel::CurrentOtherTheme(const winrt::Windows::Foundation::IInspectable& tag)
    {
        if (const auto& theme{ tag.try_as<Model::Theme>() })
        {
            if (!_isOnlyThemeSelected(theme.Name()))
            {
                _selectTheme(theme.Name());
            }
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
            _selectTheme(theme.Name());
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

    bool GlobalAppearanceViewModel::UseGitHubSettingsStyle()
    {
        return _GlobalSettings.SettingsUiStyle() == Model::SettingsUiStyle::GitHub;
    }

    // Turning it off clears the key, so settings.json goes back to having no settingsUiStyle.
    void GlobalAppearanceViewModel::UseGitHubSettingsStyle(bool value)
    {
        if (value == UseGitHubSettingsStyle())
        {
            return;
        }
        if (value)
        {
            _GlobalSettings.SettingsUiStyle(Model::SettingsUiStyle::GitHub);
        }
        else
        {
            _GlobalSettings.ClearSettingsUiStyle();
        }
        _NotifyChanges(L"UseGitHubSettingsStyle");
    }

    void GlobalAppearanceViewModel::ShowTitlebarToggled(const winrt::Windows::Foundation::IInspectable& /* sender */, const RoutedEventArgs& /* args */)
    {
        // Set AlwaysShowTabs to true if ShowTabsInTitlebar was toggled OFF -> ON
        if (!ShowTabsInTitlebar())
        {
            AlwaysShowTabs(true);
        }
    }

    // "Tab orientation" is "tabsPosition", and it owns tab placement: choosing any position
    // also turns off the classic vertical tabs ("useVerticalTabs", which only show with
    // "top"). While those are on, nothing is selected, so that even Top counts as a choice.
    bool GlobalAppearanceViewModel::_ClassicVerticalTabsOn() const
    {
        return _WindowSettings.UseVerticalTabs() && _WindowSettings.TabsPosition() == Model::TabsPosition::Top;
    }

    IObservableVector<Editor::EnumEntry> GlobalAppearanceViewModel::TabsPositionList()
    {
        if (!_TabsPositionList)
        {
            // Top, Left, Right, Bottom: the same names as the Tabs position action's dropdown.
            INITIALIZE_BINDABLE_ENUM_SETTING(TabsPosition, TabsPosition, Model::TabsPosition, L"Actions_TabsPosition", L"Content");
        }
        return _TabsPositionList;
    }

    winrt::Windows::Foundation::IInspectable GlobalAppearanceViewModel::CurrentTabsPosition()
    {
        if (_ClassicVerticalTabsOn())
        {
            return nullptr;
        }
        TabsPositionList();
        return winrt::box_value<Editor::EnumEntry>(_TabsPositionMap.Lookup(_WindowSettings.TabsPosition()));
    }

    void GlobalAppearanceViewModel::CurrentTabsPosition(const winrt::Windows::Foundation::IInspectable& enumEntry)
    {
        const auto entry = enumEntry.try_as<Editor::EnumEntry>();
        if (!entry)
        {
            return;
        }
        const auto position = winrt::unbox_value<Model::TabsPosition>(entry.EnumValue());
        // Only a real choice changes anything (#33): the dropdown settling on the current value doesn't.
        if (!_ClassicVerticalTabsOn() && position == _WindowSettings.TabsPosition())
        {
            return;
        }
        if (_WindowSettings.UseVerticalTabs())
        {
            _WindowSettings.ClearUseVerticalTabs();
            if (_WindowSettings.UseVerticalTabs())
            {
                _WindowSettings.UseVerticalTabs(false);
            }
        }
        if (position != _WindowSettings.TabsPosition())
        {
            _WindowSettings.TabsPosition(position);
        }
        _NotifyChanges(L"CurrentTabsPosition", L"TabsPositionNote");
    }

    winrt::hstring GlobalAppearanceViewModel::TabsPositionNote()
    {
        return _ClassicVerticalTabsOn() ? RS_(L"Globals_TabsPositionClassicNote") : winrt::hstring{};
    }
}
