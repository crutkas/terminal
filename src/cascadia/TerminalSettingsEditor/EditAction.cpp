// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "EditAction.h"
#include "EditAction.g.cpp"
#include "LibraryResources.h"
#include "../TerminalSettingsModel/AllShortcutActions.h"

using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml::Navigation;
using namespace winrt::Windows::Foundation::Collections;

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    // Depth-first search of the visual tree under 'root' for the first TextBox (the AutoSuggestBox's
    // inner editable TextBox), so we can select its text on focus.
    static Controls::TextBox _findChildTextBox(const Microsoft::UI::Xaml::DependencyObject& root)
    {
        if (!root)
        {
            return nullptr;
        }
        if (const auto textBox = root.try_as<Controls::TextBox>())
        {
            return textBox;
        }
        const auto count = Microsoft::UI::Xaml::Media::VisualTreeHelper::GetChildrenCount(root);
        for (int32_t i = 0; i < count; ++i)
        {
            const auto child = Microsoft::UI::Xaml::Media::VisualTreeHelper::GetChild(root, i);
            if (const auto found = _findChildTextBox(child))
            {
                return found;
            }
        }
        return nullptr;
    }

    EditAction::EditAction()
    {
        InitializeComponent();

        ActionType().Header(box_value(RS_(L"Actions_ShortcutAction/Text")));
        ActionName().Header(box_value(RS_(L"Actions_Name/Text")));
        Automation::AutomationProperties::SetName(KeyBindingsContainer(), RS_(L"EditAction_KeyBindings/Text"));
        Automation::AutomationProperties::SetName(AdditionalCustomizationsContainer(), RS_(L"EditAction_AdditionalCustomizations/Text"));
        Automation::AutomationProperties::SetName(NewKeyBinding(), RS_(L"EditAction_NewKeyBinding/Header"));
        Automation::AutomationProperties::SetName(DeleteCommand(), RS_(L"Actions_DeleteButton2/Text"));
    }

    // The browse buttons live inside data templates, so we can't reference them by name.
    // They only display an icon, so pull their accessible name from the tooltip resource as they're loaded.
    void EditAction::BrowseButton_Loaded(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto& element{ sender.try_as<DependencyObject>() })
        {
            Automation::AutomationProperties::SetName(element, RS_(L"Actions_Browse/[using:Microsoft.UI.Xaml.Controls]ToolTipService/ToolTip"));
        }
    }

    void EditAction::OnNavigatedTo(const NavigationEventArgs& e)
    {
        const auto args = e.Parameter().as<Editor::NavigateToPageArgs>();
        _ViewModel = args.ViewModel().as<Editor::CommandViewModel>();

        // Suppress opening the suggestion list for the whole page-entry window; see LostFocus.
        _isPageEntryFocus = true; _actionBoxFocused = false;
        _propagateWindowRootRevoker = _ViewModel.PropagateWindowRootRequested(
            winrt::auto_revoke,
            [windowRoot = args.WindowRoot()](const IInspectable&, const Editor::ArgWrapper& wrapper) {
                if (wrapper)
                {
                    wrapper.WindowRoot(windowRoot);
                }
            });
        auto weakThis = get_weak();
        _focusContainerRevoker = _ViewModel.FocusContainer(
            winrt::auto_revoke,
            [weakThis](const auto&, const auto& args) {
                if (auto page{ weakThis.get() })
                {
                    if (auto kcVM{ args.try_as<KeyChordViewModel>() })
                    {
                        // Realize the containers in case this key chord was newly added.
                        page->KeyChordItems().UpdateLayout();
                        if (const auto& container = page->KeyChordItems().ContainerFromItem(*kcVM))
                        {
                            const auto root = container.try_as<DependencyObject>();
                            if (kcVM->IsInEditMode())
                            {
                                // Focus the editable listener so the user can type a chord.
                                if (const auto listener = FindKeyChordListener(root))
                                {
                                    listener.FocusInput();
                                    return;
                                }
                            }
                            // Otherwise (left edit mode) return focus to the row's first
                            // focusable control (the edit pencil).
                            if (const auto focusable = FindFirstFocusable(root))
                            {
                                focusable.Focus(FocusState::Programmatic);
                            }
                        }
                    }
                }
            });
        _layoutUpdatedRevoker = LayoutUpdated(winrt::auto_revoke, [this](auto /*s*/, auto /*e*/) {
            // Only let this succeed once.
            _layoutUpdatedRevoker.revoke();

            // Page-entry focus goes to "Shortcut type". A key chord row is only ever put into
            // edit mode from this page (via "Add key binding"), which focuses its listener
            // through the FocusContainer handler above.
            ShortcutActionBox().Focus(FocusState::Programmatic);
        });

        // Initialize AutoSuggestBox with current action and store last valid action
        if (_ViewModel.ProposedShortcutActionName())
        {
            const auto currentAction = winrt::unbox_value<winrt::hstring>(_ViewModel.ProposedShortcutActionName());
            ShortcutActionBox().Text(currentAction);
            _lastValidAction = currentAction;
        }
    }

    void EditAction::OnNavigatedFrom(const NavigationEventArgs& /*e*/)
    {
        _focusContainerRevoker.revoke();
        _propagateWindowRootRevoker.revoke();
        _layoutUpdatedRevoker.revoke();

        if (_ViewModel)
        {
            // A key chord the user started but never accepted was never written to the settings
            // model. Drop it, so an empty row doesn't linger on the Actions page.
            get_self<CommandViewModel>(_ViewModel)->CancelPendingKeyChordEdit();
        }
    }

    void EditAction::ShortcutActionBox_GettingFocus(const IInspectable& /*sender*/, const Microsoft::UI::Xaml::Input::GettingFocusEventArgs& args)
    {
        // Open on Tab, but not on page entry.
        // FocusState is unreliable, so use InputDevice: "Keyboard" means we tabbed to focus.
        _openSuggestionsOnFocus = args.InputDevice() == Microsoft::UI::Xaml::Input::FocusInputDeviceKind::Keyboard && !_isPageEntryFocus;
    }

    void EditAction::ShortcutActionBox_GotFocus(const IInspectable& sender, const RoutedEventArgs&)
    {
        const auto box = sender.as<AutoSuggestBox>();
        if (std::exchange(_actionBoxFocused, true)) { return; } _ActionBoxEntered(box); // not when raised again while focus never left the box (#45)
        // Seeding ItemsSource inside this branch is intentional: assigning it on a focused
        // AutoSuggestBox opens the popup on its own. Typing filters via ShortcutActionBox_TextChanged.
        if (_openSuggestionsOnFocus)
        {
            // Only rebuild the list if we don't have a cached list or if the cached list is filtered
            if (!_filteredActions || !_currentActionFilter.empty())
            {
                // Open the suggestions list with all available actions
                std::vector<winrt::hstring> allActions;
                for (const auto& action : _ViewModel.AvailableShortcutActions())
                {
                    allActions.push_back(action);
                }

                _filteredActions = winrt::single_threaded_observable_vector(std::move(allActions));
                _currentActionFilter = L"";
                box.ItemsSource(_filteredActions);
            }
            box.IsSuggestionListOpen(true);
        }

        // Select all current text so the user can immediately overwrite it. AutoSuggestBox has no
        // SelectAll, so use the inner TextBox.
        if (const auto textBox = _findChildTextBox(box.as<Microsoft::UI::Xaml::DependencyObject>()))
        {
            textBox.SelectAll();
        }
    }

    void EditAction::ShortcutActionBox_TextChanged(const AutoSuggestBox& sender, const AutoSuggestBoxTextChangedEventArgs& args)
    {
        if (args.Reason() == AutoSuggestionBoxTextChangeReason::UserInput)
        {
            const auto searchText = sender.Text();
            std::vector<winrt::hstring> filtered;

            for (const auto& action : _ViewModel.AvailableShortcutActions())
            {
                // TODO: Update this to use fzf later
                if (til::contains_linguistic_insensitive(action, searchText))
                {
                    filtered.push_back(action);
                }
            }

            _filteredActions = winrt::single_threaded_observable_vector(std::move(filtered));
            _currentActionFilter = searchText;
            sender.ItemsSource(_filteredActions);
        }
    }

    void EditAction::ShortcutActionBox_QuerySubmitted(const AutoSuggestBox& sender, const AutoSuggestBoxQuerySubmittedEventArgs& args)
    {
        const auto submittedText = winrt::unbox_value_or<winrt::hstring>(args.ChosenSuggestion(), args.QueryText());

        for (const auto& action : _ViewModel.AvailableShortcutActions())
        {
            if (til::compare_linguistic_insensitive(action, submittedText) == 0)
            {
                _ProposeAction(sender, action);
                _lastValidAction = action;
                return;
            }
        }

        // If we get here, we never found a match.
        // Revert to the last valid action
        sender.Text(_lastValidAction);
    }

    void EditAction::ShortcutActionBox_LostFocus(const IInspectable& sender, const RoutedEventArgs&)
    {
        _isPageEntryFocus = false;
        const auto box = sender.as<AutoSuggestBox>();
        if (!LeavingSuggestBox(box, _actionBoxFocused)) { return; } // focus went into its own list, or never left (#45)
        // Leaving with your own edit in the box chooses it if it's an action's exact name (any case) (#44). Esc, Enter, a picked suggestion
        // and an arrow-key highlight aren't your own edit. Otherwise put back the last valid action (the box also reverts its query).
        if (const auto action = std::exchange(_actionBoxDraft, false) ? _ActionNamed(SuggestBoxTextBox(box) ? SuggestBoxTextBox(box).Text() : box.Text()) : winrt::hstring{}; !action.empty()) { _ProposeAction(box, action); _lastValidAction = action; return; }
        const auto currentText = box.Text();
        if (currentText != _lastValidAction && !_lastValidAction.empty())
        {
            box.Text(_lastValidAction);
        }
    }

    // Submitting picks an action (a chosen suggestion, or typed text in any case). The box shows
    // its proper name, and the command only changes if the action did: proposing the same action
    // again would reset its arguments, and copy an in-box action into the user's settings (#33).
    void EditAction::_ProposeAction(const AutoSuggestBox& box, const winrt::hstring& action)
    {
        box.Text(action); _actionBoxDraft = false;
        if (action != _lastValidAction)
        {
            _ViewModel.ProposedShortcutActionName(winrt::box_value(action));
        }
    }

    // A suggestion picked with the mouse or through UI Automation (a screen reader) is chosen. One the
    // arrow keys highlight is tentative: Enter chooses it (QuerySubmitted), Esc or Tab drops it (#44).
    void EditAction::ShortcutActionBox_SuggestionChosen(const AutoSuggestBox& sender, const AutoSuggestBoxSuggestionChosenEventArgs& args)
    {
        if (_actionBoxKeyNav)
        {
            return;
        }
        if (const auto action = _ActionNamed(winrt::unbox_value_or<winrt::hstring>(args.SelectedItem(), winrt::hstring{})); !action.empty())
        {
            _ProposeAction(sender, action);
            _lastValidAction = action;
        }
    }

    // An arrow key's highlight and Esc's revert happen while that key is down, so text changes then aren't
    // your own edit (and a key that highlights nothing leaves no flag behind). Esc also drops your edit.
    void EditAction::ShortcutActionBox_PreviewKeyDown(const IInspectable& /*sender*/, const Input::KeyRoutedEventArgs& args)
    {
        _actionBoxKeyNav = IsSuggestKeyNavigation(args.Key());
        _actionBoxEscaping = args.Key() == winrt::Windows::System::VirtualKey::Escape;
        if (_actionBoxEscaping)
        {
            _actionBoxDraft = false;
        }
    }

    void EditAction::ShortcutActionBox_PreviewKeyUp(const IInspectable& /*sender*/, const Input::KeyRoutedEventArgs& /*args*/)
    {
        _actionBoxKeyNav = false;
        _actionBoxEscaping = false;
    }

    // Focus came into the box: nothing is edited yet. Watch its TextBox, which reports each change as it
    // happens (typing, paste, IME, UI Automation); the box's TextChanged comes 150 ms later.
    void EditAction::_ActionBoxEntered(const AutoSuggestBox& box)
    {
        _actionBoxDraft = _actionBoxKeyNav = _actionBoxEscaping = false;
        if (const auto textBox = SuggestBoxTextBox(box))
        {
            _actionBoxTextChanging = textBox.TextChanging(winrt::auto_revoke, { get_weak(), &EditAction::_ActionBoxTextChanging });
        }
    }

    void EditAction::_ActionBoxTextChanging(const Controls::TextBox& /*sender*/, const Controls::TextBoxTextChangingEventArgs& args)
    {
        if (args.IsContentChanging())
        {
            _actionBoxDraft = !_actionBoxKeyNav && !_actionBoxEscaping;
        }
    }

    // The available action with this name, in any case; empty if there's none.
    winrt::hstring EditAction::_ActionNamed(const winrt::hstring& text) const
    {
        for (const auto& action : _ViewModel.AvailableShortcutActions())
        {
            if (til::compare_linguistic_insensitive(action, text) == 0)
            {
                return action;
            }
        }
        return {};
    }
}
