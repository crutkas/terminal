// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include "GlobalAppearanceViewModel.g.h"
#include "ViewModelHelpers.h"
#include "Utils.h"

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    struct GlobalAppearanceViewModel : GlobalAppearanceViewModelT<GlobalAppearanceViewModel>, ViewModelHelper<GlobalAppearanceViewModel>
    {
    public:
        GlobalAppearanceViewModel(Model::GlobalAppSettings globalSettings, Model::WindowSettings windowSettings);

        // DON'T YOU DARE ADD A `WINRT_CALLBACK(PropertyChanged` TO A CLASS DERIVED FROM ViewModelHelper. Do this instead:
        using ViewModelHelper<GlobalAppearanceViewModel>::PropertyChanged;

        WINRT_PROPERTY(winrt::Windows::Foundation::Collections::IObservableVector<Model::Theme>, ThemeList, nullptr);
        WINRT_PROPERTY(winrt::Windows::Foundation::Collections::IObservableVector<Model::Theme>, OtherThemeList, nullptr);
        GETSET_BINDABLE_ENUM_SETTING(NewTabPosition, Model::NewTabPosition, _WindowSettings.NewTabPosition);
        GETSET_BINDABLE_ENUM_SETTING(TabWidthMode, winrt::Microsoft::UI::Xaml::Controls::TabViewWidthMode, _WindowSettings.TabWidthMode);

    public:
        winrt::Windows::Foundation::IInspectable CurrentTheme();
        void CurrentTheme(const winrt::Windows::Foundation::IInspectable& tag);
        static winrt::hstring ThemeNameConverter(const Model::Theme& theme);

        bool IsLightThemeSelected();
        void IsLightThemeSelected(bool value);
        bool IsDarkThemeSelected();
        void IsDarkThemeSelected(bool value);
        bool IsSystemThemeSelected();
        void IsSystemThemeSelected(bool value);
        winrt::Windows::Foundation::IInspectable CurrentOtherTheme();
        void CurrentOtherTheme(const winrt::Windows::Foundation::IInspectable& tag);

        bool InvertedDisableAnimations();
        void InvertedDisableAnimations(bool value);

        bool UseGitHubSettingsStyle();
        void UseGitHubSettingsStyle(bool value);

        void ShowTitlebarToggled(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& args);

        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_WindowSettings, AlwaysShowTabs);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_WindowSettings, ShowTabsFullscreen);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_WindowSettings, UseVerticalTabs);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_WindowSettings, ShowTabsInTitlebar);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_WindowSettings, UseAcrylicInTabRow);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_WindowSettings, ShowTitleInTitlebar);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_WindowSettings, AlwaysOnTop);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_WindowSettings, AutoHideWindow);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_GlobalSettings, AlwaysShowNotificationIcon);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_WindowSettings, MinimizeToNotificationArea);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_WindowSettings, ShowAdminShield);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_WindowSettings, EnableUnfocusedAcrylic);

    private:
        Model::GlobalAppSettings _GlobalSettings;
        Model::WindowSettings _WindowSettings;
        winrt::Windows::Foundation::IInspectable _currentTheme;

        void _UpdateThemeList();
        bool _isOnlyThemeSelected(std::wstring_view name) const;
        void _selectTheme(const winrt::hstring& name);

        // "Tab orientation" (tabsPosition); it also turns off the classic "useVerticalTabs".
    public:
        winrt::Windows::Foundation::Collections::IObservableVector<Editor::EnumEntry> TabsPositionList();
        winrt::Windows::Foundation::IInspectable CurrentTabsPosition();
        void CurrentTabsPosition(const winrt::Windows::Foundation::IInspectable& enumEntry);
        winrt::hstring TabsPositionNote();

    private:
        bool _ClassicVerticalTabsOn() const;
        winrt::Windows::Foundation::Collections::IObservableVector<Editor::EnumEntry> _TabsPositionList;
        winrt::Windows::Foundation::Collections::IMap<Model::TabsPosition, Editor::EnumEntry> _TabsPositionMap;
    };
};

namespace winrt::Microsoft::Terminal::Settings::Editor::factory_implementation
{
    BASIC_FACTORY(GlobalAppearanceViewModel);
}
