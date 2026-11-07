// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "GlobalAppearance.h"
#include "GlobalAppearance.g.cpp"

#include <WtExeUtils.h>

using namespace winrt;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Navigation;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::Terminal::Settings::Model;
using namespace winrt::Windows::Foundation::Collections;

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    GlobalAppearance::GlobalAppearance()
    {
        InitializeComponent();
    }

    void GlobalAppearance::OnNavigatedTo(const NavigationEventArgs& e)
    {
        const auto args = e.Parameter().as<Editor::NavigateToPageArgs>();
        _ViewModel = args.ViewModel().as<Editor::GlobalAppearanceViewModel>();
        BringIntoViewWhenLoaded(args.ElementToFocus());

        TraceLoggingWrite(
            g_hTerminalSettingsEditorProvider,
            "NavigatedToPage",
            TraceLoggingDescription("Event emitted when the user navigates to a page in the settings UI"),
            TraceLoggingValue("globalAppearance", "PageId", "The identifier of the page that was navigated to"),
            TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
            TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));
    }

    std::array<RadioButton, 3> GlobalAppearance::_themeCards()
    {
        return { ThemeLightCard(), ThemeDarkCard(), ThemeSystemCard() };
    }

    // The theme cards behave like a single radio group: one tab stop (the
    // checked card), and the arrow keys move between and select cards.
    void GlobalAppearance::_UpdateThemeCardTabStops()
    {
        const auto cards = _themeCards();
        const auto anyChecked = std::any_of(cards.begin(), cards.end(), [](const auto& card) {
            return card.IsChecked() && card.IsChecked().Value();
        });
        for (size_t i = 0; i < cards.size(); ++i)
        {
            const auto checked = cards[i].IsChecked() && cards[i].IsChecked().Value();
            cards[i].IsTabStop(checked || (!anyChecked && i == 0));
        }
    }

    void GlobalAppearance::ThemeCards_Loaded(const IInspectable&, const RoutedEventArgs&)
    {
        _UpdateThemeCardTabStops();
    }

    void GlobalAppearance::ThemeCard_CheckedChanged(const IInspectable&, const RoutedEventArgs&)
    {
        _UpdateThemeCardTabStops();
    }

    void GlobalAppearance::ThemeCards_PreviewKeyDown(const IInspectable&, const Input::KeyRoutedEventArgs& e)
    {
        using winrt::Windows::System::VirtualKey;
        int delta = 0;
        switch (e.Key())
        {
        case VirtualKey::Left:
        case VirtualKey::Up:
            delta = -1;
            break;
        case VirtualKey::Right:
        case VirtualKey::Down:
            delta = 1;
            break;
        default:
            return;
        }
        if ((e.Key() == VirtualKey::Left || e.Key() == VirtualKey::Right) &&
            ThemeCards().FlowDirection() == winrt::Microsoft::UI::Xaml::FlowDirection::RightToLeft)
        {
            delta = -delta;
        }

        const auto cards = _themeCards();
        const auto focused = Input::FocusManager::GetFocusedElement(XamlRoot());
        int current = -1;
        for (int i = 0; i < static_cast<int>(cards.size()); ++i)
        {
            if (focused == cards[i])
            {
                current = i;
                break;
            }
        }
        if (current < 0)
        {
            return;
        }

        const auto count = static_cast<int>(cards.size());
        const auto& next = cards[(current + delta + count) % count];
        next.IsChecked(true);
        next.Focus(winrt::Microsoft::UI::Xaml::FocusState::Keyboard);
        e.Handled(true);
    }
}
