// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include "ColorSchemeViewModel.g.h"
#include "Utils.h"
#include "ViewModelHelpers.h"
#include "ColorSchemes.h"

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    inline constexpr uint8_t ColorTableDivider{ 8 };
    inline constexpr uint8_t ColorTableSize{ 16 };

    inline constexpr std::wstring_view ForegroundColorTag{ L"Foreground" };
    inline constexpr std::wstring_view BackgroundColorTag{ L"Background" };
    inline constexpr std::wstring_view CursorColorTag{ L"CursorColor" };
    inline constexpr std::wstring_view SelectionBackgroundColorTag{ L"SelectionBackground" };

    struct ColorSchemeViewModel : ColorSchemeViewModelT<ColorSchemeViewModel>, ViewModelHelper<ColorSchemeViewModel>
    {
    public:
        ColorSchemeViewModel(const Model::ColorScheme scheme, const Editor::ColorSchemesPageViewModel parentPageVM, const Model::CascadiaSettings& settings);

        winrt::hstring Name();
        void Name(winrt::hstring newName);
        hstring ToString();

        bool RequestRename(winrt::hstring newName);

        Editor::ColorTableEntry ColorEntryAt(uint32_t index);
        bool IsDefaultScheme();
        bool IsInUse();
        bool IsDark();
        winrt::Microsoft::UI::Xaml::Media::Brush BrushAt(uint32_t index);
        void RefreshIsDefault();
        bool IsEditable() const;

        void DeleteConfirmation_Click(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& e);
        void SetAsDefault_Click(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& e);
        void Duplicate_Click(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& e);

        // DON'T YOU DARE ADD A `WINRT_CALLBACK(PropertyChanged` TO A CLASS DERIVED FROM ViewModelHelper. Do this instead:
        using ViewModelHelper<ColorSchemeViewModel>::PropertyChanged;

        WINRT_PROPERTY(winrt::Windows::Foundation::Collections::IVector<Editor::ColorTableEntry>, NonBrightColorTable, nullptr);
        WINRT_PROPERTY(winrt::Windows::Foundation::Collections::IVector<Editor::ColorTableEntry>, BrightColorTable, nullptr);

        WINRT_OBSERVABLE_PROPERTY(Editor::ColorTableEntry, ForegroundColor, _propertyChangedHandlers, nullptr);
        WINRT_OBSERVABLE_PROPERTY(Editor::ColorTableEntry, BackgroundColor, _propertyChangedHandlers, nullptr);
        WINRT_OBSERVABLE_PROPERTY(Editor::ColorTableEntry, CursorColor, _propertyChangedHandlers, nullptr);
        WINRT_OBSERVABLE_PROPERTY(Editor::ColorTableEntry, SelectionBackgroundColor, _propertyChangedHandlers, nullptr);

    private:
        winrt::hstring _Name;
        Model::ColorScheme _scheme;
        Model::CascadiaSettings _settings;
        weak_ref<Editor::ColorSchemesPageViewModel> _parentPageVM{ nullptr };

        void _ColorEntryChangedHandler(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::Data::PropertyChangedEventArgs& args);
    };

    struct ColorTableEntry : ColorTableEntryT<ColorTableEntry>
    {
    public:
        ColorTableEntry(uint8_t index, winrt::Windows::UI::Color color);
        ColorTableEntry(std::wstring_view tag, winrt::Windows::UI::Color color);

        hstring AccessibleName() const
        {
            return til::hstring_format(FMT_COMPILE(L"{} RGB({}, {}, {})"), _Name, _Color.R, _Color.G, _Color.B);
        }

        hstring NameWithHexCode() const
        {
            return til::hstring_format(FMT_COMPILE(L"{} #{:02X}{:02X}{:02X}"), _Name, _Color.R, _Color.G, _Color.B);
        }

        til::property_changed_event PropertyChanged;
        WINRT_OBSERVABLE_PROPERTY(winrt::Windows::UI::Color, Color, PropertyChanged.raise);
        WINRT_OBSERVABLE_PROPERTY(winrt::hstring, Name, PropertyChanged.raise);
        WINRT_OBSERVABLE_PROPERTY(IInspectable, Tag, PropertyChanged.raise);

    private:
        winrt::Windows::UI::Color _color;

        void _PropertyChangedHandler(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::Data::PropertyChangedEventArgs& args);
    };
};
