// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "TabHeaderControl.h"

#include "TabHeaderControl.g.cpp"

using namespace winrt;
using namespace winrt::Microsoft::UI::Xaml;

namespace winrt::TerminalApp::implementation
{
    TabHeaderControl::TabHeaderControl()
    {
        InitializeComponent();
    }

    // The rename box is x:Load="False": it (and the text-editing stack a TextBox
    // brings in) is only created the first time a tab is renamed.
    Microsoft::UI::Xaml::Controls::TextBox TabHeaderControl::_EnsureRenamer()
    {
        if (const auto existing = HeaderRenamerTextBox())
        {
            return existing;
        }
        FindName(L"HeaderRenamerTextBox");
        const auto box = HeaderRenamerTextBox();

        // We'll only process the KeyUp event if we received an initial KeyDown event first.
        // Avoids issue immediately closing the tab rename when we see the enter KeyUp event that was
        // sent to the command palette to trigger the openTabRenamer action in the first place.
        box.KeyDown([&](auto&&, auto&& e) {
            _receivedKeyDown = true;

            // GH#9632 - mark navigation buttons as handled.
            // This should prevent the tab view to use this key for navigation between tabs
            if (e.OriginalKey() == winrt::Windows::System::VirtualKey::Down ||
                e.OriginalKey() == winrt::Windows::System::VirtualKey::Up ||
                e.OriginalKey() == winrt::Windows::System::VirtualKey::Left ||
                e.OriginalKey() == winrt::Windows::System::VirtualKey::Right)
            {
                e.Handled(true);
            }
        });

        // NOTE: (Preview)KeyDown does not work here. If you use that, we'll
        // remove the TextBox from the UI tree, then the following KeyUp
        // will bubble to the NewTabButton, which we don't want to have
        // happen.
        box.KeyUp([&](auto&&, const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e) {
            if (_receivedKeyDown)
            {
                if (e.OriginalKey() == winrt::Windows::System::VirtualKey::Enter)
                {
                    // User is done making changes, close the rename box
                    _CloseRenameBox();
                }
                else if (e.OriginalKey() == winrt::Windows::System::VirtualKey::Escape)
                {
                    // User wants to discard the changes they made,
                    // set _renameCancelled to true and close the rename box
                    _renameCancelled = true;
                    _CloseRenameBox();
                }
            }
        });
        return box;
    }

    // Method Description:
    // - Returns true if we're in the middle of a tab rename. This is used to
    //   mitigate GH#10112.
    // Arguments:
    // - <none>
    // Return Value:
    // - true if the renamer is open.
    bool TabHeaderControl::InRename()
    {
        const auto box = HeaderRenamerTextBox();
        return box && Microsoft::UI::Xaml::Visibility::Visible == box.Visibility();
    }

    // A custom tab color is shown as a slim bar under the title rather than
    // filling the whole tab.
    void TabHeaderControl::SetTabColor(const winrt::Windows::Foundation::IReference<winrt::Windows::UI::Color>& color)
    {
        if (color)
        {
            TabColorBar().Background(Microsoft::UI::Xaml::Media::SolidColorBrush{ color.Value() });
            TabColorBar().Visibility(Microsoft::UI::Xaml::Visibility::Visible);
        }
        else
        {
            TabColorBar().Visibility(Microsoft::UI::Xaml::Visibility::Collapsed);
        }
    }

    // Method Description:
    // - Show the tab rename box for the user to rename the tab title
    // - We automatically use the previous title as the initial text of the box
    void TabHeaderControl::BeginRename()
    {
        _receivedKeyDown = false;
        _renameCancelled = false;

        const auto box = _EnsureRenamer();
        HeaderTextBlock().Visibility(Microsoft::UI::Xaml::Visibility::Collapsed);
        box.Visibility(Microsoft::UI::Xaml::Visibility::Visible);

        box.Text(Title());
        box.SelectAll();
        box.Focus(Microsoft::UI::Xaml::FocusState::Programmatic);

        TraceLoggingWrite(
            g_hTerminalAppProvider, // handle to TerminalApp tracelogging provider
            "TabRenamerOpened",
            TraceLoggingDescription("Event emitted when the tab renamer is opened"),
            TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
            TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));
    }

    // Method Description:
    // - Event handler for when the rename box loses focus
    // - When the rename box loses focus, we send a request for the title change depending
    //   on whether the rename was cancelled
    void TabHeaderControl::RenameBoxLostFocusHandler(const winrt::Windows::Foundation::IInspectable& /*sender*/,
                                                     const Microsoft::UI::Xaml::RoutedEventArgs& /*e*/)
    {
        // If the context menu associated with the renamer text box is open we know it gained the focus.
        // In this case we ignore this event (we will regain the focus once the menu will be closed).
        const auto flyout = HeaderRenamerTextBox().ContextFlyout();
        if (flyout && flyout.IsOpen())
        {
            return;
        }

        // Log the data here, rather than in _CloseRenameBox. If we do it there,
        // it'll get fired twice, once when the key is pressed to commit/cancel,
        // and then again when the focus is lost

        TraceLoggingWrite(
            g_hTerminalAppProvider, // handle to TerminalApp tracelogging provider
            "TabRenamerClosed",
            TraceLoggingDescription("Event emitted when the tab renamer is closed"),
            TraceLoggingBoolean(_renameCancelled, "CancelledRename", "True if the user cancelled the rename, false if they committed."),
            TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
            TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));

        _CloseRenameBox();
        if (!_renameCancelled)
        {
            TitleChangeRequested.raise(HeaderRenamerTextBox().Text());
        }
    }

    // Method Description:
    // - Hides the rename box and displays the title text block
    void TabHeaderControl::_CloseRenameBox()
    {
        if (const auto box = HeaderRenamerTextBox(); box && box.Visibility() == Microsoft::UI::Xaml::Visibility::Visible)
        {
            box.Visibility(Microsoft::UI::Xaml::Visibility::Collapsed);
            HeaderTextBlock().Visibility(Microsoft::UI::Xaml::Visibility::Visible);
            RenameEnded.raise(*this, nullptr);
        }
    }
}
