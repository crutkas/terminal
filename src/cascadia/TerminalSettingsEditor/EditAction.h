// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include "EditAction.g.h"
#include "ActionsViewModel.h"
#include "Utils.h"
#include "ViewModelHelpers.h"

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    struct EditAction : public HasScrollViewer<EditAction>, EditActionT<EditAction>
    {
    public:
        EditAction();
        void OnNavigatedTo(const winrt::Microsoft::UI::Xaml::Navigation::NavigationEventArgs& e);
        void OnNavigatedFrom(const winrt::Microsoft::UI::Xaml::Navigation::NavigationEventArgs& e);
        void ShortcutActionBox_SuggestionChosen(const winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox& sender, const winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBoxSuggestionChosenEventArgs& args);
        til::property_changed_event PropertyChanged;
        void ShortcutActionBox_PreviewKeyDown(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& args); void ShortcutActionBox_PreviewKeyUp(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& args);
        WINRT_OBSERVABLE_PROPERTY(Editor::CommandViewModel, ViewModel, PropertyChanged.raise, nullptr);
        void _ProposeAction(const winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox& box, const winrt::hstring& action);
        void ShortcutActionBox_GotFocus(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& args);
        void ShortcutActionBox_GettingFocus(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::GettingFocusEventArgs& args);
        void ShortcutActionBox_TextChanged(const winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox& sender, const winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBoxTextChangedEventArgs& args);
        void ShortcutActionBox_QuerySubmitted(const winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox& sender, const winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBoxQuerySubmittedEventArgs& args);
        void ShortcutActionBox_LostFocus(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& args);
        void BrowseButton_Loaded(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& args);
        winrt::hstring _ActionNamed(const winrt::hstring& text) const; void _ActionBoxEntered(const winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox& box); void _ActionBoxTextChanging(const winrt::Microsoft::UI::Xaml::Controls::TextBox& sender, const winrt::Microsoft::UI::Xaml::Controls::TextBoxTextChangingEventArgs& args);
    private:
        friend struct EditActionT<EditAction>; // for Xaml to bind events
        winrt::Microsoft::UI::Xaml::FrameworkElement::LayoutUpdated_revoker _layoutUpdatedRevoker;
        Editor::CommandViewModel::PropagateWindowRootRequested_revoker _propagateWindowRootRevoker;
        Editor::CommandViewModel::FocusContainer_revoker _focusContainerRevoker;
        winrt::Windows::Foundation::Collections::IObservableVector<winrt::hstring> _filteredActions{ nullptr };
        winrt::hstring _lastValidAction;
        winrt::hstring _currentActionFilter;
        bool _openSuggestionsOnFocus{ false };
        bool _isPageEntryFocus{ false }; bool _actionBoxFocused{ false }; bool _actionBoxKeyNav{ false }; bool _actionBoxEscaping{ false }; bool _actionBoxDraft{ false }; winrt::Microsoft::UI::Xaml::Controls::TextBox::TextChanging_revoker _actionBoxTextChanging;
    };
}

namespace winrt::Microsoft::Terminal::Settings::Editor::factory_implementation
{
    BASIC_FACTORY(EditAction);
}
