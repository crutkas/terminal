// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include "pch.h"
#include "Utils.h"
#include <winrt/Microsoft.Terminal.Settings.Editor.h>
#include <unordered_set>

using namespace winrt;
using namespace winrt::Windows::System;
using namespace winrt::Windows::Foundation;
using namespace winrt::Microsoft::UI::Xaml;

namespace winrt::Microsoft::Terminal::Settings
{
    // Method Description:
    // - Depth-first search of the logical+visual tree under "node" for "target". We must walk
    //   both because logical properties (i.e. SettingsExpander.Items) may hold the target before its
    //   template/visual tree is realized, so VisualTreeHelper alone can miss it. On the way
    //   back up, any SettingsExpander on the path to the target is expanded, so a target
    //   nested inside collapsed expanders becomes visible. Short-circuits as soon as the
    //   target is found.
    // - "visited" dedupes nodes reachable through both the logical tree (i.e. SettingsExpander/
    //   ContentPresenter/Border/Panel children) and the visual tree (VisualTreeHelper)
    //   so we don't re-scan the same subtree more than once.
    // Arguments:
    // - node - the root of the subtree to search
    // - target - the control we're looking for
    // - visited - set of visited nodes, shared across the whole recursive search
    // - expandedAny - set to true if an ancestor SettingsExpander was flipped from collapsed to
    //                 expanded, so callers know whether to wait for its expand animation to finish
    // Return Value:
    // - true if "target" was found in node's subtree, false otherwise
    static bool _expandAncestorsToReveal(const DependencyObject& node, const DependencyObject& target, std::unordered_set<::IInspectable*>& visited, bool& expandedAny)
    {
        if (node == target)
        {
            return true;
        }

        // Use winrt::get_abi() over `.as<IInspectable>()` cast to avoid addref/release
        const auto identity = static_cast<::IInspectable*>(winrt::get_abi(node));
        if (!visited.insert(identity).second)
        {
            // Already processed via another path
            return false;
        }

        const auto recurse = [&](const auto& obj) {
            if (const auto child = obj.try_as<DependencyObject>())
            {
                return _expandAncestorsToReveal(child, target, visited, expandedAny);
            }
            return false;
        };

        auto found = false;
        if (const auto expander = node.try_as<Editor::SettingsExpander>())
        {
            found = recurse(expander.Content()) || recurse(expander.ItemsHeader()) || recurse(expander.ItemsFooter());
            if (!found)
            {
                if (const auto items = expander.Items())
                {
                    for (const auto& item : items)
                    {
                        if (recurse(item))
                        {
                            found = true;
                            break;
                        }
                    }
                }
            }
        }
        else if (const auto presenter = node.try_as<Controls::ContentPresenter>())
        {
            found = recurse(presenter.Content());
        }
        else if (const auto border = node.try_as<Controls::Border>())
        {
            found = recurse(border.Child());
        }
        else if (const auto panel = node.try_as<Controls::Panel>())
        {
            for (const auto& child : panel.Children())
            {
                if (recurse(child))
                {
                    found = true;
                    break;
                }
            }
        }

        if (!found)
        {
            const auto visualCount = Media::VisualTreeHelper::GetChildrenCount(node);
            for (int32_t i = 0; i < visualCount; ++i)
            {
                if (recurse(Media::VisualTreeHelper::GetChild(node, i)))
                {
                    found = true;
                    break;
                }
            }
        }

        if (found)
        {
            if (const auto expander = node.try_as<Editor::SettingsExpander>())
            {
                if (!expander.IsExpanded())
                {
                    expander.IsExpanded(true);
                    expandedAny = true;
                }
            }
        }
        return found;
    }

    hstring GetSelectedItemTag(const winrt::Windows::Foundation::IInspectable& comboBoxAsInspectable)
    {
        auto comboBox = comboBoxAsInspectable.as<Controls::ComboBox>();
        auto selectedOption = comboBox.SelectedItem().as<Controls::ComboBoxItem>();

        return unbox_value<hstring>(selectedOption.Tag());
    }

    hstring LocalizedNameForEnumName(const std::wstring_view sectionAndEnumType, const std::wstring_view enumValue, const std::wstring_view propertyType)
    {
        // Uppercase the first letter to conform to our current Resource keys
        auto fmtKey = fmt::format(FMT_COMPILE(L"{}{}{}/{}"), sectionAndEnumType, static_cast<wchar_t>(std::towupper(enumValue[0])), enumValue.substr(1), propertyType);
        return GetLibraryResourceString(fmtKey);
    }

    hstring ColorToHexString(const winrt::Windows::UI::Color& color)
    {
        return hstring{ fmt::format(FMT_COMPILE(L"#{:02X}{:02X}{:02X}"), color.R, color.G, color.B) };
    }

    hstring FormatAccessibleName(const std::wstring_view headerResourceKey, const std::wstring_view value)
    {
        return til::hstring_format(FMT_COMPILE(L"{}: {}"), GetLibraryResourceString(headerResourceKey), value);
    }

    // Returns the control that should actually receive focus for a resolved
    // search-navigation target.
    Controls::Control ResolveFocusTarget(const Controls::Control& element)
    {
        if (!element)
        {
            return element;
        }

        winrt::Windows::Foundation::IInspectable content{ nullptr };
        if (const auto expander = element.try_as<Editor::SettingsExpander>())
        {
            content = expander.Content();
        }
        else if (const auto card = element.try_as<Editor::SettingsCard>())
        {
            content = card.Content();
        }

        if (content)
        {
            if (const auto contentControl = content.try_as<Controls::Control>())
            {
                return contentControl;
            }
        }
        return element;
    }

    safe_void_coroutine ExpandAncestorsAndBringIntoView(FrameworkElement root, Controls::Control control)
    {
        if (!control)
        {
            co_return;
        }

        if (root)
        {
            std::unordered_set<::IInspectable*> visited;
            auto expandedAny = false;
            _expandAncestorsToReveal(root, control, visited, expandedAny);

            // Force a layout pass so the now-visible content is realized/measured
            // before we bring it into view.
            root.UpdateLayout();

            if (expandedAny)
            {
                // SettingsExpander's expand animation slides its content in via a RenderTransform
                // over 0:0:0.333 (see SettingsControlsStyle.xaml). UpdateLayout()
                // above already reflects the final layout size, but StartBringIntoView() below
                // measures the current (still-animating) visual position, so calling it too early
                // undershoots the scroll target. Wait out the animation first.
                const auto dispatcher = control.DispatcherQueue();
                co_await winrt::resume_after(std::chrono::milliseconds{ 333 });
                co_await wil::resume_foreground(dispatcher);
            }
        }

        control.StartBringIntoView();
        control.Focus(FocusState::Programmatic);
    }

    // Depth-first search of the visual tree under 'root' for the first KeyChordListener.
    Editor::KeyChordListener FindKeyChordListener(const DependencyObject& root)
    {
        if (!root)
        {
            return nullptr;
        }
        if (const auto listener = root.try_as<Editor::KeyChordListener>())
        {
            return listener;
        }
        const auto count = Media::VisualTreeHelper::GetChildrenCount(root);
        for (int32_t i = 0; i < count; ++i)
        {
            const auto child = Media::VisualTreeHelper::GetChild(root, i);
            if (const auto found = FindKeyChordListener(child))
            {
                return found;
            }
        }
        return nullptr;
    }

    // Depth-first search of the visual tree under 'root' for the first focusable, visible
    // control (e.g. a key chord row's edit pencil), used to restore focus to a row after it
    // leaves edit mode.
    Controls::Control FindFirstFocusable(const DependencyObject& root)
    {
        if (!root)
        {
            return nullptr;
        }
        if (const auto control = root.try_as<Controls::Control>())
        {
            if (control.IsTabStop() && control.IsEnabled() && control.Visibility() == Visibility::Visible)
            {
                return control;
            }
        }
        const auto count = Media::VisualTreeHelper::GetChildrenCount(root);
        for (int32_t i = 0; i < count; ++i)
        {
            const auto child = Media::VisualTreeHelper::GetChild(root, i);
            if (const auto found = FindFirstFocusable(child))
            {
                return found;
            }
        }
        return nullptr;
    }

    // An AutoSuggestBox's LostFocus also fires when focus moves into its own suggestion list (in a popup,
    // outside the box's visual tree), and its GotFocus can fire again while focus never left it (Esc in a
    // box focused with the mouse, #45). Says whether focus really left the box, and clears inBox when it
    // did. Focus that left the window (none) hasn't left the box: it comes back to it.
    bool LeavingSuggestBox(const Controls::AutoSuggestBox& box, bool& inBox)
    {
        const auto root = box.XamlRoot();
        const auto focused = root ? Input::FocusManager::GetFocusedElement(root).try_as<DependencyObject>() : nullptr;
        if (!focused)
        {
            return false;
        }
        for (auto node = focused; node; node = Media::VisualTreeHelper::GetParent(node))
        {
            const auto element = node.try_as<FrameworkElement>();
            if (node == box || (element && element.Name() == L"SuggestionsList"))
            {
                return false;
            }
        }
        inBox = false;
        return true;
    }

    // Keys that move the highlight through a suggestion list. A suggestion they highlight is tentative
    // (Enter commits it, Esc drops it); one picked with the mouse or through UI Automation is chosen (#44).
    bool IsSuggestKeyNavigation(const VirtualKey key)
    {
        return key == VirtualKey::Up || key == VirtualKey::Down || key == VirtualKey::PageUp || key == VirtualKey::PageDown;
    }

    // The TextBox in an AutoSuggestBox's template. Its TextChanging is raised as you type; the box's own
    // TextChanged comes 150 ms after the last change, so a quick Tab would leave before it (#44).
    Controls::TextBox SuggestBoxTextBox(const Controls::AutoSuggestBox& box)
    {
        std::vector<DependencyObject> stack{ box };
        while (!stack.empty())
        {
            const auto node = stack.back();
            stack.pop_back();
            if (const auto textBox = node.try_as<Controls::TextBox>())
            {
                return textBox;
            }
            for (auto i = Media::VisualTreeHelper::GetChildrenCount(node); i > 0; --i)
            {
                stack.push_back(Media::VisualTreeHelper::GetChild(node, i - 1));
            }
        }
        return nullptr;
    }

    // Marks an AutoSuggestBox that holds text you typed and haven't chosen or left with. Esc in it drops
    // that text, so the GitHub-style sheet lets Esc reach the box instead of closing over it (#46). It's an
    // attached property, so each box (in each window) keeps its own.
    static DependencyProperty s_suggestBoxDraftProperty{ nullptr };

    void SetSuggestBoxDraft(const Controls::AutoSuggestBox& box, const bool draft)
    {
        if (!s_suggestBoxDraftProperty)
        {
            s_suggestBoxDraftProperty = DependencyProperty::RegisterAttached(L"SuggestBoxDraft", xaml_typename<bool>(), xaml_typename<Editor::MainPage>(), PropertyMetadata{ box_value(false) });
        }
        box.SetValue(s_suggestBoxDraftProperty, box_value(draft));
    }

    bool SuggestBoxHasDraft(const Controls::AutoSuggestBox& box)
    {
        return s_suggestBoxDraftProperty && unbox_value_or<bool>(box.GetValue(s_suggestBoxDraftProperty), false);
    }
}
