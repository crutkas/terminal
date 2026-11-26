// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "Launch.h"
#include "Launch.g.cpp"
#include "EnumEntry.h"
#include "LaunchViewModel.h"

using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Navigation;
using namespace winrt::Windows::Foundation;
using namespace winrt::Microsoft::Terminal::Settings::Model;

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    Launch::Launch()
    {
        WT_STARTUP_MARK("sui.launch.ctor.begin");
        InitializeComponent();
        WT_STARTUP_MARK("sui.launch.ctor.initComponent");
        if (::Microsoft::Console::Utils::StartupTrace::File() != INVALID_HANDLE_VALUE)
        {
            Loaded([](auto&&, auto&&) { WT_STARTUP_MARK("sui.launch.loaded"); });
            LayoutUpdated([fired = false](auto&&, auto&&) mutable {
                if (!std::exchange(fired, true))
                {
                    WT_STARTUP_MARK("sui.launch.firstLayout");
                }
            });
        }

        Automation::AutomationProperties::SetHelpText(PosXBox(), RS_(L"Globals_InitialPosXBox/[using:Microsoft.UI.Xaml.Controls]ToolTipService/ToolTip"));
        Automation::AutomationProperties::SetHelpText(PosYBox(), RS_(L"Globals_InitialPosYBox/[using:Microsoft.UI.Xaml.Controls]ToolTipService/ToolTip"));
        Automation::AutomationProperties::SetHelpText(UseDefaultLaunchPositionCheckbox(), RS_(L"Globals_DefaultLaunchPositionCheckbox/[using:Microsoft.UI.Xaml.Controls]ToolTipService/ToolTip"));
    }

    void Launch::OnNavigatedTo(const NavigationEventArgs& e)
    {
        WT_STARTUP_MARK("sui.launch.navigatedTo");
        const auto args = e.Parameter().as<Editor::NavigateToPageArgs>();
        _ViewModel = args.ViewModel().as<Editor::LaunchViewModel>();
        BringIntoViewWhenLoaded(args.ElementToFocus());
        auto innerViewModel{ winrt::get_self<Editor::implementation::LaunchViewModel>(_ViewModel) };
        /* coroutine dispatch */ innerViewModel->PrepareStartOnUserLoginSettings();
        /* coroutine dispatch */ _LoadDefaultTerminalCard();

        TraceLoggingWrite(
            g_hTerminalSettingsEditorProvider,
            "NavigatedToPage",
            TraceLoggingDescription("Event emitted when the user navigates to a page in the settings UI"),
            TraceLoggingValue("startup", "PageId", "The identifier of the page that was navigated to"),
            TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
            TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));
    }

    // BODGY
    // Xaml code generator for x:Bind to this will fail to find UnloadObject() on Launch class.
    // To work around, check it ourselves and FindName to force load.
    // It's specified as x:Load=false in the XAML. So it only loads if this passes.
    //
    // Enumerating the installed terminals queries the package catalog, which can block for
    // hundreds of milliseconds. Do it off the UI thread so it doesn't delay the first frame
    // of the Settings UI, then realize the card once the list is cached.
    safe_void_coroutine Launch::_LoadDefaultTerminalCard()
    {
        if (!CascadiaSettings::IsDefaultTerminalAvailable() || !_ViewModel)
        {
            co_return;
        }

        auto weakThis{ get_weak() };
        auto innerViewModel{ winrt::get_self<Editor::implementation::LaunchViewModel>(_ViewModel)->get_strong() };

        co_await innerViewModel->LoadDefaultTerminalsAsync();

        if (const auto strongThis{ weakThis.get() })
        {
            strongThis->FindName(L"DefaultTerminalDropdown");
            // x:Bind evaluated the (then empty) values for this x:Load=false card during the
            // page's initial binding update; refresh them now that the card is realized.
            innerViewModel->NotifyDefaultTerminalsChanged();
        }
    }
}
