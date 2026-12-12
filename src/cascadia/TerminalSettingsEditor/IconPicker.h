// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include "IconPicker.g.h"
#include "EnumEntry.h"
#include "Utils.h"
#include "cppwinrt_utils.h"

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    struct IconPicker : public HasScrollViewer<IconPicker>, IconPickerT<IconPicker>
    {
    public:
        IconPicker();

        static constexpr std::wstring_view HideIconValue{ L"none" };
        static Microsoft::UI::Xaml::Controls::IconSource BuiltInIconConverter(const winrt::Windows::Foundation::IInspectable& iconVal);
        static winrt::Windows::Foundation::Collections::IObservableVector<Editor::EnumEntry> BuiltInIcons() noexcept;
        static winrt::Windows::Foundation::Collections::IObservableVector<Editor::EnumEntry> IconTypes() noexcept;

        winrt::Windows::Foundation::Collections::IObservableVector<Editor::EnumEntry> FilteredBuiltInIconList();
        safe_void_coroutine Icon_Click(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& e);
        void BuiltInIconPicker_GotFocus(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& e);
        void BuiltInIconPicker_TextChanged(const winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox& sender, const Microsoft::UI::Xaml::Controls::AutoSuggestBoxTextChangedEventArgs& e);
        void BuiltInIconPicker_QuerySubmitted(const winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox& sender, const Microsoft::UI::Xaml::Controls::AutoSuggestBoxQuerySubmittedEventArgs& e);
        void BuiltInIconPicker_SuggestionChosen(const winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox& sender, const Microsoft::UI::Xaml::Controls::AutoSuggestBoxSuggestionChosenEventArgs& e);
        winrt::Windows::Foundation::IInspectable CurrentIconType() const noexcept { return _currentIconType; }
        void CurrentIconType(const winrt::Windows::Foundation::IInspectable& value);
        void BuiltInIconPicker_LostFocus(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& e);
        Editor::IHostedInWindow WindowRoot() const noexcept { return _weakWindowRoot.get(); }
        void WindowRoot(const Editor::IHostedInWindow& value) noexcept { _weakWindowRoot = value; }
        void BuiltInIconPicker_PreviewKeyDown(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e); void BuiltInIconPicker_PreviewKeyUp(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e);
        bool UsingNoIcon() const;
        bool UsingBuiltInIcon() const;
        bool UsingEmojiIcon() const;
        bool UsingImageIcon() const;

        til::property_changed_event PropertyChanged;
        WINRT_OBSERVABLE_PROPERTY(hstring, CurrentEmojiIcon, PropertyChanged.raise);
        WINRT_OBSERVABLE_PROPERTY(Editor::EnumEntry, CurrentBuiltInIcon, PropertyChanged.raise, nullptr);

        DEPENDENCY_PROPERTY(hstring, CurrentIconPath);

    private:
        static winrt::Windows::Foundation::Collections::IObservableVector<Editor::EnumEntry> _BuiltInIcons;
        static winrt::Windows::Foundation::Collections::IObservableVector<Editor::EnumEntry> _IconTypes;
        winrt::Windows::Foundation::Collections::IObservableVector<Editor::EnumEntry> _filteredBuiltInIcons;
        std::wstring _iconFilter;
        winrt::Windows::Foundation::IInspectable _currentIconType{};
        winrt::hstring _lastIconPath;
        winrt::weak_ref<Editor::IHostedInWindow> _weakWindowRoot;
        bool _iconBoxFocused{ false }; bool _iconBoxKeyNav{ false }; bool _iconBoxEscaping{ false }; bool _iconBoxDraft{ false }; winrt::Microsoft::UI::Xaml::Controls::TextBox::TextChanging_revoker _iconBoxTextChanging;
        static void _InitializeProperties();
        static void _OnCurrentIconPathChanged(const Microsoft::UI::Xaml::DependencyObject& d, const Microsoft::UI::Xaml::DependencyPropertyChangedEventArgs& e);
        Editor::EnumEntry _IconNamed(std::wstring_view name) const; void _OpenAllIcons(const winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox& box); void _IconBoxTextChanging(const winrt::Microsoft::UI::Xaml::Controls::TextBox& sender, const winrt::Microsoft::UI::Xaml::Controls::TextBoxTextChangingEventArgs& args);
        void _DeduceCurrentIconType();
        void _DeduceCurrentBuiltInIcon();
        void _updateIconFilter(std::wstring_view filter);
        void _updateFilteredIconList();
    };
}

namespace winrt::Microsoft::Terminal::Settings::Editor::factory_implementation
{
    BASIC_FACTORY(IconPicker);
}
