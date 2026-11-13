// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include "FilteredCommand.h"
#include "SuggestionsControl.g.h"
#include "AppCommandlineArgs.h"

#include <til/hash.h>

// fwdecl unittest classes
namespace TerminalAppLocalTests
{
    class TabTests;
};

namespace winrt::TerminalApp::implementation
{
    struct SuggestionsControl : SuggestionsControlT<SuggestionsControl>
    {
        SuggestionsControl();

        winrt::Windows::Foundation::Collections::IObservableVector<winrt::TerminalApp::FilteredCommand> FilteredActions();

        void SetCommands(const winrt::Windows::Foundation::Collections::IVector<Microsoft::Terminal::Settings::Model::Command>& actions);

        bool OnDirectKeyEvent(const uint32_t vkey, const uint8_t scanCode, const bool extended, const bool down);

        void SelectNextItem(const bool moveDown);

        void ScrollPageUp();
        void ScrollPageDown();
        void ScrollToTop();
        void ScrollToBottom();

        Microsoft::UI::Xaml::FrameworkElement SelectedItem();

        TerminalApp::SuggestionsMode Mode() const;
        void Mode(TerminalApp::SuggestionsMode mode);

        void Open(TerminalApp::SuggestionsMode mode,
                  const winrt::Windows::Foundation::Collections::IVector<Microsoft::Terminal::Settings::Model::Command>& commands,
                  winrt::hstring filterText,
                  winrt::Windows::Foundation::Point anchor,
                  winrt::Windows::Foundation::Size space,
                  float characterHeight);

        til::typed_event<winrt::TerminalApp::SuggestionsControl, Microsoft::Terminal::Settings::Model::Command> DispatchCommandRequested;
        til::typed_event<winrt::Windows::Foundation::IInspectable, Microsoft::Terminal::Settings::Model::Command> PreviewAction;

        til::property_changed_event PropertyChanged;
        WINRT_OBSERVABLE_PROPERTY(winrt::hstring, NoMatchesText, PropertyChanged.raise);
        WINRT_OBSERVABLE_PROPERTY(winrt::hstring, SearchBoxPlaceholderText, PropertyChanged.raise);
        WINRT_OBSERVABLE_PROPERTY(winrt::hstring, ControlName, PropertyChanged.raise);
        WINRT_OBSERVABLE_PROPERTY(winrt::hstring, ParentCommandName, PropertyChanged.raise);
        WINRT_OBSERVABLE_PROPERTY(winrt::hstring, ParsedCommandLineText, PropertyChanged.raise);

    private:
        struct winrt_object_hash
        {
            size_t operator()(const auto& value) const noexcept
            {
                return til::hash(winrt::get_abi(value));
            }
        };
        friend struct SuggestionsControlT<SuggestionsControl>; // for Xaml to bind events

        winrt::Windows::Foundation::Collections::IVector<winrt::TerminalApp::FilteredCommand> _allCommands{ nullptr };
        winrt::Windows::Foundation::Collections::IVector<winrt::TerminalApp::FilteredCommand> _currentNestedCommands{ nullptr };
        winrt::Windows::Foundation::Collections::IObservableVector<winrt::TerminalApp::FilteredCommand> _filteredActions{ nullptr };
        winrt::Windows::Foundation::Collections::IVector<winrt::TerminalApp::FilteredCommand> _nestedActionStack{ nullptr };

        TerminalApp::SuggestionsMode _mode{ TerminalApp::SuggestionsMode::Palette };
        TerminalApp::SuggestionsDirection _direction{ TerminalApp::SuggestionsDirection::TopDown };

        bool _lastFilterTextWasEmpty{ true };
        winrt::Windows::Foundation::Point _anchor;
        winrt::Windows::Foundation::Size _space;

        Microsoft::Terminal::Settings::Model::IActionMapView _actionMap{ nullptr };

        winrt::Microsoft::UI::Xaml::Controls::ListView::SizeChanged_revoker _sizeChangedRevoker;

        winrt::TerminalApp::PaletteItemTemplateSelector _itemTemplateSelector{ nullptr };
        std::unordered_map<Microsoft::UI::Xaml::DataTemplate, std::unordered_set<Microsoft::UI::Xaml::Controls::Primitives::SelectorItem, winrt_object_hash>, winrt_object_hash> _listViewItemsCache;
        Microsoft::UI::Xaml::DataTemplate _listItemTemplate;

        void _switchToMode();
        void _setDirection(TerminalApp::SuggestionsDirection direction);

        void _scrollToIndex(uint32_t index);

        void _updateUIForStackChange();
        void _updateFilteredActions();

        void _dispatchCommand(const winrt::TerminalApp::FilteredCommand& command);
        void _close();
        void _dismissPalette();

        void _recalculateTopMargin();

        void _filterTextChanged(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& args);
        void _previewKeyDownHandler(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e);
        void _keyUpHandler(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e);

        void _rootPointerPressed(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e);

        void _lostFocusHandler(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& args);
        void _backdropPointerPressed(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e);

        void _listItemClicked(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::Controls::ItemClickEventArgs& e);
        void _listItemSelectionChanged(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs& e);
        void _selectedCommandChanged(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& args);
        void _openTooltip(Microsoft::Terminal::Settings::Model::Command cmd);

        void _moveBackButtonClicked(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs&);
        void _updateCurrentNestedCommands(const winrt::Microsoft::Terminal::Settings::Model::Command& parentCommand);

        void _choosingItemContainer(const Microsoft::UI::Xaml::Controls::ListViewBase& sender, const Microsoft::UI::Xaml::Controls::ChoosingItemContainerEventArgs& args);
        void _containerContentChanging(const Microsoft::UI::Xaml::Controls::ListViewBase& sender, const Microsoft::UI::Xaml::Controls::ContainerContentChangingEventArgs& args);

        std::vector<winrt::TerminalApp::FilteredCommand> _collectFilteredActions();
        winrt::Windows::Foundation::Collections::IVector<winrt::TerminalApp::FilteredCommand> _commandsToFilter();
        std::wstring _getTrimmedInput();
        uint32_t _getNumVisibleItems();
        friend class TerminalAppLocalTests::TabTests;
    };
}

namespace winrt::TerminalApp::factory_implementation
{
    BASIC_FACTORY(SuggestionsControl);
}
