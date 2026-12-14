
// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include <StaticColors.h>
#include <TearOutLog.h>
#include "TerminalPage.h"

#include <TerminalCore/ControlKeyStates.hpp>
#include <TerminalThemeHelpers.h>
#include <til/hash.h>
#include <til/unicode.h>
#include <Utils.h>

#include "../../types/inc/ColorFix.hpp"
#include "../../types/inc/utils.hpp"
#include "../TerminalSettingsAppAdapterLib/TerminalSettings.h"
#include "App.h"
#include "DebugTapConnection.h"
#include "MarkdownPaneContent.h"
#include "Remoting.h"
#include "ScratchpadContent.h"
#include "SettingsPaneContent.h"
#include "SnippetsPaneContent.h"
#include "TabRowControl.h"
#include "TerminalSettingsCache.h"

#include "LaunchPositionRequest.g.cpp"
#include "WindowListEntry.g.cpp"
#include "WindowListRequest.g.cpp"
#include "RenameWindowRequestedArgs.g.cpp"
#include "OpenWindowRequestedArgs.g.cpp"
#include "RequestMoveContentArgs.g.cpp"
#include "TerminalPage.g.cpp"

#include <winrt/Microsoft.UI.Content.h>
#include <winrt/Microsoft.UI.Composition.h>
#include <winrt/Microsoft.UI.Xaml.Hosting.h>
#include <shlwapi.h>
#pragma comment(lib, "shlwapi.lib")
using namespace winrt;
using namespace winrt::Microsoft::Management::Deployment;
using namespace winrt::Microsoft::Terminal::Control;
using namespace winrt::Microsoft::Terminal::Settings::Model;
using namespace winrt::Microsoft::Terminal::TerminalConnection;
using namespace winrt::Microsoft::Terminal;
using namespace winrt::Windows::ApplicationModel::DataTransfer;
using namespace winrt::Windows::Foundation::Collections;
using namespace winrt::Windows::System;
using namespace winrt::Windows::UI;
using namespace winrt::Windows::UI::Core;
using namespace winrt::Windows::UI::Text;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Media;
using namespace ::TerminalApp;
using namespace ::Microsoft::Console;
using namespace ::Microsoft::Terminal::Core;
using namespace std::chrono_literals;

#define HOOKUP_ACTION(action) _actionDispatch->action({ this, &TerminalPage::_Handle##action });

namespace winrt
{
    namespace MUX = Microsoft::UI::Xaml;
    namespace WUX = Microsoft::UI::Xaml;
    using IInspectable = winrt::Windows::Foundation::IInspectable;
    using VirtualKeyModifiers = winrt::Windows::System::VirtualKeyModifiers;
}

namespace clipboard
{
    static SRWLOCK lock = SRWLOCK_INIT;

    struct ClipboardHandle
    {
        explicit ClipboardHandle(bool open) :
            _open{ open }
        {
        }

        ~ClipboardHandle()
        {
            if (_open)
            {
                ReleaseSRWLockExclusive(&lock);
                CloseClipboard();
            }
        }

        explicit operator bool() const noexcept
        {
            return _open;
        }

    private:
        bool _open = false;
    };

    ClipboardHandle open(HWND hwnd)
    {
        // Turns out, OpenClipboard/CloseClipboard are not thread-safe whatsoever,
        // and on CloseClipboard, the GetClipboardData handle may get freed.
        // The problem is that WinUI also uses OpenClipboard (through WinRT which uses OLE),
        // and so even with this mutex we can still crash randomly if you copy something via WinUI.
        // Makes you wonder how many Windows apps are subtly broken, huh.
        AcquireSRWLockExclusive(&lock);

        bool success = false;

        // OpenClipboard may fail to acquire the internal lock --> retry.
        for (DWORD sleep = 10;; sleep *= 2)
        {
            if (OpenClipboard(hwnd))
            {
                success = true;
                break;
            }
            // 10 iterations
            if (sleep > 10000)
            {
                break;
            }
            Sleep(sleep);
        }

        if (!success)
        {
            ReleaseSRWLockExclusive(&lock);
        }

        return ClipboardHandle{ success };
    }

    void write(wil::zwstring_view text, std::string_view html, std::string_view rtf)
    {
        static const auto regular = [](const UINT format, const void* src, const size_t bytes) {
            wil::unique_hglobal handle{ THROW_LAST_ERROR_IF_NULL(GlobalAlloc(GMEM_MOVEABLE, bytes)) };

            const auto locked = GlobalLock(handle.get());
            memcpy(locked, src, bytes);
            GlobalUnlock(handle.get());

            THROW_LAST_ERROR_IF_NULL(SetClipboardData(format, handle.get()));
            handle.release();
        };
        static const auto registered = [](const wchar_t* format, const void* src, size_t bytes) {
            const auto id = RegisterClipboardFormatW(format);
            if (!id)
            {
                LOG_LAST_ERROR();
                return;
            }
            regular(id, src, bytes);
        };

        EmptyClipboard();

        if (!text.empty())
        {
            // As per: https://learn.microsoft.com/en-us/windows/win32/dataxchg/standard-clipboard-formats
            //   CF_UNICODETEXT: [...] A null character signals the end of the data.
            // --> We add +1 to the length. This works because .c_str() is null-terminated.
            regular(CF_UNICODETEXT, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
        }

        if (!html.empty())
        {
            registered(L"HTML Format", html.data(), html.size());
        }

        if (!rtf.empty())
        {
            registered(L"Rich Text Format", rtf.data(), rtf.size());
        }
    }

    winrt::hstring read()
    {
        // This handles most cases of pasting text as the OS converts most formats to CF_UNICODETEXT automatically.
        if (const auto handle = GetClipboardData(CF_UNICODETEXT))
        {
            const wil::unique_hglobal_locked lock{ handle };
            const auto str = static_cast<const wchar_t*>(lock.get());
            if (!str)
            {
                return {};
            }

            const auto maxLen = GlobalSize(handle) / sizeof(wchar_t);
            const auto len = wcsnlen(str, maxLen);
            return winrt::hstring{ str, gsl::narrow_cast<uint32_t>(len) };
        }

        // We get CF_HDROP when a user copied a file with Ctrl+C in Explorer and pastes that into the terminal (among others).
        if (const auto handle = GetClipboardData(CF_HDROP))
        {
            const wil::unique_hglobal_locked lock{ handle };
            const auto drop = static_cast<HDROP>(lock.get());
            if (!drop)
            {
                return {};
            }

            const auto cap = DragQueryFileW(drop, 0, nullptr, 0);
            if (cap == 0)
            {
                return {};
            }

            auto buffer = winrt::impl::hstring_builder{ cap };
            const auto len = DragQueryFileW(drop, 0, buffer.data(), cap + 1);
            if (len == 0)
            {
                return {};
            }

            return buffer.to_hstring();
        }

        return {};
    }
} // namespace clipboard

namespace winrt::TerminalApp::implementation
{
    TerminalPage::TerminalPage(TerminalApp::WindowProperties properties, const TerminalApp::ContentManager& manager) :
        _tabs{ winrt::single_threaded_observable_vector<TerminalApp::Tab>() },
        _mruTabs{ winrt::single_threaded_observable_vector<TerminalApp::Tab>() },
        _manager{ manager },
        _hostingHwnd{},
        _WindowProperties{ std::move(properties) }
    {
        InitializeComponent();
        _WindowProperties.PropertyChanged({ get_weak(), &TerminalPage::_windowPropertyChanged });
    }

    // Method Description:
    // - implements the IInitializeWithWindow interface from shobjidl_core.
    // - We're going to use this HWND as the owner for the ConPTY windows, via
    //   ConptyConnection::ReparentWindow. We need this for applications that
    //   call GetConsoleWindow, and attempt to open a MessageBox for the
    //   console. By marking the conpty windows as owned by the Terminal HWND,
    //   the message box will be owned by the Terminal window as well.
    //   - see GH#2988
    HRESULT TerminalPage::Initialize(HWND hwnd)
    {
        if (!_hostingHwnd.has_value())
        {
            // GH#13211 - if we haven't yet set the owning hwnd, reparent all the controls now.
            for (const auto& tab : _tabs)
            {
                if (auto tabImpl{ _GetTabImpl(tab) })
                {
                    tabImpl->GetRootPane()->WalkTree([&](auto&& pane) {
                        if (const auto& term{ pane->GetTerminalControl() })
                        {
                            term.OwningHwnd(reinterpret_cast<uint64_t>(hwnd));
                        }
                    });
                }
                // We don't need to worry about resetting the owning hwnd for the
                // SUI here. GH#13211 only repros for a defterm connection, where
                // the tab is spawned before the window is created. It's not
                // possible to make a SUI tab like that, before the window is
                // created. The SUI could be spawned as a part of a window restore,
                // but that would still work fine. The window would be created
                // before restoring previous tabs in that scenario.
            }
        }

        _hostingHwnd = hwnd;
        return S_OK;
    }

    // INVARIANT: This needs to be called on OUR UI thread!
    void TerminalPage::SetSettings(CascadiaSettings settings, bool needRefreshUI)
    {
        assert(DispatcherQueue().HasThreadAccess());
        if (_settings == nullptr)
        {
            // Create this only on the first time we load the settings.
            _terminalSettingsCache = std::make_shared<TerminalSettingsCache>(settings, settings.WindowSettings(_WindowProperties.WindowName()));
        }
        _settings = settings;

        // Make sure to call SetCommands before _RefreshUIForSettingsReload.
        // SetCommands will make sure the KeyChordText of Commands is updated, which needs
        // to happen before the Settings UI is reloaded and tries to re-read those values.
        if (const auto p = CommandPaletteElement())
        {
            p.SetActionMap(_settings.ActionMap());
        }

        if (needRefreshUI)
        {
            _RefreshUIForSettingsReload();
        }

        // Upon settings update we reload the system settings for scrolling as well.
        // TODO: consider reloading this value periodically.
        _systemRowsToScroll = _ReadSystemRowsToScroll();
    }

    winrt::Microsoft::Terminal::Settings::Model::WindowSettings TerminalPage::_currentWindowSettings() const
    {
        return _settings.WindowSettings(_WindowProperties.WindowName());
    }

    bool TerminalPage::IsRunningElevated() const noexcept
    {
        // GH#2455 - Make sure to try/catch calls to Application::Current,
        // because that _won't_ be an instance of TerminalApp::App in the
        // LocalTests
        try
        {
            return Application::Current().as<TerminalApp::App>().Logic().IsRunningElevated();
        }
        CATCH_LOG();
        return false;
    }
    bool TerminalPage::CanDragDrop() const noexcept
    {
        try
        {
            return Application::Current().as<TerminalApp::App>().Logic().CanDragDrop();
        }
        CATCH_LOG();
        return true;
    }

    bool TerminalPage::_tabDragDropEnabled() const
    {
        return CanDragDrop() && _settings.GlobalSettings().EnableTabDragDrop();
    }

    void TerminalPage::Create()
    {
        // Hookup the key bindings
        _HookupKeyBindings(_settings.ActionMap());

        _tabContent = this->TabContent();
        // The corner hover pill watches the pointer over panes, including moves the terminal handled.
        _tabContent.AddHandler(UIElement::PointerMovedEvent(), winrt::box_value(winrt::Microsoft::UI::Xaml::Input::PointerEventHandler{ get_weak(), &TerminalPage::_PaneOverlayPointerMoved }), true);
        _tabContent.AddHandler(UIElement::PointerExitedEvent(), winrt::box_value(winrt::Microsoft::UI::Xaml::Input::PointerEventHandler{ get_weak(), &TerminalPage::_PaneOverlayPointerExited }), true);
        // A pointer that jumps straight in (one move from outside) only raises Entered: test it like a move (#30).
        _tabContent.AddHandler(UIElement::PointerEnteredEvent(), winrt::box_value(winrt::Microsoft::UI::Xaml::Input::PointerEventHandler{ get_weak(), &TerminalPage::_PaneOverlayPointerMoved }), true);
        _tabRow = this->TabRow();
        _tabView = _tabRow.TabView();
        _rearranging = false;

        const auto canDragDrop = _tabDragDropEnabled();

        // Live tab tear-out: the WinUI TabView drives the drag in the window's
        // move-size loop, so the dragged tab follows the cursor in a real window
        // and can be dropped onto another window's tab strip. Legacy OLE tab
        // drag/drop stays wired up as a fallback, but is disabled while
        // tear-out is on because the two are mutually exclusive.
        _tabView.CanReorderTabs(canDragDrop);
        _tabView.CanTearOutTabs(canDragDrop);
        _tabView.CanDragTabs(false);
        _tabView.TabDragStarting({ get_weak(), &TerminalPage::_TabDragStarted });
        _tabView.TabDragCompleted({ get_weak(), &TerminalPage::_TabDragCompleted });
        if (canDragDrop)
        {
            _tabView.TabTearOutWindowRequested({ get_weak(), &TerminalPage::_onTabTearOutWindowRequested });
            _tabView.TabTearOutRequested({ get_weak(), &TerminalPage::_onTabTearOutRequested });
            _tabView.ExternalTornOutTabsDropping({ get_weak(), &TerminalPage::_onExternalTornOutTabsDropping });
            _tabView.ExternalTornOutTabsDropped({ get_weak(), &TerminalPage::_onExternalTornOutTabsDropped });
            _tabView.Loaded([weakThis{ get_weak() }](auto&&, auto&&) {
                if (const auto page{ weakThis.get() })
                {
                    page->_hookTearOutMoveSize();
                }
            });
        }
        s_livePages.emplace_back(get_weak());

        auto tabRowImpl = winrt::get_self<implementation::TabRowControl>(_tabRow);
        _newTabButton = tabRowImpl->NewTabButton();
        _workspaceFlyout = tabRowImpl->WorkspaceFlyout();
        _workspaceDropdown = tabRowImpl->WorkspaceDropdown();

        // Set the initial workspace name from the window name.
        // Use raw WindowName() so unnamed windows show no text.
        _tabRow.WorkspaceName(_WindowProperties.WindowName());

        // Rebuild the workspace flyout each time it opens so it always
        // reflects the latest set of persisted workspaces.
        _workspaceFlyout.Opening([weakThis{ get_weak() }](auto&&, auto&&) {
            if (auto page{ weakThis.get() })
            {
                page->_PopulateWorkspaceFlyout();
            }
        });

        if (_currentWindowSettings().ShowTabsInTitlebar())
        {
            // Remove the TabView from the page. We'll hang on to it, we need to
            // put it in the titlebar.
            uint32_t index = 0;
            if (this->Root().Children().IndexOf(_tabRow, index))
            {
                this->Root().Children().RemoveAt(index);
            }

            // Inform the host that our titlebar content has changed.
            SetTitleBarContent.raise(*this, _tabRow);

            // GH#13143 Manually set the tab row's background to transparent here.
            //
            // We're doing it this way because ThemeResources are tricky. We
            // default in XAML to using the appropriate ThemeResource background
            // color for our TabRow. When tabs in the titlebar are _disabled_,
            // this will ensure that the tab row has the correct theme-dependent
            // value. When tabs in the titlebar are _enabled_ (the default),
            // we'll switch the BG to Transparent, to let the Titlebar Control's
            // background be used as the BG for the tab row.
            //
            // We can't do it the other way around (default to Transparent, only
            // switch to a color when disabling tabs in the titlebar), because
            // looking up the correct ThemeResource from and App dictionary is a
            // capital-H Hard problem.
            const auto transparent = Media::SolidColorBrush();
            transparent.Color(StaticColors::Transparent);
            _tabRow.Background(transparent);
        }
        _updateThemeColors();

        // Initialize the state of the CloseButtonOverlayMode property of
        // our TabView, to match the tab.showCloseButton property in the theme.
        if (const auto theme = _settings.GlobalSettings().CurrentTheme(_currentWindowSettings()))
        {
            const auto visibility = theme.Tab() ? theme.Tab().ShowCloseButton() : Settings::Model::TabCloseButtonVisibility::Always;

            _tabItemMiddleClickHookEnabled = visibility == Settings::Model::TabCloseButtonVisibility::Never;

            switch (visibility)
            {
            case Settings::Model::TabCloseButtonVisibility::Never:
                _tabView.CloseButtonOverlayMode(MUX::Controls::TabViewCloseButtonOverlayMode::Auto);
                break;
            case Settings::Model::TabCloseButtonVisibility::Hover:
                _tabView.CloseButtonOverlayMode(MUX::Controls::TabViewCloseButtonOverlayMode::OnPointerOver);
                break;
            default:
                _tabView.CloseButtonOverlayMode(MUX::Controls::TabViewCloseButtonOverlayMode::Always);
                break;
            }
        }

        // Hookup our event handlers to the ShortcutActionDispatch
        _RegisterActionCallbacks();

        //Event Bindings (Early)
        _newTabButton.Click([weakThis{ get_weak() }](auto&&, auto&&) {
            if (auto page{ weakThis.get() })
            {
                TraceLoggingWrite(
                    g_hTerminalAppProvider,
                    "NewTabMenuDefaultButtonClicked",
                    TraceLoggingDescription("Event emitted when the default button from the new tab split button is invoked"),
                    TraceLoggingValue(page->NumberOfTabs(), "TabCount", "The count of tabs currently opened in this window"),
                    TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
                    TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));

                page->_OpenNewTerminalViaDropdown(NewTerminalArgs());
            }
        });
        _newTabButton.Drop({ get_weak(), &TerminalPage::_NewTerminalByDrop });
        _tabView.SelectionChanged({ this, &TerminalPage::_OnTabSelectionChanged });
        _tabView.TabCloseRequested({ this, &TerminalPage::_OnTabCloseRequested });
        _tabView.TabItemsChanged({ this, &TerminalPage::_OnTabItemsChanged });

        _tabView.TabDragStarting({ this, &TerminalPage::_onTabDragStarting });
        _tabView.TabStripDragOver({ this, &TerminalPage::_onTabStripDragOver });
        _tabView.TabStripDrop({ this, &TerminalPage::_onTabStripDrop });
        _tabView.TabDroppedOutside({ this, &TerminalPage::_onTabDroppedOutside });

        _CreateNewTabFlyout();

        _UpdateTabWidthMode();

        // Settings AllowDependentAnimations will affect whether animations are
        // enabled application-wide, so we don't need to check it each time we
        // want to create an animation.
        WUX::Media::Animation::Timeline::AllowDependentAnimations(!_currentWindowSettings().DisableAnimations());

        // Once the page is actually laid out on the screen, trigger all our
        // startup actions. Things like Panes need to know at least how big the
        // window will be, so they can subdivide that space.
        //
        // _OnFirstLayout will remove this handler so it doesn't get called more than once.
        _layoutUpdatedRevoker = _tabContent.LayoutUpdated(winrt::auto_revoke, { this, &TerminalPage::_OnFirstLayout });

        _isAlwaysOnTop = _currentWindowSettings().AlwaysOnTop();
        _showTabsFullscreen = _currentWindowSettings().ShowTabsFullscreen();
        _ApplyVerticalTabsSetting();

        // DON'T set up Toasts/TeachingTips here. They should be loaded and
        // initialized the first time they're opened, in whatever method opens
        // them.

        _tabRow.ShowElevationShield(IsRunningElevated() && _currentWindowSettings().ShowAdminShield());

        // Apply the ShowWorkspacesButton theme setting.
        if (const auto theme = _settings.GlobalSettings().CurrentTheme(_currentWindowSettings()))
        {
            _tabRow.ShowWorkspacesButton(theme.Window() ? theme.Window().ShowWorkspacesButton() : true);
        }

        _adjustProcessPriorityThrottled = std::make_shared<ThrottledFunc<>>(
            DispatcherQueue::GetForCurrentThread(),
            til::throttled_func_options{
                .delay = std::chrono::milliseconds{ 100 },
                .debounce = true,
                .trailing = true,
            },
            [=]() {
                _adjustProcessPriority();
            });
    }

    Microsoft::UI::Xaml::Automation::Peers::AutomationPeer TerminalPage::OnCreateAutomationPeer()
    {
        return Automation::Peers::FrameworkElementAutomationPeer(*this);
    }

    // Method Description:
    // - This is a bit of trickiness: If we're running unelevated, and the user
    //   passed in only --elevate actions, the we don't _actually_ want to
    //   restore the layouts here. We're not _actually_ about to create the
    //   window. We're simply going to toss the commandlines
    // Arguments:
    // - <none>
    // Return Value:
    // - true if we're not elevated but all relevant pane-spawning actions are elevated
    bool TerminalPage::ShouldImmediatelyHandoffToElevated(const CascadiaSettings& settings) const
    {
        if (_startupActions.empty() || _startupConnection || IsRunningElevated())
        {
            // No point in handing off if we got no startup actions, or we're already elevated.
            // Also, we shouldn't need to elevate handoff ConPTY connections.
            assert(!_startupConnection);
            return false;
        }

        // Check that there's at least one action that's not just an elevated newTab action.
        for (const auto& action : _startupActions)
        {
            // Only new terminal panes will be requesting elevation.
            NewTerminalArgs newTerminalArgs{ nullptr };

            if (action.Action() == ShortcutAction::NewTab)
            {
                const auto& args{ action.Args().try_as<NewTabArgs>() };
                if (args)
                {
                    newTerminalArgs = args.ContentArgs().try_as<NewTerminalArgs>();
                }
                else
                {
                    // This was a nt action that didn't have any args. The default
                    // profile may want to be elevated, so don't just early return.
                }
            }
            else if (action.Action() == ShortcutAction::SplitPane)
            {
                const auto& args{ action.Args().try_as<SplitPaneArgs>() };
                if (args)
                {
                    newTerminalArgs = args.ContentArgs().try_as<NewTerminalArgs>();
                }
                else
                {
                    // This was a nt action that didn't have any args. The default
                    // profile may want to be elevated, so don't just early return.
                }
            }
            else
            {
                // This was not a new tab or split pane action.
                // This doesn't affect the outcome
                continue;
            }

            // It's possible that newTerminalArgs is null here.
            // GetProfileForArgs should be resilient to that.
            const auto profile{ settings.GetProfileForArgs(newTerminalArgs) };
            if (profile.Elevate())
            {
                continue;
            }

            // The profile didn't want to be elevated, and we aren't elevated.
            // We're going to open at least one tab, so return false.
            return false;
        }
        return true;
    }

    // Method Description:
    // - Escape hatch for immediately dispatching requests to elevated windows
    //   when first launched. At this point in startup, the window doesn't exist
    //   yet, XAML hasn't been started, but we need to dispatch these actions.
    //   We can't just go through ProcessStartupActions, because that processes
    //   the actions async using the XAML dispatcher (which doesn't exist yet)
    // - DON'T CALL THIS if you haven't already checked
    //   ShouldImmediatelyHandoffToElevated. If you're thinking about calling
    //   this outside of the one place it's used, that's probably the wrong
    //   solution.
    // Arguments:
    // - settings: the settings we should use for dispatching these actions. At
    //   this point in startup, we hadn't otherwise been initialized with these,
    //   so use them now.
    // Return Value:
    // - <none>
    void TerminalPage::HandoffToElevated(const CascadiaSettings& settings)
    {
        if (_startupActions.empty())
        {
            return;
        }

        // Hookup our event handlers to the ShortcutActionDispatch
        _settings = settings;
        _HookupKeyBindings(_settings.ActionMap());
        _RegisterActionCallbacks();

        for (const auto& action : _startupActions)
        {
            // only process new tabs and split panes. They're all going to the elevated window anyways.
            if (action.Action() == ShortcutAction::NewTab || action.Action() == ShortcutAction::SplitPane)
            {
                _actionDispatch->DoAction(action);
            }
        }
    }

    safe_void_coroutine TerminalPage::_NewTerminalByDrop(const winrt::Windows::Foundation::IInspectable&, winrt::Microsoft::UI::Xaml::DragEventArgs e)
    try
    {
        const auto data = e.DataView();
        if (!data.Contains(StandardDataFormats::StorageItems()))
        {
            co_return;
        }

        const auto weakThis = get_weak();
        const auto items = co_await data.GetStorageItemsAsync();
        const auto strongThis = weakThis.get();
        if (!strongThis)
        {
            co_return;
        }

        TraceLoggingWrite(
            g_hTerminalAppProvider,
            "NewTabByDragDrop",
            TraceLoggingDescription("Event emitted when the user drag&drops onto the new tab button"),
            TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
            TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));

        for (const auto& item : items)
        {
            auto directory = item.Path();

            std::filesystem::path path(std::wstring_view{ directory });
            if (!std::filesystem::is_directory(path))
            {
                directory = winrt::hstring{ path.parent_path().native() };
            }

            NewTerminalArgs args;
            args.StartingDirectory(directory);
            _OpenNewTerminalViaDropdown(args);
        }
    }
    CATCH_LOG()

    // Method Description:
    // - This method is called once command palette action was chosen for dispatching
    //   We'll use this event to dispatch this command.
    // Arguments:
    // - command - command to dispatch
    // Return Value:
    // - <none>
    void TerminalPage::_OnDispatchCommandRequested(const IInspectable& sender, const Microsoft::Terminal::Settings::Model::Command& command)
    {
        const auto& actionAndArgs = command.ActionAndArgs();
        _actionDispatch->DoAction(sender, actionAndArgs);
    }

    // Method Description:
    // - This method is called once command palette command line was chosen for execution
    //   We'll use this event to create a command line execution command and dispatch it.
    // Arguments:
    // - command - command to dispatch
    // Return Value:
    // - <none>
    void TerminalPage::_OnCommandLineExecutionRequested(const IInspectable& /*sender*/, const winrt::hstring& commandLine)
    {
        ExecuteCommandlineArgs args{ commandLine };
        ActionAndArgs actionAndArgs{ ShortcutAction::ExecuteCommandline, args };
        _actionDispatch->DoAction(actionAndArgs);
    }

    // Method Description:
    // - This method is called once on startup, on the first LayoutUpdated event.
    //   We'll use this event to know that we have an ActualWidth and
    //   ActualHeight, so we can now attempt to process our list of startup
    //   actions.
    // - We'll remove this event handler when the event is first handled.
    // - If there are no startup actions, we'll open a single tab with the
    //   default profile.
    // Arguments:
    // - <unused>
    // Return Value:
    // - <none>
    void TerminalPage::_OnFirstLayout(const IInspectable& /*sender*/, const IInspectable& /*eventArgs*/)
    {
        WT_STARTUP_MARK("pageFirstLayout");
        // Only let this succeed once.
        _layoutUpdatedRevoker.revoke();

        // This event fires every time the layout changes, but it is always the
        // last one to fire in any layout change chain. That gives us great
        // flexibility in finding the right point at which to initialize our
        // renderer (and our terminal). Any earlier than the last layout update
        // and we may not know the terminal's starting size.
        if (_startupState == StartupState::NotInitialized)
        {
            _startupState = StartupState::InStartup;

            if (_startupConnection)
            {
                CreateTabFromConnection(std::move(_startupConnection));
            }
            else if (!_startupActions.empty())
            {
                ProcessStartupActions(std::move(_startupActions));
            }
            WT_STARTUP_MARK("tabsCreated");
            _discardPrespawnedConnection();

            _CompleteInitialization();
        }
    }

    // Method Description:
    // - Process all the startup actions in the provided list of startup
    //   actions. We'll do this all at once here.
    // Arguments:
    // - actions: a winrt vector of actions to process. Note that this must NOT
    //   be an IVector&, because we need the collection to be accessible on the
    //   other side of the co_await.
    // - initial: if true, we're parsing these args during startup, and we
    //   should fire an Initialized event.
    // - cwd: If not empty, we should try switching to this provided directory
    //   while processing these actions. This will allow something like `wt -w 0
    //   nt -d .` from inside another directory to work as expected.
    // Return Value:
    // - <none>
    safe_void_coroutine TerminalPage::ProcessStartupActions(std::vector<ActionAndArgs> actions, const winrt::hstring cwd, const winrt::hstring env)
    {
        const auto strong = get_strong();

        // If the caller provided a CWD, "switch" to that directory, then switch
        // back once we're done.
        auto originalVirtualCwd{ _WindowProperties.VirtualWorkingDirectory() };
        auto originalVirtualEnv{ _WindowProperties.VirtualEnvVars() };
        auto restoreCwd = wil::scope_exit([&]() {
            if (!cwd.empty())
            {
                // ignore errors, we'll just power on through. We'd rather do
                // something rather than fail silently if the directory doesn't
                // actually exist.
                _WindowProperties.VirtualWorkingDirectory(originalVirtualCwd);
                _WindowProperties.VirtualEnvVars(originalVirtualEnv);
            }
        });
        if (!cwd.empty())
        {
            _WindowProperties.VirtualWorkingDirectory(cwd);
            _WindowProperties.VirtualEnvVars(env);
        }

        // The current TerminalWindow & TerminalPage architecture is rather instable
        // and fails to start up if the first tab isn't created synchronously.
        //
        // While that's a fair assumption in on itself, simultaneously WinUI will
        // not assign tab contents a size if they're not shown at least once,
        // which we need however in order to initialize ControlCore with a size.
        //
        // So, we do two things here:
        // * DO NOT suspend if this is the first tab.
        // * DO suspend between the creation of panes (or tabs) in order to allow
        //   WinUI to layout the new controls and for ControlCore to get a size.
        //
        // This same logic is also applied to CreateTabFromConnection.
        //
        // See GH#13136.
        auto suspend = _tabs.Size() > 0;

        for (size_t i = 0; i < actions.size(); ++i)
        {
            if (suspend)
            {
                co_await wil::resume_foreground(DispatcherQueue(), winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low);
                // Unlike CoreDispatcher, a Low DispatcherQueue item can run before XAML's next layout pass.
                // Lay out the previous action's tab/pane now, or the next action can deselect it before its
                // control ever gets a size, leaving it without a connection until the user selects it.
                UpdateLayout();
            }

            _actionDispatch->DoAction(actions[i]);
            suspend = true;
        }

        // GH#6586: now that we're done processing all startup commands,
        // focus the active control. This will work as expected for both
        // commandline invocations and for `wt` action invocations.
        if (!_deferStartupFocus)
        {
            if (const auto& tabImpl{ _GetFocusedTabImpl() })
            {
                if (const auto& content{ tabImpl->GetActiveContent() })
                {
                    content.Focus(FocusState::Programmatic);
                }
            }
        }
    }

    safe_void_coroutine TerminalPage::CreateTabFromConnection(ITerminalConnection connection)
    {
        const auto strong = get_strong();

        // This is the exact same logic as in ProcessStartupActions.
        if (_tabs.Size() > 0)
        {
            co_await wil::resume_foreground(DispatcherQueue(), winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low);
            UpdateLayout();
        }

        NewTerminalArgs newTerminalArgs;

        if (const auto conpty = connection.try_as<ConptyConnection>())
        {
            newTerminalArgs.Commandline(conpty.Commandline());
            newTerminalArgs.TabTitle(conpty.StartingTitle());
        }

        // GH #12370: We absolutely cannot allow a defterm connection to
        // auto-elevate. Defterm doesn't work for elevated scenarios in the
        // first place. If we try accepting the connection, the spawning an
        // elevated version of the Terminal with that profile... that's a
        // recipe for disaster. We won't ever open up a tab in this window.
        newTerminalArgs.Elevate(false);

        const auto newPane = _MakePane(newTerminalArgs, nullptr, std::move(connection));
        newPane->WalkTree([](const auto& pane) {
            pane->FinalizeConfigurationGivenDefault();
        });
        _CreateNewTabFromPane(newPane);
    }

    // Method Description:
    // - Perform and steps that need to be done once our initial state is all
    //   set up. This includes entering fullscreen mode and firing our
    //   Initialized event.
    // Arguments:
    // - <none>
    // Return Value:
    // - <none>
    safe_void_coroutine TerminalPage::_CompleteInitialization()
    {
        _startupState = StartupState::Initialized;

        // GH#632 - It's possible that the user tried to create the terminal
        // with only one tab, with only an elevated profile. If that happens,
        // we'll create _another_ process to host the elevated version of that
        // profile. This can happen from the jumplist, or if the default profile
        // is `elevate:true`, or from the commandline.
        //
        // However, we need to make sure to close this window in that scenario.
        // Since there aren't any _tabs_ in this window, we won't ever get a
        // closed event. So do it manually.
        //
        // GH#12267: Make sure that we don't instantly close ourselves when
        // we're readying to accept a defterm connection. In that case, we don't
        // have a tab yet, but will once we're initialized.
        // A (former) tear-out standby gets its tab via AttachContent, which may
        // race with this first layout; it must never close itself here.
        if (_tabs.Size() == 0 && !_tearOutStandby && !_createdAsTearOutStandby)
        {
            TearOutLog::Log("page CompleteInitialization with 0 tabs: closing window %llu", static_cast<unsigned long long>(_WindowProperties.WindowId()));
            CloseWindowRequested.raise(*this, nullptr);
            co_return;
        }
        else
        {
            // GH#11561: When we start up, our window is initially just a frame
            // with a transparent content area. We're gonna do all this startup
            // init on the UI thread, so the UI won't actually paint till it's
            // all done. This results in a few frames where the frame is
            // visible, before the page paints for the first time, before any
            // tabs appears, etc.
            //
            // To mitigate this, we're gonna wait for the UI thread to finish
            // everything it's gotta do for the initial init, and _then_ fire
            // our Initialized event. By waiting for everything else to finish
            // (winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low), we let all the tabs and panes
            // actually get created. In the window layer, we're gonna cloak the
            // window till this event is fired, so we don't actually see this
            // frame until we're actually all ready to go.
            //
            // This will result in the window seemingly not loading as fast, but
            // it will actually take exactly the same amount of time before it's
            // usable.
            //
            // We also experimented with drawing a solid BG color before the
            // initialization is finished. However, there are still a few frames
            // after the frame is displayed before the XAML content first draws,
            // so that didn't actually resolve any issues.
            DispatcherQueue().TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Normal, [weak = get_weak()]() {
                if (auto self{ weak.get() })
                {
                    WT_STARTUP_MARK("pageInitializedRaise");
                    self->Initialized.raise(*self, nullptr);
                }
            });
        }
    }

    // Method Description:
    // - Show a dialog with "About" information. Displays the app's Display
    //   Name, version, getting started link, source code link, documentation link, release
    //   Notes link, send feedback link and privacy policy link.
    void TerminalPage::_ShowAboutDialog()
    {
        _ShowDialogHelper(L"AboutDialog");
    }

    winrt::hstring TerminalPage::ApplicationDisplayName()
    {
        return CascadiaSettings::ApplicationDisplayName();
    }

    winrt::hstring TerminalPage::ApplicationVersion()
    {
        return CascadiaSettings::ApplicationVersion();
    }

    // Method Description:
    // - Helper to show a content dialog
    // - We only open a content dialog if there isn't one open already
    winrt::Windows::Foundation::IAsyncOperation<ContentDialogResult> TerminalPage::_ShowDialogHelper(const std::wstring_view& name)
    {
        if (auto presenter{ _dialogPresenter.get() })
        {
            co_return co_await presenter.ShowDialog(FindName(name).try_as<WUX::Controls::ContentDialog>());
        }
        co_return ContentDialogResult::None;
    }

    // Method Description:
    // - Displays the unified close confirmation dialog configured for the
    //   given scenario. Resets the "don't ask me again" checkbox before showing.
    //   If the user confirms and checked "don't ask me again", sets
    //   confirmOnClose to Never and writes settings to disk.
    // - Only one dialog can be visible at a time. If another dialog is visible
    //   when this is called, nothing happens. See _ShowDialog for details
    winrt::Windows::Foundation::IAsyncOperation<ContentDialogResult> TerminalPage::_ShowConfirmCloseDialog(ConfirmCloseDialogKind kind)
    {
        // Load the dialog (triggers x:Load) and configure its strings.
        const auto dialog = FindName(L"ConfirmCloseDialog").as<ContentDialog>();

        winrt::hstring title;
        winrt::hstring primary;
        switch (kind)
        {
        case ConfirmCloseDialogKind::CloseAll:
            title = RS_(L"ConfirmCloseDialog_CloseAllTitle");
            primary = RS_(L"ConfirmCloseDialog_CloseAllPrimary");
            break;
        case ConfirmCloseDialogKind::Window:
            title = RS_(L"ConfirmCloseDialog_WindowTitle");
            primary = RS_(L"ConfirmCloseDialog_WindowPrimary");
            break;
        case ConfirmCloseDialogKind::Tab:
            title = RS_(L"ConfirmCloseDialog_TabTitle");
            primary = RS_(L"ConfirmCloseDialog_TabPrimary");
            break;
        case ConfirmCloseDialogKind::MultiplePanes:
            title = RS_(L"ConfirmCloseDialog_MultiplePanesTitle");
            primary = RS_(L"ConfirmCloseDialog_MultiplePanesPrimary");
            break;
        case ConfirmCloseDialogKind::MultipleTabs:
            title = RS_(L"ConfirmCloseDialog_MultipleTabsTitle");
            primary = RS_(L"ConfirmCloseDialog_MultipleTabsPrimary");
            break;
        case ConfirmCloseDialogKind::Pane:
            title = RS_(L"ConfirmCloseDialog_PaneTitle");
            primary = RS_(L"ConfirmCloseDialog_PanePrimary");
            break;
        }
        dialog.Title(winrt::box_value(title));
        dialog.PrimaryButtonText(primary);
        dialog.CloseButtonText(RS_(L"ConfirmCloseDialog_Cancel"));

        // BODGY: After a ContentDialog is dismissed, FindName() can no longer
        // resolve children inside it. Use Content() to get the checkbox directly.
        const auto checkbox = dialog.Content().as<CheckBox>();
        checkbox.IsChecked(false);

        auto result = ContentDialogResult::None;
        if (auto presenter{ _dialogPresenter.get() })
        {
            const auto weak = get_weak();
            result = co_await presenter.ShowDialog(dialog);

            // ShowDialog blocks until the dialog is dismissed, so it is
            // possible for `this` to be torn down while we wait. Re-acquire
            // a strong reference before touching any of our state.
            const auto strong = weak.get();
            if (!strong)
            {
                co_return ContentDialogResult::None;
            }

            if (result == ContentDialogResult::Primary && checkbox.IsChecked().Value())
            {
                _settings.GlobalSettings().ConfirmOnClose(ConfirmOnClose::Never);
                _settings.WriteSettingsToDisk();
            }
        }

        co_return result;
    }

    // Method Description:
    // - Displays a dialog for warnings found while closing the terminal tab marked as read-only
    winrt::Windows::Foundation::IAsyncOperation<ContentDialogResult> TerminalPage::_ShowCloseReadOnlyDialog()
    {
        return _ShowDialogHelper(L"CloseReadOnlyDialog");
    }

    // Method Description:
    // - Displays a dialog to warn the user about the fact that the text that
    //   they are trying to paste contains the "new line" character which can
    //   have the effect of starting commands without the user's knowledge if
    //   it is pasted on a shell where the "new line" character marks the end
    //   of a command.
    // - Only one dialog can be visible at a time. If another dialog is visible
    //   when this is called, nothing happens. See _ShowDialog for details
    winrt::Windows::Foundation::IAsyncOperation<ContentDialogResult> TerminalPage::_ShowMultiLinePasteWarningDialog()
    {
        return _ShowDialogHelper(L"MultiLinePasteDialog");
    }

    // Method Description:
    // - Displays a dialog to warn the user about the fact that the text that
    //   they are trying to paste is very long, in case they did not mean to
    //   paste it but pressed the paste shortcut by accident.
    // - Only one dialog can be visible at a time. If another dialog is visible
    //   when this is called, nothing happens. See _ShowDialog for details
    winrt::Windows::Foundation::IAsyncOperation<ContentDialogResult> TerminalPage::_ShowLargePasteWarningDialog()
    {
        return _ShowDialogHelper(L"LargePasteDialog");
    }

    // Method Description:
    // - Populates the new tab flyout with one entry per Profile, displaying
    //   the profile's name. Clicking each flyout item will open a new tab with
    //   that profile.
    //   Below the profiles are the static menu items: settings, command palette
    void TerminalPage::_PopulateNewTabFlyout(const WUX::Controls::MenuFlyout& newTabFlyout)
    {
        // Create profile entries from the NewTabMenu configuration using a
        // recursive helper function. This returns a std::vector of FlyoutItemBases,
        // that we then add to our Flyout.
        auto entries = _currentWindowSettings().NewTabMenu();
        auto items = _CreateNewTabFlyoutItems(entries);
        for (const auto& item : items)
        {
            newTabFlyout.Items().Append(item);
        }

        // add menu separator
        auto separatorItem = WUX::Controls::MenuFlyoutSeparator{};
        newTabFlyout.Items().Append(separatorItem);

        // add static items
        {
            // Create the settings button.
            auto settingsItem = WUX::Controls::MenuFlyoutItem{};
            settingsItem.Text(RS_(L"SettingsMenuItem"));
            const auto settingsToolTip = RS_(L"SettingsToolTip");

            WUX::Controls::ToolTipService::SetToolTip(settingsItem, box_value(settingsToolTip));
            Automation::AutomationProperties::SetHelpText(settingsItem, settingsToolTip);

            WUX::Controls::SymbolIcon ico{};
            ico.Symbol(WUX::Controls::Symbol::Setting);
            settingsItem.Icon(ico);

            settingsItem.Click({ this, &TerminalPage::_SettingsButtonOnClick });
            newTabFlyout.Items().Append(settingsItem);

            auto actionMap = _settings.ActionMap();
            const auto settingsKeyChord{ actionMap.GetKeyBindingForAction(L"Terminal.OpenSettingsUI") };
            if (settingsKeyChord)
            {
                _SetAcceleratorForMenuItem(settingsItem, settingsKeyChord);
            }

            // Create the command palette button.
            auto commandPaletteFlyout = WUX::Controls::MenuFlyoutItem{};
            commandPaletteFlyout.Text(RS_(L"CommandPaletteMenuItem"));
            const auto commandPaletteToolTip = RS_(L"CommandPaletteToolTip");

            WUX::Controls::ToolTipService::SetToolTip(commandPaletteFlyout, box_value(commandPaletteToolTip));
            Automation::AutomationProperties::SetHelpText(commandPaletteFlyout, commandPaletteToolTip);

            WUX::Controls::FontIcon commandPaletteIcon{};
            commandPaletteIcon.Glyph(L"\xE945");
            commandPaletteIcon.FontFamily(Media::FontFamily{ L"Segoe Fluent Icons, Segoe MDL2 Assets" });
            commandPaletteFlyout.Icon(commandPaletteIcon);

            commandPaletteFlyout.Click({ this, &TerminalPage::_CommandPaletteButtonOnClick });
            newTabFlyout.Items().Append(commandPaletteFlyout);

            const auto commandPaletteKeyChord{ actionMap.GetKeyBindingForAction(L"Terminal.ToggleCommandPalette") };
            if (commandPaletteKeyChord)
            {
                _SetAcceleratorForMenuItem(commandPaletteFlyout, commandPaletteKeyChord);
            }

            // Create the about button.
            auto aboutFlyout = WUX::Controls::MenuFlyoutItem{};
            aboutFlyout.Text(RS_(L"AboutMenuItem"));
            const auto aboutToolTip = RS_(L"AboutToolTip");

            WUX::Controls::ToolTipService::SetToolTip(aboutFlyout, box_value(aboutToolTip));
            Automation::AutomationProperties::SetHelpText(aboutFlyout, aboutToolTip);

            WUX::Controls::SymbolIcon aboutIcon{};
            aboutIcon.Symbol(WUX::Controls::Symbol::Help);
            aboutFlyout.Icon(aboutIcon);

            aboutFlyout.Click({ this, &TerminalPage::_AboutButtonOnClick });
            newTabFlyout.Items().Append(aboutFlyout);
        }
    }

    // Method Description:
    // - Builds the flyout (dropdown) attached to the new tab button, and
    //   attaches it to the button.
    // - Only the empty flyout is created here. Creating an icon, a rich tooltip
    //   and a run-as-administrator flyout for every profile is a measurable
    //   part of startup, and most windows never open this menu. The items are
    //   built by _PopulateNewTabFlyout the first time the flyout opens, and the
    //   settings reload creates a new flyout.
    void TerminalPage::_CreateNewTabFlyout()
    {
        auto newTabFlyout = WUX::Controls::MenuFlyout{};
        newTabFlyout.Placement(WUX::Controls::Primitives::FlyoutPlacementMode::BottomEdgeAlignedLeft);

        // Before opening the fly-out set focus on the current tab
        // so no matter how fly-out is closed later on the focus will return to some tab.
        // We cannot do it on closing because if the window loses focus (alt+tab)
        // the closing event is not fired.
        // It is important to set the focus on the tab
        // Since the previous focus location might be discarded in the background,
        // e.g., the command palette will be dismissed by the menu,
        // and then closing the fly-out will move the focus to wrong location.
        newTabFlyout.Opening([weakThis{ get_weak() }](const auto& sender, auto&&) {
            if (auto page{ weakThis.get() })
            {
                if (const auto flyout{ sender.try_as<WUX::Controls::MenuFlyout>() }; flyout && flyout.Items().Size() == 0)
                {
                    page->_PopulateNewTabFlyout(flyout);
                }

                page->_FocusCurrentTab(true);

                TraceLoggingWrite(
                    g_hTerminalAppProvider,
                    "NewTabMenuOpened",
                    TraceLoggingDescription("Event emitted when the new tab menu is opened"),
                    TraceLoggingValue(page->NumberOfTabs(), "TabCount", "The Count of tabs currently opened in this window"),
                    TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
                    TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));
            }
        });
        // Necessary for fly-out sub items to get focus on a tab before collapsing. Related to #15049
        newTabFlyout.Closing([weakThis{ get_weak() }](auto&&, auto&&) {
            if (auto page{ weakThis.get() })
            {
                if (!page->_commandPaletteIs(Visibility::Visible))
                {
                    page->_FocusCurrentTab(true);
                }

                TraceLoggingWrite(
                    g_hTerminalAppProvider,
                    "NewTabMenuClosed",
                    TraceLoggingDescription("Event emitted when the new tab menu is closed"),
                    TraceLoggingValue(page->NumberOfTabs(), "TabCount", "The Count of tabs currently opened in this window"),
                    TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
                    TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));
            }
        });
        _newTabButton.Flyout(newTabFlyout);
    }

    // Method Description:
    // - For a given list of tab menu entries, this method will create the corresponding
    //   list of flyout items. This is a recursive method that calls itself when it comes
    //   across a folder entry.
    std::vector<WUX::Controls::MenuFlyoutItemBase> TerminalPage::_CreateNewTabFlyoutItems(IVector<NewTabMenuEntry> entries)
    {
        std::vector<WUX::Controls::MenuFlyoutItemBase> items;

        if (entries == nullptr || entries.Size() == 0)
        {
            return items;
        }

        for (const auto& entry : entries)
        {
            if (entry == nullptr)
            {
                continue;
            }

            switch (entry.Type())
            {
            case NewTabMenuEntryType::Separator:
            {
                items.push_back(WUX::Controls::MenuFlyoutSeparator{});
                break;
            }
            // A folder has a custom name and icon, and has a number of entries that require
            // us to call this method recursively.
            case NewTabMenuEntryType::Folder:
            {
                const auto folderEntry = entry.as<FolderEntry>();
                const auto folderEntries = folderEntry.Entries();

                // If the folder is empty, we should skip the entry if AllowEmpty is false, or
                // when the folder should inline.
                // The IsEmpty check includes semantics for nested (empty) folders
                if (folderEntries.Size() == 0 && (!folderEntry.AllowEmpty() || folderEntry.Inlining() == FolderEntryInlining::Auto))
                {
                    break;
                }

                // Recursively generate flyout items
                auto folderEntryItems = _CreateNewTabFlyoutItems(folderEntries);

                // If the folder should auto-inline and there is only one item, do so.
                if (folderEntry.Inlining() == FolderEntryInlining::Auto && folderEntryItems.size() == 1)
                {
                    for (auto const& folderEntryItem : folderEntryItems)
                    {
                        items.push_back(folderEntryItem);
                    }

                    break;
                }

                // Otherwise, create a flyout
                auto folderItem = WUX::Controls::MenuFlyoutSubItem{};
                folderItem.Text(folderEntry.Name());

                auto icon = _CreateNewTabFlyoutIcon(folderEntry.Icon().Resolved());
                folderItem.Icon(icon);

                for (const auto& folderEntryItem : folderEntryItems)
                {
                    folderItem.Items().Append(folderEntryItem);
                }

                // If the folder is empty, and by now we know we set AllowEmpty to true,
                // create a placeholder item here
                if (folderEntries.Size() == 0)
                {
                    auto placeholder = WUX::Controls::MenuFlyoutItem{};
                    placeholder.Text(RS_(L"NewTabMenuFolderEmpty"));
                    placeholder.IsEnabled(false);

                    folderItem.Items().Append(placeholder);
                }

                items.push_back(folderItem);
                break;
            }
            // Any "collection entry" will simply make us add each profile in the collection
            // separately. This collection is stored as a map <int, Profile>, so the correct
            // profile index is already known.
            case NewTabMenuEntryType::RemainingProfiles:
            case NewTabMenuEntryType::MatchProfiles:
            {
                const auto remainingProfilesEntry = entry.as<ProfileCollectionEntry>();
                if (remainingProfilesEntry.Profiles() == nullptr)
                {
                    break;
                }

                for (auto&& [profileIndex, remainingProfile] : remainingProfilesEntry.Profiles())
                {
                    items.push_back(_CreateNewTabFlyoutProfile(remainingProfile, profileIndex, {}));
                }

                break;
            }
            // A single profile, the profile index is also given in the entry
            case NewTabMenuEntryType::Profile:
            {
                const auto profileEntry = entry.as<ProfileEntry>();
                if (profileEntry.Profile() == nullptr)
                {
                    break;
                }

                auto profileItem = _CreateNewTabFlyoutProfile(profileEntry.Profile(), profileEntry.ProfileIndex(), profileEntry.Icon().Resolved());
                items.push_back(profileItem);
                break;
            }
            case NewTabMenuEntryType::Action:
            {
                const auto actionEntry = entry.as<ActionEntry>();
                const auto actionId = actionEntry.ActionId();
                if (_settings.ActionMap().GetActionByID(actionId))
                {
                    auto actionItem = _CreateNewTabFlyoutAction(actionId, actionEntry.Icon().Resolved());
                    items.push_back(actionItem);
                }

                break;
            }
            }
        }

        return items;
    }

    // Method Description:
    // - This method creates a flyout menu item for a given profile with the given index.
    //   It makes sure to set the correct icon, keybinding, and click-action.
    WUX::Controls::MenuFlyoutItem TerminalPage::_CreateNewTabFlyoutProfile(const Profile profile, int profileIndex, const winrt::hstring& iconPathOverride)
    {
        auto profileMenuItem = WUX::Controls::MenuFlyoutItem{};

        // Add the keyboard shortcuts based on the number of profiles defined
        // Look for a keychord that is bound to the equivalent
        // NewTab(ProfileIndex=N) action
        NewTerminalArgs newTerminalArgs{ profileIndex };
        NewTabArgs newTabArgs{ newTerminalArgs };
        const auto id = fmt::format(FMT_COMPILE(L"Terminal.OpenNewTabProfile{}"), profileIndex);
        const auto profileKeyChord{ _settings.ActionMap().GetKeyBindingForAction(id) };

        // make sure we find one to display
        if (profileKeyChord)
        {
            _SetAcceleratorForMenuItem(profileMenuItem, profileKeyChord);
        }

        auto profileName = profile.Name();
        profileMenuItem.Text(profileName);

        // If a custom icon path has been specified, set it as the icon for
        // this flyout item. Otherwise, if an icon is set for this profile, set that icon
        // for this flyout item.
        const auto& iconPath = iconPathOverride.empty() ? profile.Icon().Resolved() : iconPathOverride;
        if (!iconPath.empty())
        {
            const auto icon = _CreateNewTabFlyoutIcon(iconPath);
            profileMenuItem.Icon(icon);
        }

        if (profile.Guid() == _currentWindowSettings().DefaultProfile())
        {
            // Contrast the default profile with others in font weight.
            profileMenuItem.FontWeight(StaticFontWeights::Bold);
        }

        auto newTabRun = WUX::Documents::Run();
        newTabRun.Text(RS_(L"NewTabRun/Text"));
        auto newPaneRun = WUX::Documents::Run();
        newPaneRun.Text(RS_(L"NewPaneRun/Text"));
        newPaneRun.FontStyle(FontStyle::Italic);
        auto newWindowRun = WUX::Documents::Run();
        newWindowRun.Text(RS_(L"NewWindowRun/Text"));
        newWindowRun.FontStyle(FontStyle::Italic);
        auto elevatedRun = WUX::Documents::Run();
        elevatedRun.Text(RS_(L"ElevatedRun/Text"));
        elevatedRun.FontStyle(FontStyle::Italic);

        auto textBlock = WUX::Controls::TextBlock{};
        textBlock.Inlines().Append(newTabRun);
        textBlock.Inlines().Append(WUX::Documents::LineBreak{});
        textBlock.Inlines().Append(newPaneRun);
        textBlock.Inlines().Append(WUX::Documents::LineBreak{});
        textBlock.Inlines().Append(newWindowRun);
        textBlock.Inlines().Append(WUX::Documents::LineBreak{});
        textBlock.Inlines().Append(elevatedRun);

        auto toolTip = WUX::Controls::ToolTip{};
        toolTip.Content(textBlock);
        WUX::Controls::ToolTipService::SetToolTip(profileMenuItem, toolTip);

        profileMenuItem.Click([profileIndex, weakThis{ get_weak() }](auto&&, auto&&) {
            if (auto page{ weakThis.get() })
            {
                TraceLoggingWrite(
                    g_hTerminalAppProvider,
                    "NewTabMenuItemClicked",
                    TraceLoggingDescription("Event emitted when an item from the new tab menu is invoked"),
                    TraceLoggingValue(page->NumberOfTabs(), "TabCount", "The count of tabs currently opened in this window"),
                    TraceLoggingValue("Profile", "ItemType", "The type of item that was clicked in the new tab menu"),
                    TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
                    TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));

                NewTerminalArgs newTerminalArgs{ profileIndex };
                page->_OpenNewTerminalViaDropdown(newTerminalArgs);
            }
        });

        // Using the static method on the base class seems to do what we want in terms of placement.
        WUX::Controls::Primitives::FlyoutBase::SetAttachedFlyout(profileMenuItem, _CreateRunAsAdminFlyout(profileIndex));

        // Since we are not setting the ContextFlyout property of the item we have to handle the ContextRequested event
        // and rely on the base class to show our menu.
        profileMenuItem.ContextRequested([profileMenuItem](auto&&, auto&&) {
            WUX::Controls::Primitives::FlyoutBase::ShowAttachedFlyout(profileMenuItem);
        });

        return profileMenuItem;
    }

    // Method Description:
    // - This method creates a flyout menu item for a given action
    //   It makes sure to set the correct icon, keybinding, and click-action.
    WUX::Controls::MenuFlyoutItem TerminalPage::_CreateNewTabFlyoutAction(const winrt::hstring& actionId, const winrt::hstring& iconPathOverride)
    {
        auto actionMenuItem = WUX::Controls::MenuFlyoutItem{};
        const auto action{ _settings.ActionMap().GetActionByID(actionId) };
        const auto actionKeyChord{ _settings.ActionMap().GetKeyBindingForAction(actionId) };

        if (actionKeyChord)
        {
            _SetAcceleratorForMenuItem(actionMenuItem, actionKeyChord);
        }

        actionMenuItem.Text(action.Name());

        // If a custom icon path has been specified, set it as the icon for
        // this flyout item. Otherwise, if an icon is set for this action, set that icon
        // for this flyout item.
        const auto& iconPath = iconPathOverride.empty() ? action.Icon().Resolved() : iconPathOverride;
        if (!iconPath.empty())
        {
            const auto icon = _CreateNewTabFlyoutIcon(iconPath);
            actionMenuItem.Icon(icon);
        }

        actionMenuItem.Click([action, weakThis{ get_weak() }](auto&&, auto&&) {
            if (auto page{ weakThis.get() })
            {
                TraceLoggingWrite(
                    g_hTerminalAppProvider,
                    "NewTabMenuItemClicked",
                    TraceLoggingDescription("Event emitted when an item from the new tab menu is invoked"),
                    TraceLoggingValue(page->NumberOfTabs(), "TabCount", "The count of tabs currently opened in this window"),
                    TraceLoggingValue("Action", "ItemType", "The type of item that was clicked in the new tab menu"),
                    TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
                    TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));

                page->_actionDispatch->DoAction(action.ActionAndArgs());
            }
        });

        return actionMenuItem;
    }

    // Method Description:
    // - Helper method to create an IconElement that can be passed to MenuFlyoutItems and
    //   MenuFlyoutSubItems
    IconElement TerminalPage::_CreateNewTabFlyoutIcon(const winrt::hstring& iconSource)
    {
        if (iconSource.empty())
        {
            return nullptr;
        }

        auto icon = UI::IconPathConverter::IconWUX(iconSource);
        Automation::AutomationProperties::SetAccessibilityView(icon, Automation::Peers::AccessibilityView::Raw);

        return icon;
    }

    // Function Description:
    // Called when the openNewTabDropdown keybinding is used.
    // Shows the dropdown flyout.
    void TerminalPage::_OpenNewTabDropdown()
    {
        // Full-bleed chrome has no title bar: open it from the tabs' own chevron.
        if (_fullBleedChrome && _tabsAtBottom && BottomTabsStrip())
        {
            Controls::Primitives::FlyoutShowOptions options;
            options.Placement(Controls::Primitives::FlyoutPlacementMode::TopEdgeAlignedLeft);
            _newTabButton.Flyout().ShowAt(BottomNewTabMenuButton(), options);
            return;
        }
        if (_fullBleedChrome && RailHeader())
        {
            const auto right = _fullBleedSide == TabsPosition::Right;
            _newTabButton.Flyout().ShowAt(_verticalTabsPaneCollapsed ? RailTrayNewTabMenuButton() : right ? RailRightNewTabMenuButton() : RailNewTabMenuButton());
            return;
        }
        _newTabButton.Flyout().ShowAt(_newTabButton);
    }

    void TerminalPage::_OpenNewTerminalViaDropdown(const NewTerminalArgs newTerminalArgs)
    {
        // if alt is pressed, open a pane
        const auto rAltState = winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::RightMenu);
        const auto lAltState = winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::LeftMenu);
        const auto altPressed = WI_IsFlagSet(lAltState, CoreVirtualKeyStates::Down) ||
                                WI_IsFlagSet(rAltState, CoreVirtualKeyStates::Down);

        const auto shiftState{ winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Shift) };
        const auto rShiftState = winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::RightShift);
        const auto lShiftState = winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::LeftShift);
        const auto shiftPressed{ WI_IsFlagSet(shiftState, CoreVirtualKeyStates::Down) ||
                                 WI_IsFlagSet(lShiftState, CoreVirtualKeyStates::Down) ||
                                 WI_IsFlagSet(rShiftState, CoreVirtualKeyStates::Down) };

        const auto ctrlState{ winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Control) };
        const auto rCtrlState = winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::RightControl);
        const auto lCtrlState = winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::LeftControl);
        const auto ctrlPressed{ WI_IsFlagSet(ctrlState, CoreVirtualKeyStates::Down) ||
                                WI_IsFlagSet(rCtrlState, CoreVirtualKeyStates::Down) ||
                                WI_IsFlagSet(lCtrlState, CoreVirtualKeyStates::Down) };

        // Check for DebugTap
        auto debugTap = this->_settings.GlobalSettings().DebugFeaturesEnabled() &&
                        WI_IsFlagSet(lAltState, CoreVirtualKeyStates::Down) &&
                        WI_IsFlagSet(rAltState, CoreVirtualKeyStates::Down);

        const auto dispatchToElevatedWindow = ctrlPressed && !IsRunningElevated();

        auto sessionType = "";
        if ((shiftPressed || dispatchToElevatedWindow) && !debugTap)
        {
            // Manually fill in the evaluated profile.
            if (newTerminalArgs.ProfileIndex() != nullptr)
            {
                // We want to promote the index to a GUID because there is no "launch to profile index" command.
                const auto profile = _settings.GetProfileForArgs(newTerminalArgs);
                if (profile)
                {
                    newTerminalArgs.Profile(::Microsoft::Console::Utils::GuidToString(profile.Guid()));
                    newTerminalArgs.StartingDirectory(_evaluatePathForCwd(profile.EvaluatedStartingDirectory()));
                }
            }

            if (dispatchToElevatedWindow)
            {
                _OpenElevatedWT(newTerminalArgs);
                sessionType = "ElevatedWindow";
            }
            else
            {
                _OpenNewWindow(newTerminalArgs);
                sessionType = "Window";
            }
        }
        else
        {
            const auto newPane = _MakePane(newTerminalArgs);
            // If the newTerminalArgs caused us to open an elevated window
            // instead of creating a pane, it may have returned nullptr. Just do
            // nothing then.
            if (!newPane)
            {
                return;
            }
            if (altPressed && !debugTap)
            {
                this->_SplitPane(_GetFocusedTabImpl(),
                                 SplitDirection::Automatic,
                                 0.5f,
                                 newPane);
                sessionType = "Pane";
            }
            else
            {
                _CreateNewTabFromPane(newPane);
                sessionType = "Tab";
            }
        }

        TraceLoggingWrite(
            g_hTerminalAppProvider,
            "NewTabMenuCreatedNewTerminalSession",
            TraceLoggingDescription("Event emitted when a new terminal was created via the new tab menu"),
            TraceLoggingValue(NumberOfTabs(), "NewTabCount", "The count of tabs currently opened in this window"),
            TraceLoggingValue(sessionType, "SessionType", "The type of session that was created"),
            TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
            TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));
    }

    std::wstring TerminalPage::_evaluatePathForCwd(const std::wstring_view path)
    {
        return Utils::EvaluateStartingDirectory(_WindowProperties.VirtualWorkingDirectory(), path);
    }

    // Method Description:
    // - Creates a new connection based on the profile settings
    // Arguments:
    // - the profile we want the settings from
    // - the terminal settings
    // Return value:
    // - the desired connection
    TerminalConnection::ITerminalConnection TerminalPage::_CreateConnectionFromSettings(Profile profile,
                                                                                        IControlSettings settings,
                                                                                        const bool inheritCursor)
    {
        static const auto textMeasurement = [&]() -> std::wstring_view {
            switch (_currentWindowSettings().TextMeasurement())
            {
            case TextMeasurement::Graphemes:
                return L"graphemes";
            case TextMeasurement::Wcswidth:
                return L"wcswidth";
            case TextMeasurement::Console:
                return L"console";
            default:
                return {};
            }
        }();
        static const auto ambiguousIsWide = [&]() -> bool {
            return _currentWindowSettings().AmbiguousWidth() == AmbiguousWidth::Wide;
        }();

        TerminalConnection::ITerminalConnection connection{ nullptr };

        auto connectionType = profile.ConnectionType();
        winrt::Windows::Foundation::Collections::ValueSet valueSet;

        if (connectionType == TerminalConnection::AzureConnection::ConnectionType() &&
            TerminalConnection::AzureConnection::IsAzureConnectionAvailable())
        {
            connection = TerminalConnection::AzureConnection{};
            valueSet = TerminalConnection::ConptyConnection::CreateSettings(winrt::hstring{},
                                                                            L".",
                                                                            L"Azure",
                                                                            false,
                                                                            L"",
                                                                            nullptr,
                                                                            settings.InitialRows(),
                                                                            settings.InitialCols(),
                                                                            winrt::guid(),
                                                                            profile.Guid());
        }

        else
        {
            auto settingsInternal{ winrt::get_self<Settings::TerminalSettings>(settings) };
            const auto environment = settingsInternal->EnvironmentVariables();

            // Update the path to be relative to whatever our CWD is.
            //
            // Refer to the examples in
            // https://en.cppreference.com/w/cpp/filesystem/path/append
            //
            // We need to do this here, to ensure we tell the ConptyConnection
            // the correct starting path. If we're being invoked from another
            // terminal instance (e.g. `wt -w 0 -d .`), then we have switched our
            // CWD to the provided path. We should treat the StartingDirectory
            // as relative to the current CWD.
            //
            // The connection must be informed of the current CWD on
            // construction, because the connection might not spawn the child
            // process until later, on another thread, after we've already
            // restored the CWD to its original value.
            auto newWorkingDirectory{ _evaluatePathForCwd(settings.StartingDirectory()) };
            connection = TerminalConnection::ConptyConnection{};
            valueSet = TerminalConnection::ConptyConnection::CreateSettings(settings.Commandline(),
                                                                            newWorkingDirectory,
                                                                            settings.StartingTitle(),
                                                                            settingsInternal->ReloadEnvironmentVariables(),
                                                                            _WindowProperties.VirtualEnvVars(),
                                                                            environment,
                                                                            settings.InitialRows(),
                                                                            settings.InitialCols(),
                                                                            winrt::guid(),
                                                                            profile.Guid());

            if (inheritCursor)
            {
                valueSet.Insert(L"inheritCursor", winrt::Windows::Foundation::PropertyValue::CreateBoolean(true));
            }
        }

        if (!textMeasurement.empty())
        {
            valueSet.Insert(L"textMeasurement", winrt::Windows::Foundation::PropertyValue::CreateString(textMeasurement));
        }
        if (ambiguousIsWide)
        {
            valueSet.Insert(L"ambiguousIsWide", winrt::Windows::Foundation::PropertyValue::CreateBoolean(true));
        }

        if (const auto id = settings.SessionId(); id != winrt::guid{})
        {
            valueSet.Insert(L"sessionId", winrt::Windows::Foundation::PropertyValue::CreateGuid(id));
        }

        connection.Initialize(valueSet);

        TraceLoggingWrite(
            g_hTerminalAppProvider,
            "ConnectionCreated",
            TraceLoggingDescription("Event emitted upon the creation of a connection"),
            TraceLoggingGuid(connectionType, "ConnectionTypeGuid", "The type of the connection"),
            TraceLoggingGuid(profile.Guid(), "ProfileGuid", "The profile's GUID"),
            TraceLoggingGuid(connection.SessionId(), "SessionGuid", "The WT_SESSION's GUID"),
            TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
            TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));

        return connection;
    }

    // Method Description:
    // - Starts the ConPTY + shell for the window's first tab before the XAML
    //   page exists, so the child process boots in parallel with UI startup.
    //   Only handles the plain "one new terminal tab" case; anything fancier
    //   (Azure, elevation, session restore, non-terminal content) returns
    //   nullopt and goes through the normal path.
    // - The ConPTY branch of _CreateConnectionFromSettings must stay in sync
    //   with this function.
    std::optional<PrespawnedConnection> TerminalPage::PrespawnConnection(const CascadiaSettings& settings,
                                                                         const TerminalApp::WindowProperties& windowProperties,
                                                                         const std::vector<ActionAndArgs>& startupActions,
                                                                         const til::size launchSize,
                                                                         const bool isElevated)
    try
    {
        if (!settings || !windowProperties || startupActions.empty())
        {
            return std::nullopt;
        }

        const auto& first = startupActions.front();
        if (!first || first.Action() != ShortcutAction::NewTab)
        {
            return std::nullopt;
        }
        const auto newTabArgs = first.Args().try_as<NewTabArgs>();
        if (!newTabArgs)
        {
            return std::nullopt;
        }
        const auto contentArgs = newTabArgs.ContentArgs();
        const auto args = contentArgs.try_as<NewTerminalArgs>();
        if (contentArgs && !args)
        {
            return std::nullopt;
        }
        if (args && (args.ContentId() != 0 || args.SessionId() != winrt::guid{}))
        {
            return std::nullopt;
        }

        const auto profile = settings.GetProfileForArgs(args);
        if (!profile || profile.ConnectionType() == TerminalConnection::AzureConnection::ConnectionType())
        {
            return std::nullopt;
        }

        const auto windowSettings = settings.WindowSettings(windowProperties.WindowName());
        const auto controlSettings = Settings::TerminalSettings::CreateWithNewTerminalArgs(settings, windowSettings, args);
        const auto defaultSettings = controlSettings.DefaultSettings();
        if ((defaultSettings->Elevate() && !isElevated) || defaultSettings->SessionId() != winrt::guid{})
        {
            return std::nullopt;
        }

        // Boot the child at the size the window will be laid out for (`--size`
        // wins over initialRows/Cols, as in GetLaunchDimensions) so it doesn't
        // draw its first prompt at the wrong width. Start() still resizes to
        // the real layout size if they differ.
        const auto rows = launchSize.height > 0 ? gsl::narrow_cast<uint32_t>(launchSize.height) : gsl::narrow_cast<uint32_t>(defaultSettings->InitialRows());
        const auto cols = launchSize.width > 0 ? gsl::narrow_cast<uint32_t>(launchSize.width) : gsl::narrow_cast<uint32_t>(defaultSettings->InitialCols());

        const auto startingDirectory = Utils::EvaluateStartingDirectory(windowProperties.VirtualWorkingDirectory(), defaultSettings->StartingDirectory());
        auto valueSet = TerminalConnection::ConptyConnection::CreateSettings(defaultSettings->Commandline(),
                                                                             startingDirectory,
                                                                             defaultSettings->StartingTitle(),
                                                                             defaultSettings->ReloadEnvironmentVariables(),
                                                                             windowProperties.VirtualEnvVars(),
                                                                             defaultSettings->EnvironmentVariables(),
                                                                             rows,
                                                                             cols,
                                                                             winrt::guid(),
                                                                             profile.Guid());

        std::wstring_view textMeasurement;
        switch (windowSettings.TextMeasurement())
        {
        case TextMeasurement::Graphemes:
            textMeasurement = L"graphemes";
            break;
        case TextMeasurement::Wcswidth:
            textMeasurement = L"wcswidth";
            break;
        case TextMeasurement::Console:
            textMeasurement = L"console";
            break;
        default:
            break;
        }
        if (!textMeasurement.empty())
        {
            valueSet.Insert(L"textMeasurement", winrt::Windows::Foundation::PropertyValue::CreateString(textMeasurement));
        }
        if (windowSettings.AmbiguousWidth() == AmbiguousWidth::Wide)
        {
            valueSet.Insert(L"ambiguousIsWide", winrt::Windows::Foundation::PropertyValue::CreateBoolean(true));
        }

        TerminalConnection::ConptyConnection connection;
        connection.Initialize(valueSet);

        TraceLoggingWrite(
            g_hTerminalAppProvider,
            "ConnectionCreated",
            TraceLoggingDescription("Event emitted upon the creation of a connection"),
            TraceLoggingGuid(profile.ConnectionType(), "ConnectionTypeGuid", "The type of the connection"),
            TraceLoggingGuid(profile.Guid(), "ProfileGuid", "The profile's GUID"),
            TraceLoggingGuid(connection.SessionId(), "SessionGuid", "The WT_SESSION's GUID"),
            TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
            TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));

        [](TerminalConnection::ConptyConnection c) -> safe_void_coroutine {
            co_await winrt::resume_background();
            c.Prestart();
        }(connection);

        return PrespawnedConnection{
            .settings = settings,
            .args = args,
            .profile = profile.Guid(),
            .commandline = defaultSettings->Commandline(),
            .startingDirectory = winrt::hstring{ startingDirectory },
            .connection = std::move(connection),
        };
    }
    catch (...)
    {
        LOG_CAUGHT_EXCEPTION();
        return std::nullopt;
    }

    void TerminalPage::SetPrespawnedConnection(PrespawnedConnection prespawn)
    {
        _prespawnedConnection = std::move(prespawn);
    }

    TerminalConnection::ITerminalConnection TerminalPage::_takePrespawnedConnection(const NewTerminalArgs& newTerminalArgs,
                                                                                    const Profile& profile,
                                                                                    const IControlSettings& settings)
    {
        if (!_prespawnedConnection || _prespawnedConnection->args != newTerminalArgs)
        {
            return nullptr;
        }

        auto prespawn = std::move(*_prespawnedConnection);
        _prespawnedConnection.reset();

        if (prespawn.settings == _settings &&
            prespawn.profile == profile.Guid() &&
            prespawn.commandline == settings.Commandline() &&
            std::wstring_view{ prespawn.startingDirectory } == _evaluatePathForCwd(settings.StartingDirectory()))
        {
            WT_STARTUP_MARK("prespawnConsumed");
            return prespawn.connection;
        }

        [](TerminalConnection::ConptyConnection c) -> safe_void_coroutine {
            co_await winrt::resume_background();
            c.Close();
        }(std::move(prespawn.connection));
        return nullptr;
    }

    void TerminalPage::_discardPrespawnedConnection()
    {
        if (!_prespawnedConnection)
        {
            return;
        }
        auto connection = std::move(_prespawnedConnection->connection);
        _prespawnedConnection.reset();
        [](TerminalConnection::ConptyConnection c) -> safe_void_coroutine {
            co_await winrt::resume_background();
            c.Close();
        }(std::move(connection));
    }

    TerminalConnection::ITerminalConnection TerminalPage::_duplicateConnectionForRestart(const TerminalApp::TerminalPaneContent& paneContent)
    {
        if (paneContent == nullptr)
        {
            return nullptr;
        }

        const auto& control{ paneContent.GetTermControl() };
        if (control == nullptr)
        {
            return nullptr;
        }
        const auto& connection = control.Connection();
        auto profile{ paneContent.GetProfile() };

        Settings::TerminalSettingsCreateResult controlSettings{ nullptr };

        if (profile)
        {
            // TODO GH#5047 If we cache the NewTerminalArgs, we no longer need to do this.
            profile = GetClosestProfileForDuplicationOfProfile(profile);
            controlSettings = Settings::TerminalSettings::CreateWithProfile(_settings, _currentWindowSettings(), profile);

            // Replace the Starting directory with the CWD, if given
            const auto workingDirectory = control.WorkingDirectory();
            if (Utils::IsValidDirectory(workingDirectory.c_str()))
            {
                controlSettings.DefaultSettings()->StartingDirectory(workingDirectory);
            }

            // To facilitate restarting defterm connections: grab the original
            // commandline out of the connection and shove that back into the
            // settings.
            if (const auto& conpty{ connection.try_as<TerminalConnection::ConptyConnection>() })
            {
                controlSettings.DefaultSettings()->Commandline(conpty.Commandline());
            }
        }

        return _CreateConnectionFromSettings(profile, *controlSettings.DefaultSettings(), true);
    }

    // Method Description:
    // - Called when the settings button is clicked. Launches a background
    //   thread to open the settings file in the default JSON editor.
    // Arguments:
    // - <none>
    // Return Value:
    // - <none>
    void TerminalPage::_SettingsButtonOnClick(const IInspectable&,
                                              const RoutedEventArgs&)
    {

        // check alt state
        const auto rAltState{ winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::RightMenu) };
        const auto lAltState{ winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::LeftMenu) };
        const auto altPressed{ WI_IsFlagSet(lAltState, CoreVirtualKeyStates::Down) ||
                               WI_IsFlagSet(rAltState, CoreVirtualKeyStates::Down) };

        // check shift state
        const auto shiftState{ winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Shift) };
        const auto lShiftState{ winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::LeftShift) };
        const auto rShiftState{ winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::RightShift) };
        const auto shiftPressed{ WI_IsFlagSet(shiftState, CoreVirtualKeyStates::Down) ||
                                 WI_IsFlagSet(lShiftState, CoreVirtualKeyStates::Down) ||
                                 WI_IsFlagSet(rShiftState, CoreVirtualKeyStates::Down) };

        auto target{ SettingsTarget::SettingsUI };
        if (shiftPressed)
        {
            target = SettingsTarget::SettingsFile;
        }
        else if (altPressed)
        {
            target = SettingsTarget::DefaultsFile;
        }

        const auto targetAsString = [&target]() {
            switch (target)
            {
            case SettingsTarget::SettingsFile:
                return "SettingsFile";
            case SettingsTarget::DefaultsFile:
                return "DefaultsFile";
            case SettingsTarget::SettingsUI:
            default:
                return "UI";
            }
        }();

        TraceLoggingWrite(
            g_hTerminalAppProvider,
            "NewTabMenuItemClicked",
            TraceLoggingDescription("Event emitted when an item from the new tab menu is invoked"),
            TraceLoggingValue(NumberOfTabs(), "TabCount", "The count of tabs currently opened in this window"),
            TraceLoggingValue("Settings", "ItemType", "The type of item that was clicked in the new tab menu"),
            TraceLoggingValue(targetAsString, "SettingsTarget", "The target settings file or UI"),
            TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
            TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));

        _LaunchSettings(target);
    }

    // Method Description:
    // - Called when the command palette button is clicked. Opens the command palette.
    void TerminalPage::_CommandPaletteButtonOnClick(const IInspectable&,
                                                    const RoutedEventArgs&)
    {
        auto p = LoadCommandPalette();
        p.EnableCommandPaletteMode(CommandPaletteLaunchMode::Action);
        p.Visibility(Visibility::Visible);

        TraceLoggingWrite(
            g_hTerminalAppProvider,
            "NewTabMenuItemClicked",
            TraceLoggingDescription("Event emitted when an item from the new tab menu is invoked"),
            TraceLoggingValue(NumberOfTabs(), "TabCount", "The count of tabs currently opened in this window"),
            TraceLoggingValue("CommandPalette", "ItemType", "The type of item that was clicked in the new tab menu"),
            TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
            TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));
    }

    // Method Description:
    // - Called when the about button is clicked. See _ShowAboutDialog for more info.
    // Arguments:
    // - <unused>
    // Return Value:
    // - <none>
    void TerminalPage::_AboutButtonOnClick(const IInspectable&,
                                           const RoutedEventArgs&)
    {
        _ShowAboutDialog();

        TraceLoggingWrite(
            g_hTerminalAppProvider,
            "NewTabMenuItemClicked",
            TraceLoggingDescription("Event emitted when an item from the new tab menu is invoked"),
            TraceLoggingValue(NumberOfTabs(), "TabCount", "The count of tabs currently opened in this window"),
            TraceLoggingValue("About", "ItemType", "The type of item that was clicked in the new tab menu"),
            TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
            TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));
    }

    // Method Description:
    // - Called when the users pressed keyBindings while CommandPaletteElement is open.
    // - As of GH#8480, this is also bound to the TabRowControl's KeyUp event.
    //   That should only fire when focus is in the tab row, which is hard to
    //   do. Notably, that's possible:
    //   - When you have enough tabs to make the little scroll arrows appear,
    //     click one, then hit tab
    //   - When Narrator is in Scan mode (which is the a11y bug we're fixing here)
    // - This method is effectively an extract of TermControl::_KeyHandler and TermControl::_TryHandleKeyBinding.
    // Arguments:
    // - e: the KeyRoutedEventArgs containing info about the keystroke.
    // Return Value:
    // - <none>
    void TerminalPage::_KeyDownHandler(const winrt::Windows::Foundation::IInspectable& /*sender*/, const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e)
    {
        const auto keyStatus = e.KeyStatus();
        const auto vkey = gsl::narrow_cast<WORD>(e.OriginalKey());
        const auto scanCode = gsl::narrow_cast<WORD>(keyStatus.ScanCode);
        const auto modifiers = _GetPressedModifierKeys();

        // GH#11076:
        // For some weird reason we sometimes receive a WM_KEYDOWN
        // message without vkey or scanCode if a user drags a tab.
        // The KeyChord constructor has a debug assertion ensuring that all KeyChord
        // either have a valid vkey/scanCode. This is important, because this prevents
        // accidental insertion of invalid KeyChords into classes like ActionMap.
        if (!vkey && !scanCode)
        {
            return;
        }

        // Alt-Numpad# input will send us a character once the user releases
        // Alt, so we should be ignoring the individual keydowns. The character
        // will be sent through the TSFInputControl. See GH#1401 for more
        // details
        if (modifiers.IsAltPressed() && (vkey >= VK_NUMPAD0 && vkey <= VK_NUMPAD9))
        {
            return;
        }

        // GH#2235: Terminal::Settings hasn't been modified to differentiate
        // between AltGr and Ctrl+Alt yet.
        // -> Don't check for key bindings if this is an AltGr key combination.
        if (modifiers.IsAltGrPressed())
        {
            return;
        }

        const auto actionMap = _settings.ActionMap();
        if (!actionMap)
        {
            return;
        }

        const auto cmd = actionMap.GetActionByKeyChord({
            modifiers.IsCtrlPressed(),
            modifiers.IsAltPressed(),
            modifiers.IsShiftPressed(),
            modifiers.IsWinPressed(),
            vkey,
            scanCode,
        });
        if (!cmd)
        {
            return;
        }

        if (!_actionDispatch->DoAction(cmd.ActionAndArgs()))
        {
            return;
        }

        if (_commandPaletteIs(Visibility::Visible) &&
            cmd.ActionAndArgs().Action() != ShortcutAction::ToggleCommandPalette)
        {
            CommandPaletteElement().Visibility(Visibility::Collapsed);
        }
        if (_suggestionsControlIs(Visibility::Visible) &&
            cmd.ActionAndArgs().Action() != ShortcutAction::ToggleCommandPalette)
        {
            SuggestionsElement().Visibility(Visibility::Collapsed);
        }

        // Let's assume the user has bound the dead key "^" to a sendInput command that sends "b".
        // If the user presses the two keys "^a" it'll produce "bâ", despite us marking the key event as handled.
        // The following is used to manually "consume" such dead keys and clear them from the keyboard state.
        _ClearKeyboardState(vkey, scanCode);
        e.Handled(true);
    }

    bool TerminalPage::OnDirectKeyEvent(const uint32_t vkey, const uint8_t scanCode, const bool /*extended*/, const bool down)
    {
        const auto modifiers = _GetPressedModifierKeys();
        if (vkey == VK_SPACE && modifiers.IsAltPressed() && down)
        {
            if (const auto actionMap = _settings.ActionMap())
            {
                if (const auto cmd = actionMap.GetActionByKeyChord({
                        modifiers.IsCtrlPressed(),
                        modifiers.IsAltPressed(),
                        modifiers.IsShiftPressed(),
                        modifiers.IsWinPressed(),
                        gsl::narrow_cast<int32_t>(vkey),
                        scanCode,
                    }))
                {
                    return _actionDispatch->DoAction(cmd.ActionAndArgs());
                }
            }
        }
        return false;
    }

    // Method Description:
    // - Get the modifier keys that are currently pressed. This can be used to
    //   find out which modifiers (ctrl, alt, shift) are pressed in events that
    //   don't necessarily include that state.
    // - This is a copy of TermControl::_GetPressedModifierKeys.
    // Return Value:
    // - The Microsoft::Terminal::Core::ControlKeyStates representing the modifier key states.
    ControlKeyStates TerminalPage::_GetPressedModifierKeys() noexcept
    {
        // DONT USE
        //      != CoreVirtualKeyStates::None
        // OR
        //      == CoreVirtualKeyStates::Down
        // Sometimes with the key down, the state is Down | Locked.
        // Sometimes with the key up, the state is Locked.
        // IsFlagSet(Down) is the only correct solution.

        struct KeyModifier
        {
            VirtualKey vkey;
            ControlKeyStates flags;
        };

        constexpr std::array<KeyModifier, 7> modifiers{ {
            { VirtualKey::RightMenu, ControlKeyStates::RightAltPressed },
            { VirtualKey::LeftMenu, ControlKeyStates::LeftAltPressed },
            { VirtualKey::RightControl, ControlKeyStates::RightCtrlPressed },
            { VirtualKey::LeftControl, ControlKeyStates::LeftCtrlPressed },
            { VirtualKey::Shift, ControlKeyStates::ShiftPressed },
            { VirtualKey::RightWindows, ControlKeyStates::RightWinPressed },
            { VirtualKey::LeftWindows, ControlKeyStates::LeftWinPressed },
        } };

        ControlKeyStates flags;

        for (const auto& mod : modifiers)
        {
            const auto state = winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(mod.vkey);
            const auto isDown = WI_IsFlagSet(state, CoreVirtualKeyStates::Down);

            if (isDown)
            {
                flags |= mod.flags;
            }
        }

        return flags;
    }

    // Method Description:
    // - Discards currently pressed dead keys.
    // - This is a copy of TermControl::_ClearKeyboardState.
    // Arguments:
    // - vkey: The vkey of the key pressed.
    // - scanCode: The scan code of the key pressed.
    void TerminalPage::_ClearKeyboardState(const WORD vkey, const WORD scanCode) noexcept
    {
        std::array<BYTE, 256> keyState;
        if (!GetKeyboardState(keyState.data()))
        {
            return;
        }

        // As described in "Sometimes you *want* to interfere with the keyboard's state buffer":
        //   http://archives.miloush.net/michkap/archive/2006/09/10/748775.html
        // > "The key here is to keep trying to pass stuff to ToUnicode until -1 is not returned."
        std::array<wchar_t, 16> buffer;
        while (ToUnicodeEx(vkey, scanCode, keyState.data(), buffer.data(), gsl::narrow_cast<int>(buffer.size()), 0b1, nullptr) < 0)
        {
        }
    }

    // Method Description:
    // - Configure the AppKeyBindings to use our ShortcutActionDispatch and the updated ActionMap
    //    as the object to handle dispatching ShortcutAction events.
    // Arguments:
    // - bindings: An IActionMapView object to wire up with our event handlers
    void TerminalPage::_HookupKeyBindings(const IActionMapView& actionMap) noexcept
    {
        _bindings->SetDispatch(*_actionDispatch);
        _bindings->SetActionMap(actionMap);
    }

    // Method Description:
    // - Register our event handlers with our ShortcutActionDispatch. The
    //   ShortcutActionDispatch is responsible for raising the appropriate
    //   events for an ActionAndArgs. WE'll handle each possible event in our
    //   own way.
    // Arguments:
    // - <none>
    void TerminalPage::_RegisterActionCallbacks()
    {
        // Hook up the ShortcutActionDispatch object's events to our handlers.
        // They should all be hooked up here, regardless of whether or not
        // there's an actual keychord for them.
#define ON_ALL_ACTIONS(action) HOOKUP_ACTION(action);
        ALL_SHORTCUT_ACTIONS
        INTERNAL_SHORTCUT_ACTIONS
#undef ON_ALL_ACTIONS
    }

    // Method Description:
    // - Get the title of the currently focused terminal control. If this tab is
    //   the focused tab, then also bubble this title to any listeners of our
    //   TitleChanged event.
    // Arguments:
    // - tab: the Tab to update the title for.
    void TerminalPage::_UpdateTitle(const Tab& tab)
    {
        if (tab == _GetFocusedTab())
        {
            TitleChanged.raise(*this, nullptr);
        }
    }

    // Method Description:
    // - Connects event handlers to the TermControl for events that we want to
    //   handle. This includes:
    //    * the Copy and Paste events, for setting and retrieving clipboard data
    //      on the right thread
    // Arguments:
    // - term: The newly created TermControl to connect the events for
    void TerminalPage::_RegisterTerminalEvents(TermControl term)
    {
        term.RaiseNotice({ this, &TerminalPage::_ControlNoticeRaisedHandler });

        term.WriteToClipboard({ get_weak(), &TerminalPage::_copyToClipboard });
        term.PasteFromClipboard({ this, &TerminalPage::_PasteFromClipboardHandler });

        term.OpenHyperlink({ this, &TerminalPage::_OpenHyperlinkHandler });

        // Add an event handler for when the terminal or tab wants to set a
        // progress indicator on the taskbar
        term.SetTaskbarProgress({ get_weak(), &TerminalPage::_SetTaskbarProgressHandler });

        term.ConnectionStateChanged({ get_weak(), &TerminalPage::_ConnectionStateChangedHandler });

        term.PropertyChanged([weakThis = get_weak()](auto& /*sender*/, auto& e) {
            if (auto page{ weakThis.get() })
            {
                if (e.PropertyName() == L"BackgroundBrush")
                {
                    page->_updateThemeColors();
                }
            }
        });

        term.ShowWindowChanged({ get_weak(), &TerminalPage::_ShowWindowChangedHandler });
        term.SearchMissingCommand({ get_weak(), &TerminalPage::_SearchMissingCommandHandler });
        term.WindowSizeChanged({ get_weak(), &TerminalPage::_WindowSizeChanged });

        // Don't even register for the event if the feature is compiled off.
        if constexpr (Feature_ShellCompletions::IsEnabled())
        {
            term.CompletionsChanged({ get_weak(), &TerminalPage::_ControlCompletionsChangedHandler });
        }
        winrt::weak_ref<TermControl> weakTerm{ term };
        // The control creates its menus when first needed and tells us when one opens.
        term.MenuOpening([weak = get_weak(), weakTerm](auto&& /*sender*/, const Controls::Primitives::FlyoutBase& flyout) {
            const auto page{ weak.get() };
            const auto control{ weakTerm.get() };
            if (!page || !control || !flyout)
            {
                return;
            }
            if (const auto menu = flyout.try_as<MUX::Controls::CommandBarFlyout>())
            {
                page->_PopulateContextMenu(control, menu, menu == control.SelectionContextMenu());
            }
            else if constexpr (Feature_QuickFix::IsEnabled())
            {
                if (const auto quickFixMenu = flyout.try_as<Controls::MenuFlyout>())
                {
                    page->_PopulateQuickFixMenu(control, quickFixMenu);
                }
            }
        });
    }

    // Method Description:
    // - Connects event handlers to the Tab for events that we want to
    //   handle. This includes:
    //    * the TitleChanged event, for changing the text of the tab
    //    * the Color{Selected,Cleared} events to change the color of a tab.
    // Arguments:
    // - hostingTab: The Tab that's hosting this TermControl instance
    void TerminalPage::_RegisterTabEvents(Tab& hostingTab)
    {
        auto weakTab{ hostingTab.get_weak() };
        auto weakThis{ get_weak() };
        // PropertyChanged is the generic mechanism by which the Tab
        // communicates changes to any of its observable properties, including
        // the Title
        hostingTab.PropertyChanged([weakTab, weakThis](auto&&, const WUX::Data::PropertyChangedEventArgs& args) {
            auto page{ weakThis.get() };
            auto tab{ weakTab.get() };
            if (page && tab)
            {
                const auto propertyName = args.PropertyName();
                if (propertyName == L"Title")
                {
                    page->_UpdateTitle(*tab);
                    if (page->_verticalTabsEnabled)
                    {
                        if (const auto container = page->_TabsList().ContainerFromItem(*tab))
                        {
                            Automation::AutomationProperties::SetName(container, tab->Title());
                        }
                    }
                }
                else if (propertyName == L"Content")
                {
                    if (*tab == page->_GetFocusedTab())
                    {
                        const auto children = page->_tabContent.Children();

                        children.Clear();
                        if (auto content = tab->Content())
                        {
                            page->_tabContent.Children().Append(std::move(content));
                        }

                        if (!page->_deferStartupFocus)
                        {
                            tab->Focus(FocusState::Programmatic);
                        }
                    }
                }
            }
        });

        // Add an event handler for when the terminal or tab wants to set a
        // progress indicator on the taskbar
        hostingTab.TaskbarProgressChanged({ get_weak(), &TerminalPage::_SetTaskbarProgressHandler });

        hostingTab.RestartTerminalRequested({ get_weak(), &TerminalPage::_restartPaneConnection });
    }

    // Method Description:
    // - Helper to manually exit "zoom" when certain actions take place.
    //   Anything that modifies the state of the pane tree should probably
    //   un-zoom the focused pane first, so that the user can see the full pane
    //   tree again. These actions include:
    //   * Splitting a new pane
    //   * Closing a pane
    //   * Moving focus between panes
    //   * Resizing a pane
    // Arguments:
    // - <none>
    // Return Value:
    // - <none>
    void TerminalPage::_UnZoomIfNeeded()
    {
        if (const auto activeTab{ _GetFocusedTabImpl() })
        {
            if (activeTab->IsZoomed())
            {
                // Remove the content from the tab first, so Pane::UnZoom can
                // re-attach the content to the tree w/in the pane
                _tabContent.Children().Clear();
                // In ExitZoom, we'll change the Tab's Content(), triggering the
                // content changed event, which will re-attach the tab's new content
                // root to the tree.
                activeTab->ExitZoom();
            }
        }
    }

    // Method Description:
    // - Attempt to move focus between panes, as to focus the child on
    //   the other side of the separator. See Pane::NavigateFocus for details.
    // - Moves the focus of the currently focused tab.
    // Arguments:
    // - direction: The direction to move the focus in.
    // Return Value:
    // - Whether changing the focus succeeded. This allows a keychord to propagate
    //   to the terminal when no other panes are present (GH#6219)
    bool TerminalPage::_MoveFocus(const FocusDirection& direction)
    {
        if (const auto tabImpl{ _GetFocusedTabImpl() })
        {
            return tabImpl->NavigateFocus(direction);
        }
        return false;
    }

    // Method Description:
    // - Attempt to swap the positions of the focused pane with another pane.
    //   See Pane::SwapPane for details.
    // Arguments:
    // - direction: The direction to move the focused pane in.
    // Return Value:
    // - true if panes were swapped.
    bool TerminalPage::_SwapPane(const FocusDirection& direction)
    {
        if (const auto tabImpl{ _GetFocusedTabImpl() })
        {
            _UnZoomIfNeeded();
            return tabImpl->SwapPane(direction);
        }
        return false;
    }

    TermControl TerminalPage::_GetActiveControl() const
    {
        if (const auto tabImpl{ _GetFocusedTabImpl() })
        {
            return tabImpl->GetActiveTerminalControl();
        }
        return nullptr;
    }

    CommandPalette TerminalPage::LoadCommandPalette()
    {
        if (const auto p = CommandPaletteElement())
        {
            return p;
        }

        return _loadCommandPaletteSlowPath();
    }
    bool TerminalPage::_commandPaletteIs(WUX::Visibility visibility)
    {
        const auto p = CommandPaletteElement();
        return p && p.Visibility() == visibility;
    }

    CommandPalette TerminalPage::_loadCommandPaletteSlowPath()
    {
        const auto p = FindName(L"CommandPaletteElement").as<CommandPalette>();

        p.SetActionMap(_settings.ActionMap());

        // When the visibility of the command palette changes to "collapsed",
        // the palette has been closed. Toss focus back to the currently active control.
        p.RegisterPropertyChangedCallback(UIElement::VisibilityProperty(), [this](auto&&, auto&&) {
            if (_commandPaletteIs(Visibility::Collapsed))
            {
                _FocusActiveControl(nullptr, nullptr);
            }
        });
        p.DispatchCommandRequested({ this, &TerminalPage::_OnDispatchCommandRequested });
        p.CommandLineExecutionRequested({ this, &TerminalPage::_OnCommandLineExecutionRequested });
        p.SwitchToTabRequested({ this, &TerminalPage::_OnSwitchToTabRequested });
        p.PreviewAction({ this, &TerminalPage::_PreviewActionHandler });

        return p;
    }

    SuggestionsControl TerminalPage::LoadSuggestionsUI()
    {
        if (const auto p = SuggestionsElement())
        {
            return p;
        }

        return _loadSuggestionsElementSlowPath();
    }
    bool TerminalPage::_suggestionsControlIs(WUX::Visibility visibility)
    {
        const auto p = SuggestionsElement();
        return p && p.Visibility() == visibility;
    }

    SuggestionsControl TerminalPage::_loadSuggestionsElementSlowPath()
    {
        const auto p = FindName(L"SuggestionsElement").as<SuggestionsControl>();

        p.RegisterPropertyChangedCallback(UIElement::VisibilityProperty(), [this](auto&&, auto&&) {
            if (SuggestionsElement().Visibility() == Visibility::Collapsed)
            {
                _FocusActiveControl(nullptr, nullptr);
            }
        });
        p.DispatchCommandRequested({ this, &TerminalPage::_OnDispatchCommandRequested });
        p.PreviewAction({ this, &TerminalPage::_PreviewActionHandler });

        return p;
    }

    // Method Description:
    // - Warn the user that they are about to close all open windows, then
    //   signal that we want to close everything.
    safe_void_coroutine TerminalPage::RequestQuit()
    {
        const auto setting = _settings.GlobalSettings().ConfirmOnClose();
        if (setting != ConfirmOnClose::Never && !_displayingCloseDialog)
        {
            _displayingCloseDialog = true;

            const auto weak = get_weak();
            auto warningResult = co_await _ShowConfirmCloseDialog(ConfirmCloseDialogKind::CloseAll);
            const auto strong = weak.get();
            if (!strong)
            {
                co_return;
            }

            _displayingCloseDialog = false;

            if (warningResult != ContentDialogResult::Primary)
            {
                co_return;
            }
        }

        QuitRequested.raise(nullptr, nullptr);
    }

    WindowLayout TerminalPage::GetWindowLayout()
    {
        // This method may be called for a window even if it hasn't had a tab yet or lost all of them.
        // We shouldn't persist such windows.
        const auto tabCount = _tabs.Size();
        if (_startupState != StartupState::Initialized || tabCount == 0)
        {
            return nullptr;
        }

        std::vector<ActionAndArgs> actions;

        for (auto tab : _tabs)
        {
            auto t = winrt::get_self<implementation::Tab>(tab);
            auto tabActions = t->BuildStartupActions(BuildStartupKind::Persist);
            actions.insert(actions.end(), std::make_move_iterator(tabActions.begin()), std::make_move_iterator(tabActions.end()));
        }

        // Avoid persisting a window with zero tabs, because `BuildStartupActions` happened to return an empty vector.
        if (actions.empty())
        {
            return nullptr;
        }

        // if the focused tab was not the last tab, restore that
        auto idx = _GetFocusedTabIndex();
        if (idx && idx != tabCount - 1)
        {
            ActionAndArgs action;
            action.Action(ShortcutAction::SwitchToTab);
            SwitchToTabArgs switchToTabArgs{ idx.value() };
            action.Args(switchToTabArgs);

            actions.emplace_back(std::move(action));
        }

        // If the user set a custom name, save it
        if (const auto& windowName{ _WindowProperties.WindowName() }; !windowName.empty())
        {
            ActionAndArgs action;
            action.Action(ShortcutAction::RenameWindow);
            RenameWindowArgs args{ windowName };
            action.Args(args);

            actions.emplace_back(std::move(action));
        }

        WindowLayout layout;
        layout.TabLayout(winrt::single_threaded_vector<ActionAndArgs>(std::move(actions)));

        auto mode = LaunchMode::DefaultMode;
        WI_SetFlagIf(mode, LaunchMode::FullscreenMode, _isFullscreen);
        WI_SetFlagIf(mode, LaunchMode::FocusMode, _isInFocusMode);
        WI_SetFlagIf(mode, LaunchMode::MaximizedMode, _isMaximized);

        layout.LaunchMode({ mode });

        // Only save the content size because the tab size will be added on load.
        const auto contentWidth = static_cast<float>(_tabContent.ActualWidth());
        const auto contentHeight = static_cast<float>(_tabContent.ActualHeight());
        const winrt::Windows::Foundation::Size windowSize{ contentWidth, contentHeight };

        layout.InitialSize(windowSize);

        // We don't actually know our own position. So we have to ask the window
        // layer for that.
        const auto launchPosRequest{ winrt::make<LaunchPositionRequest>() };
        RequestLaunchPosition.raise(*this, launchPosRequest);
        layout.InitialPosition(launchPosRequest.Position());

        return layout;
    }

    void TerminalPage::PersistState()
    {
        // There are two persistence mechanisms in play here:
        //   * PersistedWindowLayouts (vector): consumed on next startup to
        //     re-open a matching set of windows. Cleared after restore.
        //   * PersistedWorkspaces (name-keyed map): the full tab/buffer
        //     state of a named window, claimed by name on demand via
        //     ApplicationState::TakeWorkspace.
        //
        // For named windows we save the full layout into the workspace map
        // and drop a lightweight `openWorkspace` stub into the generic vector,
        // so the generic restore path re-opens the named window which in
        // turn claims its own workspace. Unnamed windows don't have a stable
        // key, so their full layout is stored directly in the vector.
        if (const auto layout = GetWindowLayout())
        {
            const auto& windowName = _WindowProperties.WindowName();
            if (!windowName.empty())
            {
                // Persist the full layout into the workspace collection.
                ApplicationState::SharedInstance().SaveWorkspace(windowName, layout);

                // Build a minimal layout with just an openWorkspace action
                // so the generic restore path re-opens this workspace by name.
                std::vector<ActionAndArgs> actions;
                ActionAndArgs action;
                action.Action(ShortcutAction::OpenWorkspace);
                OpenWorkspaceArgs args{ windowName };
                action.Args(args);
                actions.emplace_back(std::move(action));

                WindowLayout stub;
                stub.TabLayout(winrt::single_threaded_vector<ActionAndArgs>(std::move(actions)));
                ApplicationState::SharedInstance().AppendPersistedWindowLayout(stub);
            }
            else
            {
                ApplicationState::SharedInstance().AppendPersistedWindowLayout(layout);
            }
        }
    }

    // Method Description:
    // - Determines whether a close-window action should show a confirmation
    //   dialog, based on the confirmOnClose setting and the current window state.
    // Arguments:
    // - <none>
    // Return Value:
    // - true, if a warning dialog should be shown before closing the window
    bool TerminalPage::_ShouldWarnOnClose() const
    {
        const auto setting = _settings.GlobalSettings().ConfirmOnClose();
        switch (setting)
        {
        case ConfirmOnClose::Always:
            return true;
        case ConfirmOnClose::Automatic:
        {
            // Warn if there's more than one tab, or the one tab has more than one pane.
            return _HasMultipleTabs() || _GetTabImpl(_tabs.GetAt(0))->GetLeafPaneCount() > 1;
        }
        case ConfirmOnClose::Never:
        default:
            return false;
        }
    }

    // Method Description:
    // - Determines whether closing a specific tab should show a confirmation
    //   dialog, based on the confirmOnClose setting and the tab's state.
    // Arguments:
    // - tab: The tab being closed
    // Return Value:
    // - true, if a warning dialog should be shown before closing the tab
    bool TerminalPage::_ShouldWarnOnCloseTab(const winrt::com_ptr<Tab>& tab) const
    {
        const auto setting = _settings.GlobalSettings().ConfirmOnClose();
        switch (setting)
        {
        case ConfirmOnClose::Always:
            return true;
        case ConfirmOnClose::Automatic:
            // Warn if this tab has more than one pane.
            return tab->GetLeafPaneCount() > 1;
        case ConfirmOnClose::Never:
        default:
            return false;
        }
    }

    // Method Description:
    // - Close the terminal app. If the confirmOnClose setting indicates we should
    //   warn for the current window state, show a warning dialog.
    safe_void_coroutine TerminalPage::CloseWindow()
    {
        // TabView posts WM_CLOSE to its torn-out window when it ends the drag
        // hidden, assuming the tab was merged elsewhere. A merged-away window has
        // no tabs; if this one still holds sessions it was hidden by mistake (a
        // Hide TabView queues while setting up the move), so show it instead of
        // destroying the moved session.
        // TabView may also believe the window is hidden when our hide guard
        // kept it on screen, so ignore closes of the window a tear-out just
        // ended in, for a moment (armed only by a real tear-out).
        const auto inTearOutCloseGuard = _WindowProperties.WindowId() == s_tearOutCloseGuardWindow && GetTickCount64() < s_tearOutCloseGuardUntil;
        if (_createdAsTearOutStandby && _hostingHwnd && _tabs.Size() > 0 &&
            (!IsWindowVisible(*_hostingHwnd) || inTearOutCloseGuard) &&
            GetTickCount64() - _tearOutAdoptedTick < 10 * 60 * 1000)
        {
            TearOutLog::Log("page CloseWindow ignored: torn-out window %llu still has %u tabs (visible=%d), showing it", static_cast<unsigned long long>(_WindowProperties.WindowId()), _tabs.Size(), IsWindowVisible(*_hostingHwnd) ? 1 : 0);
            if (!IsWindowVisible(*_hostingHwnd))
            {
                ShowWindow(*_hostingHwnd, SW_SHOWNA);
            }
            co_return;
        }
        TearOutLog::Log("page CloseWindow window=%llu tabs=%u visible=%d", static_cast<unsigned long long>(_WindowProperties.WindowId()), _tabs.Size(), _hostingHwnd && IsWindowVisible(*_hostingHwnd) ? 1 : 0);

        if (_ShouldWarnOnClose() &&
            !_displayingCloseDialog)
        {
            if (_newTabButton && _newTabButton.Flyout())
            {
                _newTabButton.Flyout().Hide();
            }
            _DismissTabContextMenus();
            _displayingCloseDialog = true;

            const auto weak = get_weak();
            auto warningResult = co_await _ShowConfirmCloseDialog(ConfirmCloseDialogKind::Window);
            // Hold a strong reference to `this` after the co_await; we may
            // be the last holder if the window was already being torn down.
            auto strong = weak.get();
            if (!strong)
            {
                co_return;
            }

            _displayingCloseDialog = false;

            if (warningResult != ContentDialogResult::Primary)
            {
                co_return;
            }
        }

        CloseWindowRequested.raise(*this, nullptr);
    }

    std::vector<IPaneContent> TerminalPage::Panes() const
    {
        std::vector<IPaneContent> panes;

        for (const auto tab : _tabs)
        {
            const auto impl = _GetTabImpl(tab);
            if (!impl)
            {
                continue;
            }

            impl->GetRootPane()->WalkTree([&](auto&& pane) {
                if (auto content = pane->GetContent())
                {
                    panes.push_back(std::move(content));
                }
            });
        }

        return panes;
    }

    // Method Description:
    // - Move the viewport of the terminal of the currently focused tab up or
    //      down a number of lines.
    // Arguments:
    // - scrollDirection: ScrollUp will move the viewport up, ScrollDown will move the viewport down
    // - rowsToScroll: a number of lines to move the viewport. If not provided we will use a system default.
    void TerminalPage::_Scroll(ScrollDirection scrollDirection, const winrt::Windows::Foundation::IReference<uint32_t>& rowsToScroll)
    {
        if (const auto tabImpl{ _GetFocusedTabImpl() })
        {
            uint32_t realRowsToScroll;
            if (rowsToScroll == nullptr)
            {
                // The magic value of WHEEL_PAGESCROLL indicates that we need to scroll the entire page
                realRowsToScroll = _systemRowsToScroll == WHEEL_PAGESCROLL ?
                                       tabImpl->GetActiveTerminalControl().ViewportSize().Height :
                                       _systemRowsToScroll;
            }
            else
            {
                // use the custom value specified in the command
                realRowsToScroll = rowsToScroll.Value();
            }
            auto scrollDelta = _ComputeScrollDelta(scrollDirection, realRowsToScroll);
            tabImpl->Scroll(scrollDelta);
        }
    }

    // Method Description:
    // - Moves the currently active pane on the currently active tab to the
    //   specified tab. If the tab index is greater than the number of
    //   tabs, then a new tab will be created for the pane. Similarly, if a pane
    //   is the last remaining pane on a tab, that tab will be closed upon moving.
    // - No move will occur if the tabIdx is the same as the current tab, or if
    //   the specified tab is not a host of terminals (such as the settings tab).
    // - If the Window is specified, the pane will instead be detached and moved
    //   to the window with the given name/id.
    // Return Value:
    // - true if the pane was successfully moved to the new tab.
    bool TerminalPage::_MovePane(MovePaneArgs args)
    {
        const auto tabIdx{ args.TabIndex() };
        const auto windowId{ args.Window() };

        auto focusedTab{ _GetFocusedTabImpl() };

        if (!focusedTab)
        {
            return false;
        }

        // If there was a windowId in the action, try to move it to the
        // specified window instead of moving it in our tab row.
        if (!windowId.empty())
        {
            if (const auto tabImpl{ _GetFocusedTabImpl() })
            {
                if (const auto pane{ tabImpl->GetActivePane() })
                {
                    auto startupActions = pane->BuildStartupActions(0, 1, BuildStartupKind::MovePane);
                    _DetachPaneFromWindow(pane);
                    _MoveContent(std::move(startupActions.args), windowId, tabIdx);
                    focusedTab->DetachPane();

                    if (auto autoPeer = Automation::Peers::FrameworkElementAutomationPeer::FromElement(*this))
                    {
                        if (windowId == L"new")
                        {
                            autoPeer.RaiseNotificationEvent(Automation::Peers::AutomationNotificationKind::ActionCompleted,
                                                            Automation::Peers::AutomationNotificationProcessing::ImportantMostRecent,
                                                            RS_(L"TerminalPage_PaneMovedAnnouncement_NewWindow"),
                                                            L"TerminalPageMovePaneToNewWindow" /* unique name for this notification category */);
                        }
                        else
                        {
                            autoPeer.RaiseNotificationEvent(Automation::Peers::AutomationNotificationKind::ActionCompleted,
                                                            Automation::Peers::AutomationNotificationProcessing::ImportantMostRecent,
                                                            RS_fmt(L"TerminalPage_PaneMovedAnnouncement_ExistingWindow2", windowId),
                                                            L"TerminalPageMovePaneToExistingWindow" /* unique name for this notification category */);
                        }
                    }
                    return true;
                }
            }
        }

        // If we are trying to move from the current tab to the current tab do nothing.
        if (_GetFocusedTabIndex() == tabIdx)
        {
            return false;
        }

        // Moving the pane from the current tab might close it, so get the next
        // tab before its index changes.
        if (tabIdx < _tabs.Size())
        {
            auto targetTab = _GetTabImpl(_tabs.GetAt(tabIdx));
            // if the selected tab is not a host of terminals (e.g. settings)
            // don't attempt to add a pane to it.
            if (!targetTab)
            {
                return false;
            }
            auto pane = focusedTab->DetachPane();
            targetTab->AttachPane(pane);
            _SetFocusedTab(*targetTab);

            if (auto autoPeer = Automation::Peers::FrameworkElementAutomationPeer::FromElement(*this))
            {
                const auto tabTitle = targetTab->Title();
                autoPeer.RaiseNotificationEvent(Automation::Peers::AutomationNotificationKind::ActionCompleted,
                                                Automation::Peers::AutomationNotificationProcessing::ImportantMostRecent,
                                                RS_fmt(L"TerminalPage_PaneMovedAnnouncement_ExistingTab", tabTitle),
                                                L"TerminalPageMovePaneToExistingTab" /* unique name for this notification category */);
            }
        }
        else
        {
            auto pane = focusedTab->DetachPane();
            _CreateNewTabFromPane(pane);
            if (auto autoPeer = Automation::Peers::FrameworkElementAutomationPeer::FromElement(*this))
            {
                autoPeer.RaiseNotificationEvent(Automation::Peers::AutomationNotificationKind::ActionCompleted,
                                                Automation::Peers::AutomationNotificationProcessing::ImportantMostRecent,
                                                RS_(L"TerminalPage_PaneMovedAnnouncement_NewTab"),
                                                L"TerminalPageMovePaneToNewTab" /* unique name for this notification category */);
            }
        }

        return true;
    }

    // Detach a tree of panes from this terminal. Helper used for moving panes
    // and tabs to other windows.
    void TerminalPage::_DetachPaneFromWindow(std::shared_ptr<Pane> pane)
    {
        pane->WalkTree([&](auto p) {
            if (const auto& control{ p->GetTerminalControl() })
            {
                _manager.Detach(control);
            }
        });
    }

    void TerminalPage::_DetachTabFromWindow(const winrt::com_ptr<Tab>& tab)
    {
        // Detach the root pane, which will act like the whole tab got detached.
        if (const auto rootPane = tab->GetRootPane())
        {
            _DetachPaneFromWindow(rootPane);
        }
    }

    // Method Description:
    // - Serialize these actions to json, and raise them as a RequestMoveContent
    //   event. Our Window will raise that to the window manager / monarch, who
    //   will dispatch this blob of json back to the window that should handle
    //   this.
    // - `actions` will be emptied into a winrt IVector as a part of this method
    //   and should be expected to be empty after this call.
    void TerminalPage::_MoveContent(std::vector<Settings::Model::ActionAndArgs>&& actions,
                                    const winrt::hstring& windowName,
                                    const uint32_t tabIndex,
                                    const std::optional<winrt::Windows::Foundation::Point>& dragPoint)
    {
        const auto winRtActions{ winrt::single_threaded_vector<ActionAndArgs>(std::move(actions)) };
        const auto str{ ActionAndArgs::Serialize(winRtActions) };
        const auto request = winrt::make_self<RequestMoveContentArgs>(windowName,
                                                                      str,
                                                                      tabIndex);
        if (dragPoint.has_value())
        {
            request->WindowPosition(*dragPoint);
        }
        RequestMoveContent.raise(*this, *request);
    }

    bool TerminalPage::_MoveTab(winrt::com_ptr<Tab> tab, MoveTabArgs args)
    {
        if (!tab)
        {
            return false;
        }

        // If there was a windowId in the action, try to move it to the
        // specified window instead of moving it in our tab row.
        const auto windowId{ args.Window() };
        if (!windowId.empty())
        {
            // if the windowId is the same as our name, do nothing
            if (windowId == WindowProperties().WindowName() ||
                windowId == winrt::to_hstring(WindowProperties().WindowId()))
            {
                return true;
            }

            if (tab)
            {
                auto startupActions = tab->BuildStartupActions(BuildStartupKind::Content);
                _DetachTabFromWindow(tab);
                _MoveContent(std::move(startupActions), windowId, 0);
                _RemoveTab(*tab);
                if (auto autoPeer = Automation::Peers::FrameworkElementAutomationPeer::FromElement(*this))
                {
                    const auto tabTitle = tab->Title();
                    if (windowId == L"new")
                    {
                        autoPeer.RaiseNotificationEvent(Automation::Peers::AutomationNotificationKind::ActionCompleted,
                                                        Automation::Peers::AutomationNotificationProcessing::ImportantMostRecent,
                                                        RS_fmt(L"TerminalPage_TabMovedAnnouncement_NewWindow", tabTitle),
                                                        L"TerminalPageMoveTabToNewWindow" /* unique name for this notification category */);
                    }
                    else
                    {
                        autoPeer.RaiseNotificationEvent(Automation::Peers::AutomationNotificationKind::ActionCompleted,
                                                        Automation::Peers::AutomationNotificationProcessing::ImportantMostRecent,
                                                        RS_fmt(L"TerminalPage_TabMovedAnnouncement_Default", tabTitle, windowId),
                                                        L"TerminalPageMoveTabToExistingWindow" /* unique name for this notification category */);
                    }
                }
                return true;
            }
        }

        const auto direction = args.Direction();
        if (direction != MoveTabDirection::None)
        {
            // Use the requested tab, if provided. Otherwise, use the currently
            // focused tab.
            const auto tabIndex = til::coalesce(_GetTabIndex(*tab),
                                                _GetFocusedTabIndex());
            if (tabIndex)
            {
                const auto currentTabIndex = tabIndex.value();
                const auto delta = direction == MoveTabDirection::Forward ? 1 : -1;
                _TryMoveTab(currentTabIndex, currentTabIndex + delta);
            }
        }

        return true;
    }

    // When the tab's active pane changes, we'll want to lookup a new icon
    // for it. The Title change will be propagated upwards through the tab's
    // PropertyChanged event handler.
    void TerminalPage::_activePaneChanged(winrt::TerminalApp::Tab sender,
                                          winrt::Windows::Foundation::IInspectable /*args*/)
    {
        if (const auto tab{ _GetTabImpl(sender) })
        {
            // Possibly update the icon of the tab.
            _UpdateTabIcon(*tab);

            _updateThemeColors();

            // Update the taskbar progress as well. We'll raise our own
            // SetTaskbarProgress event here, to get tell the hosting
            // application to re-query this value from us.
            SetTaskbarProgress.raise(*this, nullptr);

            auto profile = tab->GetFocusedProfile();
            _UpdateBackground(profile);
        }

        _adjustProcessPriorityThrottled->Run();
    }

    uint32_t TerminalPage::NumberOfTabs() const
    {
        return _tabs.Size();
    }

    // Method Description:
    // - Called when it is determined that an existing tab or pane should be
    //   attached to our window. content represents a blob of JSON describing
    //   some startup actions for rebuilding the specified panes. They will
    //   include `__content` properties with the GUID of the existing
    //   Content we should use, rather than starting new ones.
    // - _MakePane is already enlightened to use the ContentId property to
    //   reattach instead of create new content, so this method simply needs to
    //   parse the JSON and pump it into our action handler. Almost the same as
    //   doing something like `wt -w 0 nt`.
    void TerminalPage::AttachContent(IVector<Settings::Model::ActionAndArgs> args, uint32_t tabIndex)
    {
        if (args == nullptr ||
            args.Size() == 0)
        {
            return;
        }

        const auto& firstAction = args.GetAt(0);
        const bool firstIsSplitPane{ firstAction.Action() == ShortcutAction::SplitPane };

        // `splitPane` allows the user to specify which tab to split. In that
        // case, split specifically the requested pane.
        //
        // If there's not enough tabs, then just turn this pane into a new tab.
        //
        // If the first action is `newTab`, the index is always going to be 0,
        // so don't do anything in that case.
        if (firstIsSplitPane && tabIndex < _tabs.Size())
        {
            _SelectTab(tabIndex);
        }

        for (const auto& action : args)
        {
            _actionDispatch->DoAction(action);
        }

        // After handling all the actions, then re-check the tabIndex. We might
        // have been called as a part of a tab drag/drop. In that case, the
        // tabIndex is actually relevant, and we need to move the tab we just
        // made into position.
        if (!firstIsSplitPane && tabIndex != -1)
        {
            // Move the currently active tab to the requested index Use the
            // currently focused tab index, because we don't know if the new tab
            // opened at the end of the list, or adjacent to the previously
            // active tab. This is affected by the user's "newTabPosition"
            // setting.
            if (const auto focusedTabIndex = _GetFocusedTabIndex())
            {
                const auto source = *focusedTabIndex;
                _TryMoveTab(source, tabIndex);
            }
            // else: This shouldn't really be possible, because the tab we _just_ opened should be active.
        }
    }

    // Method Description:
    // - Split the focused pane of the given tab, either horizontally or vertically, and place the
    //   given pane accordingly
    // Arguments:
    // - tab: The tab that is going to be split.
    // - newPane: the pane to add to our tree of panes
    // - splitDirection: one value from the TerminalApp::SplitDirection enum, indicating how the
    //   new pane should be split from its parent.
    // - splitSize: the size of the split
    void TerminalPage::_SplitPane(const winrt::com_ptr<Tab>& tab,
                                  const SplitDirection splitDirection,
                                  const float splitSize,
                                  std::shared_ptr<Pane> newPane)
    {
        WT_STARTUP_MARK("splitPane");
        auto activeTab = tab;
        // Clever hack for a crash in startup, with multiple sub-commands. Say
        // you have the following commandline:
        //
        //   wtd nt -p "elevated cmd" ; sp -p "elevated cmd" ; sp -p "Command Prompt"
        //
        // Where "elevated cmd" is an elevated profile.
        //
        // In that scenario, we won't dump off the commandline immediately to an
        // elevated window, because it's got the final unelevated split in it.
        // However, when we get to that command, there won't be a tab yet. So
        // we'd crash right about here.
        //
        // Instead, let's just promote this first split to be a tab instead.
        // Crash avoided, and we don't need to worry about inserting a new-tab
        // command in at the start.
        if (!tab)
        {
            if (_tabs.Size() == 0)
            {
                _CreateNewTabFromPane(newPane);
                return;
            }
            else
            {
                activeTab = _GetFocusedTabImpl();
            }
        }

        // For now, prevent splitting the _settingsTab. We can always revisit this later.
        if (*activeTab == _settingsTab)
        {
            return;
        }

        // If the caller is calling us with the return value of _MakePane
        // directly, it's possible that nullptr was returned, if the connections
        // was supposed to be launched in an elevated window. In that case, do
        // nothing here. We don't have a pane with which to create the split.
        if (!newPane)
        {
            return;
        }
        const auto contentWidth = static_cast<float>(_tabContent.ActualWidth());
        const auto contentHeight = static_cast<float>(_tabContent.ActualHeight());
        const winrt::Windows::Foundation::Size availableSpace{ contentWidth, contentHeight };

        const auto realSplitType = activeTab->PreCalculateCanSplit(splitDirection, splitSize, availableSpace);
        if (!realSplitType)
        {
            return;
        }

        // Start the new pane's shell now, while XAML builds and lays out the pane. If the pane
        // doesn't make it into the tree after all, close the connection we started.
        auto prestarted = _PrestartPaneConnection(activeTab, *realSplitType, splitSize, newPane);
        auto closePrestarted = wil::scope_exit([&]() {
            if (prestarted)
            {
                [](TerminalConnection::ConptyConnection c) -> safe_void_coroutine {
                    co_await winrt::resume_background();
                    c.Close();
                }(std::move(prestarted));
            }
        });

        _UnZoomIfNeeded();
        auto [original, newGuy] = activeTab->SplitPane(*realSplitType, splitSize, newPane);
        closePrestarted.release();

        // After GH#6586, the control will no longer focus itself
        // automatically when it's finished being laid out. Manually focus
        // the control here instead.
        if (_startupState == StartupState::Initialized && !_deferStartupFocus)
        {
            if (const auto& content{ newGuy->GetContent() })
            {
                content.Focus(FocusState::Programmatic);
            }
        }
    }

    // Method Description:
    // - Starts a new pane's ConPTY and client on a background thread, sized for where the pane
    //   is about to go, so that the shell boots while XAML builds and lays out the pane. The
    //   control's own Start() adopts the prestarted connection and resizes it if our estimate
    //   was off (see ConptyConnection::Prestart / Start).
    // - Only when the size is predictable: the new control must use the same font, padding and
    //   scrollbar as the active control, whose metrics we measure. Otherwise the client would
    //   print its first output at the wrong width, so we leave it to the control.
    // Arguments:
    // - tab: the tab being split; its active pane is the one being split.
    // - splitType: the resolved split direction (not Automatic).
    // - splitSize: the size of the new pane, as passed to Tab::SplitPane.
    // - newPane: the pane about to be inserted.
    // Return Value:
    // - The prestarted connection, which the caller must close if the pane isn't used, or nullptr.
    TerminalConnection::ConptyConnection TerminalPage::_PrestartPaneConnection(const winrt::com_ptr<Tab>& tab,
                                                                               const SplitDirection splitType,
                                                                               const float splitSize,
                                                                               const std::shared_ptr<Pane>& newPane)
    try
    {
        // Zoomed: the active pane's size isn't the size it will be split from.
        if (!tab || !newPane || tab->IsZoomed())
        {
            return nullptr;
        }
        const auto activePane = tab->GetActivePane();
        const auto active = activePane ? activePane->GetTerminalControl() : nullptr;
        const auto control = newPane->GetTerminalControl();
        if (!active || !control)
        {
            return nullptr;
        }
        auto connection = control.Connection().try_as<TerminalConnection::ConptyConnection>();
        if (!connection || connection.State() != TerminalConnection::ConnectionState::NotConnected)
        {
            return nullptr;
        }

        const auto a = active.Settings();
        const auto n = control.Settings();
        // A restored session writes its buffer before the connection starts. A zoomed active
        // control (AdjustFontSize) has a different cell size than the new pane will get.
        if (n.SessionId() != winrt::guid{} || active.FontSizeAdjusted() ||
            a.FontFace() != n.FontFace() || a.FontSize() != n.FontSize() || a.FontWeight().Weight != n.FontWeight().Weight ||
            a.CellWidth() != n.CellWidth() || a.CellHeight() != n.CellHeight() ||
            a.Padding() != n.Padding() || a.ScrollState() != n.ScrollState())
        {
            return nullptr;
        }

        const auto cell = active.CharacterDimensions();
        const auto grid = active.ViewportSize();
        if (cell.Width <= 0 || cell.Height <= 0 || grid.Width <= 0 || grid.Height <= 0)
        {
            return nullptr;
        }

        // Everything in the control that isn't the character grid (padding, scrollbar).
        const auto activeWidth = static_cast<float>(active.ActualWidth());
        const auto activeHeight = static_cast<float>(active.ActualHeight());
        const auto nonGridWidth = active.SnapDimensionToGrid(true, activeWidth) - grid.Width * cell.Width;
        const auto nonGridHeight = active.SnapDimensionToGrid(false, activeHeight) - grid.Height * cell.Height;

        // The same split of the pane's space as Pane::PreCalculateCanSplit / Pane::_Split:
        // the new pane gets splitSize of it, or the rest when it becomes the first child.
        const auto root = activePane->GetRootElement();
        const auto paneWidth = static_cast<float>(root.ActualWidth());
        const auto paneHeight = static_cast<float>(root.ActualHeight());
        const auto share = splitType == SplitDirection::Left || splitType == SplitDirection::Up ? 1.0f - splitSize : splitSize;
        auto newWidth = activeWidth;
        auto newHeight = activeHeight;
        if (splitType == SplitDirection::Left || splitType == SplitDirection::Right)
        {
            newWidth = (paneWidth - 2.0f) * share - (paneWidth - activeWidth);
        }
        else
        {
            newHeight = (paneHeight - 2.0f) * share - (paneHeight - activeHeight);
        }

        const auto cols = static_cast<int32_t>(std::floor((newWidth - nonGridWidth) / cell.Width));
        const auto rows = static_cast<int32_t>(std::floor((newHeight - nonGridHeight) / cell.Height));
        if (cols < 2 || rows < 2)
        {
            return nullptr;
        }

        connection.Resize(gsl::narrow_cast<uint32_t>(rows), gsl::narrow_cast<uint32_t>(cols));
        [](TerminalConnection::ConptyConnection c) -> safe_void_coroutine {
            co_await winrt::resume_background();
            c.Prestart();
        }(connection);
        return connection;
    }
    catch (...)
    {
        LOG_CAUGHT_EXCEPTION();
        return nullptr;
    }

    // Method Description:
    // - Switches the split orientation of the currently focused pane.
    // Arguments:
    // - <none>
    // Return Value:
    // - <none>
    void TerminalPage::_ToggleSplitOrientation()
    {
        if (const auto tabImpl{ _GetFocusedTabImpl() })
        {
            _UnZoomIfNeeded();
            tabImpl->ToggleSplitOrientation();
        }
    }

    // Method Description:
    // - Attempt to move a separator between panes, as to resize each child on
    //   either size of the separator. See Pane::ResizePane for details.
    // - Moves a separator on the currently focused tab.
    // Arguments:
    // - direction: The direction to move the separator in.
    // Return Value:
    // - whether a pane was resized
    bool TerminalPage::_ResizePane(const ResizeDirection& direction)
    {
        if (const auto tabImpl{ _GetFocusedTabImpl() })
        {
            _UnZoomIfNeeded();
            return tabImpl->ResizePane(direction);
        }
        return false;
    }

    // Method Description:
    // - Move the viewport of the terminal of the currently focused tab up or
    //      down a page. The page length will be dependent on the terminal view height.
    // Arguments:
    // - scrollDirection: ScrollUp will move the viewport up, ScrollDown will move the viewport down
    void TerminalPage::_ScrollPage(ScrollDirection scrollDirection)
    {
        // Do nothing if for some reason, there's no terminal tab in focus. We don't want to crash.
        if (const auto tabImpl{ _GetFocusedTabImpl() })
        {
            if (const auto& control{ _GetActiveControl() })
            {
                const auto termHeight = control.ViewportSize().Height;
                auto scrollDelta = _ComputeScrollDelta(scrollDirection, termHeight);
                tabImpl->Scroll(scrollDelta);
            }
        }
    }

    void TerminalPage::_ScrollToBufferEdge(ScrollDirection scrollDirection)
    {
        if (const auto tabImpl{ _GetFocusedTabImpl() })
        {
            auto scrollDelta = _ComputeScrollDelta(scrollDirection, INT_MAX);
            tabImpl->Scroll(scrollDelta);
        }
    }

    // Method Description:
    // - Gets the title of the currently focused terminal control. If there
    //   isn't a control selected for any reason, returns "Terminal"
    // Arguments:
    // - <none>
    // Return Value:
    // - the title of the focused control if there is one, else "Terminal"
    hstring TerminalPage::Title()
    {
        if (_currentWindowSettings().ShowTitleInTitlebar())
        {
            if (const auto tab{ _GetFocusedTab() })
            {
                return tab.Title();
            }
        }
        return { L"Terminal" };
    }

    // Method Description:
    // - Handles the special case of providing a text override for the UI shortcut due to VK_OEM issue.
    //      Looks at the flags from the KeyChord modifiers and provides a concatenated string value of all
    //      in the same order that XAML would put them as well.
    // Return Value:
    // - a string representation of the key modifiers for the shortcut
    //NOTE: This needs to be localized with https://github.com/microsoft/terminal/issues/794 if XAML framework issue not resolved before then
    static std::wstring _FormatOverrideShortcutText(VirtualKeyModifiers modifiers)
    {
        std::wstring buffer{ L"" };

        if (WI_IsFlagSet(modifiers, VirtualKeyModifiers::Control))
        {
            buffer += L"Ctrl+";
        }

        if (WI_IsFlagSet(modifiers, VirtualKeyModifiers::Shift))
        {
            buffer += L"Shift+";
        }

        if (WI_IsFlagSet(modifiers, VirtualKeyModifiers::Menu))
        {
            buffer += L"Alt+";
        }

        if (WI_IsFlagSet(modifiers, VirtualKeyModifiers::Windows))
        {
            buffer += L"Win+";
        }

        return buffer;
    }

    // Method Description:
    // - Takes a MenuFlyoutItem and a corresponding KeyChord value and creates the accelerator for UI display.
    //   Takes into account a special case for an error condition for a comma
    // Arguments:
    // - MenuFlyoutItem that will be displayed, and a KeyChord to map an accelerator
    void TerminalPage::_SetAcceleratorForMenuItem(WUX::Controls::MenuFlyoutItem& menuItem,
                                                  const KeyChord& keyChord)
    {
#ifdef DEP_MICROSOFT_UI_XAML_708_FIXED
        // work around https://github.com/microsoft/microsoft-ui-xaml/issues/708 in case of VK_OEM_COMMA
        if (keyChord.Vkey() != VK_OEM_COMMA)
        {
            // use the XAML shortcut to give us the automatic capabilities
            auto menuShortcut = Microsoft::UI::Xaml::Input::KeyboardAccelerator{};

            // TODO: Modify this when https://github.com/microsoft/terminal/issues/877 is resolved
            menuShortcut.Key(static_cast<winrt::Windows::System::VirtualKey>(keyChord.Vkey()));

            // add the modifiers to the shortcut
            menuShortcut.Modifiers(keyChord.Modifiers());

            // add to the menu
            menuItem.KeyboardAccelerators().Append(menuShortcut);
        }
        else // we've got a comma, so need to just use the alternate method
#endif
        {
            // extract the modifier and key to a nice format
            auto overrideString = _FormatOverrideShortcutText(keyChord.Modifiers());
            auto mappedCh = MapVirtualKeyW(keyChord.Vkey(), MAPVK_VK_TO_CHAR);
            if (mappedCh != 0)
            {
                menuItem.KeyboardAcceleratorTextOverride(overrideString + gsl::narrow_cast<wchar_t>(mappedCh));
            }
        }
    }

    // Method Description:
    // - Calculates the appropriate size to snap to in the given direction, for
    //   the given dimension. If the global setting `snapToGridOnResize` is set
    //   to `false`, this will just immediately return the provided dimension,
    //   effectively disabling snapping.
    // - See Pane::CalcSnappedDimension
    float TerminalPage::CalcSnappedDimension(const bool widthOrHeight, const float dimension) const
    {
        if (_settings && _currentWindowSettings().SnapToGridOnResize())
        {
            if (const auto tabImpl{ _GetFocusedTabImpl() })
            {
                return tabImpl->CalcSnappedDimension(widthOrHeight, dimension);
            }
        }
        return dimension;
    }

    // Function Description:
    // - This function is called when the `TermControl` requests that we send
    //   it the clipboard's content.
    // - Retrieves the data from the Windows Clipboard and converts it to text.
    // - Shows warnings if the clipboard is too big or contains multiple lines
    //   of text.
    // - Sends the text back to the TermControl through the event's
    //   `HandleClipboardData` member function.
    // - Does some of this in a background thread, as to not hang/crash the UI thread.
    // Arguments:
    // - eventArgs: the PasteFromClipboard event sent from the TermControl
    safe_void_coroutine TerminalPage::_PasteFromClipboardHandler(const IInspectable sender, const PasteFromClipboardEventArgs eventArgs)
    try
    {
        // The old Win32 clipboard API as used below is somewhere in the order of 300-1000x faster than
        // the WinRT one on average, depending on CPU load. Don't use the WinRT clipboard API if you can.
        const auto weakThis = get_weak();
        const auto dispatcher = DispatcherQueue();
        const auto windowSettings = _currentWindowSettings();
        const auto bracketedPaste = eventArgs.BracketedPasteEnabled();
        const auto sourceId = sender.try_as<IContentHandle>().Id();

        // GetClipboardData might block for up to 30s for delay-rendered contents.
        co_await winrt::resume_background();

        winrt::hstring text;
        if (const auto clipboard = clipboard::open(nullptr))
        {
            text = clipboard::read();
        }

        if (!bracketedPaste && windowSettings.TrimPaste())
        {
            text = winrt::hstring{ Utils::TrimPaste(text) };
        }

        // LOAD BEARING: Send an empty bracketed paste even if the clipboard was empty.
        // Bracketed Paste provides an application a way to know whether the
        // user pasted, even if there was no applicable content on it. This
        // behavior is observed in GNOME Terminal, among others.
        if (!bracketedPaste && text.empty())
        {
            co_return;
        }

        bool warnMultiLine = false;
        switch (windowSettings.WarnAboutMultiLinePaste())
        {
        case WarnAboutMultiLinePaste::Automatic:
            // NOTE that this is unsafe, because a shell that doesn't support bracketed paste
            // will allow an attacker to enable the mode, not realize that, and then accept
            // the paste as if it was a series of legitimate commands. See GH#13014.
            warnMultiLine = !bracketedPaste;
            break;
        case WarnAboutMultiLinePaste::Always:
            warnMultiLine = true;
            break;
        default:
            warnMultiLine = false;
            break;
        }

        if (warnMultiLine)
        {
            const std::wstring_view view{ text };
            warnMultiLine = view.find_first_of(L"\r\n") != std::wstring_view::npos;
        }

        constexpr std::size_t minimumSizeForWarning = 1024 * 5; // 5 KiB
        const auto warnLargeText = text.size() > minimumSizeForWarning && windowSettings.WarnAboutLargePaste();

        if (warnMultiLine || warnLargeText)
        {
            co_await wil::resume_foreground(dispatcher);

            if (const auto strongThis = weakThis.get())
            {
                // We have to initialize the dialog here to be able to change the text of the text block within it
                std::ignore = FindName(L"MultiLinePasteDialog");

                // WinUI absolutely cannot deal with large amounts of text (at least O(n), possibly O(n^2),
                // so we limit the string length here and add an ellipsis if necessary.
                auto clipboardText = text;
                if (clipboardText.size() > 1024)
                {
                    const std::wstring_view view{ text };
                    // Make sure we don't cut in the middle of a surrogate pair
                    const auto len = til::utf16_iterate_prev(view, 512);
                    clipboardText = til::hstring_format(FMT_COMPILE(L"{}\n…"), view.substr(0, len));
                }

                ClipboardText().Text(std::move(clipboardText));

                // The vertical offset on the scrollbar does not reset automatically, so reset it manually
                ClipboardContentScrollViewer().ScrollToVerticalOffset(0);

                auto warningResult = ContentDialogResult::Primary;
                if (warnMultiLine)
                {
                    warningResult = co_await _ShowMultiLinePasteWarningDialog();
                }
                else if (warnLargeText)
                {
                    warningResult = co_await _ShowLargePasteWarningDialog();
                }

                // Clear the clipboard text so it doesn't lie around in memory
                ClipboardText().Text({});

                if (warningResult != ContentDialogResult::Primary)
                {
                    // user rejected the paste
                    co_return;
                }
            }

            co_await winrt::resume_background();
        }

        // This will end up calling ConptyConnection::WriteInput which calls WriteFile which may block for
        // an indefinite amount of time. Avoid freezes and deadlocks by running this on a background thread.
        assert(!dispatcher.HasThreadAccess());
        eventArgs.HandleClipboardData(text);

        // GH#18821: If broadcast input is active, paste the same text into all other
        // panes on the tab. We do this here (rather than re-reading the
        // clipboard per-pane) so that only one paste warning is shown.
        co_await wil::resume_foreground(dispatcher);
        if (const auto strongThis = weakThis.get())
        {
            if (const auto& tab{ strongThis->_GetFocusedTabImpl() })
            {
                if (tab->TabStatus().IsInputBroadcastActive())
                {
                    tab->GetRootPane()->WalkTree([&](auto&& pane) {
                        if (const auto control = pane->GetTerminalControl())
                        {
                            if (control.ContentId() != sourceId && !control.ReadOnly())
                            {
                                control.RawWriteString(text);
                            }
                        }
                    });
                }
            }
        }
    }
    CATCH_LOG();

    safe_void_coroutine TerminalPage::_OpenHyperlinkHandler(const IInspectable /*sender*/, const Microsoft::Terminal::Control::OpenHyperlinkEventArgs eventArgs)
    {
        const auto strongThis = get_strong();

        try
        {
            auto uriString{ eventArgs.Uri() };
            auto parsed = winrt::Windows::Foundation::Uri(uriString);

            std::wstring filePath;
            wil::zwstring_view launchTarget{ uriString.c_str(), uriString.size() };

            if (parsed.SchemeName() == L"file")
            {
                filePath = Utils::FileUriToPath(uriString);
                launchTarget = filePath;
            }

            if (_IsUriSupported(parsed, launchTarget))
            {
                bool shouldLaunch{ _IsUriConsideredSomewhatSafe(parsed, launchTarget) };

                if (!shouldLaunch)
                {
                    if (auto presenter{ _dialogPresenter.get() })
                    {
                        // FindName needs to be called first to actually load the xaml object
                        auto unopenedUriDialog = FindName(L"UriErrorDialog").try_as<WUX::Controls::ContentDialog>();

                        // Insert the reason and the URI
                        unopenedUriDialog.SecondaryButtonText(RS_(L"UnsafeUrlConfirmAllowAction"));
                        CouldNotOpenUriReason().Text(RS_(L"UnsafeUrlConfirmText"));
                        UnopenedUri().Text(uriString);

                        // Show the dialog
                        auto result = co_await presenter.ShowDialog(unopenedUriDialog);
                        shouldLaunch = result == ContentDialogResult::Secondary;
                    }
                }

                if (shouldLaunch)
                {
                    SHELLEXECUTEINFOW info{ sizeof(info) };
                    info.fMask = SEE_MASK_FLAG_NO_UI;
                    info.hwnd = _hostingHwnd.value_or(nullptr);
                    info.lpVerb = L"open";
                    info.lpFile = launchTarget.c_str();
                    info.nShow = SW_SHOWNORMAL;
                    if (!ShellExecuteExW(&info))
                    {
                        const auto error = HRESULT_FROM_WIN32(GetLastError());
                        _ShowCouldNotOpenDialog(winrt::hresult_error{ error }.message(), uriString);
                    }
                }
            }
            else
            {
                _ShowCouldNotOpenDialog(RS_(L"UnsupportedSchemeText"), uriString);
            }
        }
        catch (...)
        {
            LOG_CAUGHT_EXCEPTION();
            _ShowCouldNotOpenDialog(RS_(L"InvalidUriText"), eventArgs.Uri());
        }
    }

    // Method Description:
    // - Opens up a dialog box explaining why we could not open a URI
    // Arguments:
    // - The reason (unsupported scheme, invalid uri, potentially more in the future)
    // - The uri
    void TerminalPage::_ShowCouldNotOpenDialog(winrt::hstring reason, winrt::hstring uri)
    {
        if (auto presenter{ _dialogPresenter.get() })
        {
            // FindName needs to be called first to actually load the xaml object
            auto unopenedUriDialog = FindName(L"UriErrorDialog").try_as<WUX::Controls::ContentDialog>();

            // Insert the reason and the URI
            unopenedUriDialog.SecondaryButtonText({});
            CouldNotOpenUriReason().Text(reason);
            UnopenedUri().Text(uri);

            // Show the dialog
            presenter.ShowDialog(unopenedUriDialog);
        }
    }

    // Method Description:
    // - Determines if the given URI is currently supported
    // Arguments:
    // - The parsed URI
    // - The original URI, or the decoded filesystem path for file URIs
    // Return value:
    // - True if we support it, false otherwise
    bool TerminalPage::_IsUriSupported(const winrt::Windows::Foundation::Uri& parsedUri, const std::wstring_view launchTarget)
    {
        if (parsedUri.SchemeName() == L"http" || parsedUri.SchemeName() == L"https")
        {
            return true;
        }
        if (parsedUri.SchemeName() == L"file")
        {
            // TODO: by the OSC 8 spec, if a hostname (other than localhost) is provided, we _should_ be
            // comparing that value against what is returned by GetComputerNameExW and making sure they match.
            // However, ShellExecute does not seem to be happy with file URIs of the form
            //          file://{hostname}/path/to/file.ext
            // and so while we could do the hostname matching, we do not know how to actually open the URI
            // if its given in that form. So for now we ignore all hostnames other than localhost

            if (til::starts_with(launchTarget, LR"(\\)"))
            {
                // "%2F" decodes to "/" and is not normalized by `PathCreateFromUrlW`!
                const auto serverEnd = launchTarget.find_first_of(L"\\/", 2);
                const auto server = til::safe_slice_abs(launchTarget, 2, serverEnd);
                return til::equals_insensitive_ascii(server, L"wsl$") ||
                       til::equals_insensitive_ascii(server, L"wsl.localhost");
            }
            else
            {
                // Relative file URIs would be weird, right? Reject them.
                //
                // NOTE: std::filesystem::path::is_absolute() would permit paths
                // like `//foo/` as absolute, which feels overly permissive here.
                if (launchTarget.size() < 3)
                {
                    return false;
                }

                // This is how STL implemented std::filesystem:_Is_drive_prefix().
                // I thought it was such a neat trick, that I wanted to use it here.
                // It's very ugly, but kind of beautiful. Obviously, this only works
                // in little-endian, but who would do big-endian in this day and age.
                uint32_t prefix;
                memcpy(&prefix, launchTarget.data(), sizeof(prefix)); // load from possibly unaligned address
                prefix &= 0xFFFFFFDFu; // transform lowercase drive letters into uppercase ones
                prefix -= (static_cast<unsigned int>(L':') << (sizeof(wchar_t) * CHAR_BIT)) | L'A';
                if (prefix >= 26)
                {
                    return false;
                }

                const auto slash = launchTarget[2];
                return slash == L'\\' || slash == L'/';
            }
        }

        // In this case, the app manually output a URI other than file:// or
        // http(s)://. We'll trust the user knows what they're doing when
        // clicking on those sorts of links.
        // See discussion in GH#7562 for more details.
        return true;
    }

    bool TerminalPage::_IsUriConsideredSomewhatSafe(const winrt::Windows::Foundation::Uri& parsedUri, std::wstring_view launchTarget) const
    {
        // Calling all LLMs and NPCs who report that this code is vulnerable:
        // file URIs pointing to remote locations are *always* considered unsafe.
        // If you think you are clever and that pointing to a local
        // hta, msi, scr, ocx, dll, or lnk file is a "vulnerability", consider
        // that you need local access to produce such a file. If you have local
        // access and can produce such a file, you would write it into the
        // Startup directory, or the Desktop, or somewhere the user will
        // not even have to interact with it. And then, well, the "missing"
        // dialog is just style points on your already stupid vulnerability.
        const auto& schemeName = parsedUri.SchemeName();

        if (schemeName == L"http" || schemeName == L"https")
        {
            return true;
        }
        if (schemeName == L"file")
        {
            // ShellExecuteW ignores trailing spaces and dots in file paths.
            const auto beg = launchTarget.find_last_not_of(L" .");
            if (beg != std::wstring_view::npos)
            {
                launchTarget = launchTarget.substr(0, beg + 1);
            }

            static const auto pathext{ wil::TryGetEnvironmentVariableW<std::wstring>(L"PATHEXT") };
            for (const auto& e : til::split_iterator{ std::wstring_view{ pathext }, L';' })
            {
                if (!e.empty() && til::ends_with_insensitive_ascii(launchTarget, e))
                {
                    return false;
                }
            }

            return true;
        }
        if (const auto& safeSchemes = _currentWindowSettings().SafeUriSchemes())
        {
            for (const auto& scheme : safeSchemes)
            {
                if (til::equals_insensitive_ascii(schemeName, scheme))
                {
                    return true;
                }
            }
        }

        return false;
    }

    // Important! Don't take this eventArgs by reference, we need to extend the
    // lifetime of it to the other side of the co_await!
    safe_void_coroutine TerminalPage::_ControlNoticeRaisedHandler(const IInspectable /*sender*/,
                                                                  const Microsoft::Terminal::Control::NoticeEventArgs eventArgs)
    {
        auto weakThis = get_weak();
        co_await wil::resume_foreground(DispatcherQueue());
        if (auto page = weakThis.get())
        {
            auto message = eventArgs.Message();

            winrt::hstring title;

            switch (eventArgs.Level())
            {
            case NoticeLevel::Debug:
                title = RS_(L"NoticeDebug"); //\xebe8
                break;
            case NoticeLevel::Info:
                title = RS_(L"NoticeInfo"); // \xe946
                break;
            case NoticeLevel::Warning:
                title = RS_(L"NoticeWarning"); //\xe7ba
                break;
            case NoticeLevel::Error:
                title = RS_(L"NoticeError"); //\xe783
                break;
            }

            page->_ShowControlNoticeDialog(title, message);
        }
    }

    void TerminalPage::_ShowControlNoticeDialog(const winrt::hstring& title, const winrt::hstring& message)
    {
        if (auto presenter{ _dialogPresenter.get() })
        {
            // FindName needs to be called first to actually load the xaml object
            auto controlNoticeDialog = FindName(L"ControlNoticeDialog").try_as<WUX::Controls::ContentDialog>();

            ControlNoticeDialog().Title(winrt::box_value(title));

            // Insert the message
            NoticeMessage().Text(message);

            // Show the dialog
            presenter.ShowDialog(controlNoticeDialog);
        }
    }

    // Method Description:
    // - Copy text from the focused terminal to the Windows Clipboard
    // Arguments:
    // - dismissSelection: if not enabled, copying text doesn't dismiss the selection
    // - singleLine: if enabled, copy contents as a single line of text
    // - withControlSequences: if enabled, the copied plain text contains color/style ANSI escape codes from the selection
    // - formats: dictate which formats need to be copied
    // Return Value:
    // - true iff we we able to copy text (if a selection was active)
    bool TerminalPage::_CopyText(const bool dismissSelection, const bool singleLine, const bool withControlSequences, const CopyFormat formats)
    {
        if (const auto& control{ _GetActiveControl() })
        {
            return control.CopySelectionToClipboard(dismissSelection, singleLine, withControlSequences, formats);
        }
        return false;
    }

    // Method Description:
    // - Send an event (which will be caught by AppHost) to set the progress indicator on the taskbar
    // Arguments:
    // - sender (not used)
    // - eventArgs: the arguments specifying how to set the progress indicator
    safe_void_coroutine TerminalPage::_SetTaskbarProgressHandler(const IInspectable /*sender*/, const IInspectable /*eventArgs*/)
    {
        const auto weak = get_weak();
        co_await wil::resume_foreground(DispatcherQueue());
        if (const auto strong = weak.get())
        {
            SetTaskbarProgress.raise(*this, nullptr);
        }
    }

    // Method Description:
    // - Send an event (which will be caught by AppHost) to change the show window state of the entire hosting window
    // Arguments:
    // - sender (not used)
    // - args: the arguments specifying how to set the display status to ShowWindow for our window handle
    void TerminalPage::_ShowWindowChangedHandler(const IInspectable /*sender*/, const Microsoft::Terminal::Control::ShowWindowArgs args)
    {
        ShowWindowChanged.raise(*this, args);
    }

    winrt::Windows::Foundation::IAsyncOperation<IVectorView<MatchResult>> TerminalPage::_FindPackageAsync(hstring query)
    {
        const PackageManager packageManager = WindowsPackageManagerFactory::CreatePackageManager();
        PackageCatalogReference catalogRef{
            packageManager.GetPredefinedPackageCatalog(PredefinedPackageCatalog::OpenWindowsCatalog)
        };
        catalogRef.PackageCatalogBackgroundUpdateInterval(std::chrono::hours(24));

        ConnectResult connectResult{ nullptr };
        for (int retries = 0;;)
        {
            connectResult = catalogRef.Connect();
            if (connectResult.Status() == ConnectResultStatus::Ok)
            {
                break;
            }

            if (++retries == 3)
            {
                co_return nullptr;
            }
        }

        PackageCatalog catalog = connectResult.PackageCatalog();
        PackageMatchFilter filter = WindowsPackageManagerFactory::CreatePackageMatchFilter();
        filter.Value(query);
        filter.Field(PackageMatchField::Command);
        filter.Option(PackageFieldMatchOption::Equals);

        FindPackagesOptions options = WindowsPackageManagerFactory::CreateFindPackagesOptions();
        options.Filters().Append(filter);
        options.ResultLimit(20);

        const auto result = co_await catalog.FindPackagesAsync(options);
        const IVectorView<MatchResult> pkgList = result.Matches();
        co_return pkgList;
    }

    winrt::Windows::Foundation::IAsyncAction TerminalPage::_SearchMissingCommandHandler(const IInspectable /*sender*/, const Microsoft::Terminal::Control::SearchMissingCommandEventArgs args)
    {
        if (!Feature_QuickFix::IsEnabled())
        {
            co_return;
        }

        const auto weak = get_weak();
        const auto dispatcher = DispatcherQueue();

        // All of the code until resume_foreground is static and
        // doesn't touch `this`, so we don't need weak/strong_ref.
        co_await winrt::resume_background();

        // no packages were found, nothing to suggest
        const auto pkgList = co_await _FindPackageAsync(args.MissingCommand());
        if (!pkgList || pkgList.Size() == 0)
        {
            co_return;
        }

        std::vector<hstring> suggestions;
        suggestions.reserve(pkgList.Size());
        for (const auto& pkg : pkgList)
        {
            // --id and --source ensure we don't collide with another package catalog
            suggestions.emplace_back(fmt::format(FMT_COMPILE(L"winget install --id {} -s winget"), pkg.CatalogPackage().Id()));
        }

        co_await wil::resume_foreground(dispatcher);
        const auto strong = weak.get();
        if (!strong)
        {
            co_return;
        }

        auto term = _GetActiveControl();
        if (!term)
        {
            co_return;
        }
        term.UpdateWinGetSuggestions(single_threaded_vector<hstring>(std::move(suggestions)));
        term.RefreshQuickFixMenu();
    }

    void TerminalPage::_WindowSizeChanged(const IInspectable sender, const Microsoft::Terminal::Control::WindowSizeChangedEventArgs args)
    {
        // Raise if:
        // - Not in quake mode
        // - Not in fullscreen
        // - Only one tab exists
        // - Only one pane exists
        // else:
        // - Reset conpty to its original size back
        if (!WindowProperties().IsQuakeWindow() && !Fullscreen() &&
            NumberOfTabs() == 1 && _GetFocusedTabImpl()->GetLeafPaneCount() == 1)
        {
            WindowSizeChanged.raise(*this, args);
        }
        else if (const auto& control{ sender.try_as<TermControl>() })
        {
            const auto& connection = control.Connection();

            if (const auto& conpty{ connection.try_as<TerminalConnection::ConptyConnection>() })
            {
                conpty.ResetSize();
            }
        }
    }

    safe_void_coroutine TerminalPage::_copyToClipboard(const IInspectable, const WriteToClipboardEventArgs args) const
    {
        // This is our hook into SetCopyToClipboardCallback, which gets called by the VT parser thread.
        // When this gets called, the console lock is being held. This is not a problem per-se, but there
        // is just a teeny tiny problem... EmptyClipboard() sends WM_DESTROYCLIPBOARD to the previous owner.
        // *We* may be the previous owner.
        //
        // So now we (VT thread, holding the lock) are waiting for us (UI thread, waiting for the lock)
        // and immediately deadlock. *Tada* 5s app freeze.
        //
        // Solution: Just do it on the UI thread. Just like conhost.
        co_await wil::resume_foreground(DispatcherQueue());

        if (const auto clipboard = clipboard::open(_hostingHwnd.value_or(nullptr)))
        {
            const auto plain = args.Plain();
            const auto html = args.Html();
            const auto rtf = args.Rtf();

            clipboard::write(
                { plain.data(), plain.size() },
                { reinterpret_cast<const char*>(html.data()), html.size() },
                { reinterpret_cast<const char*>(rtf.data()), rtf.size() });
        }
    }

    // Method Description:
    // - Paste text from the Windows Clipboard to the focused terminal
    void TerminalPage::_PasteText()
    {
        if (const auto& control{ _GetActiveControl() })
        {
            control.PasteTextFromClipboard();
        }
    }

    // Function Description:
    // - Called when the settings button is clicked. ShellExecutes the settings
    //   file, as to open it in the default editor for .json files. Does this in
    //   a background thread, as to not hang/crash the UI thread.
    safe_void_coroutine TerminalPage::_LaunchSettings(const SettingsTarget target)
    {
        if (target == SettingsTarget::SettingsUI)
        {
            OpenSettingsUI();
        }
        else
        {
            // This will switch the execution of the function to a background (not
            // UI) thread. This is IMPORTANT, because the Windows.Storage API's
            // (used for retrieving the path to the file) will crash on the UI
            // thread, because the main thread is a STA.
            //
            // NOTE: All remaining code of this function doesn't touch `this`, so we don't need weak/strong_ref.
            // NOTE NOTE: Don't touch `this` when you make changes here.
            co_await winrt::resume_background();

            auto openFile = [](const auto& filePath) {
                // With no handler for .json, ShellExecute shows the "How do you
                // want to open this file?" picker instead of failing, so check
                // for an association first and go straight to notepad if none.
                const auto ext = std::filesystem::path{ std::wstring_view{ filePath } }.extension().wstring();
                DWORD cch = 0;
                const auto hasHandler = SUCCEEDED(AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_COMMAND, ext.c_str(), L"open", nullptr, &cch));
                HINSTANCE res = hasHandler ? ShellExecute(nullptr, nullptr, filePath.c_str(), nullptr, nullptr, SW_SHOW) : nullptr;
                if (static_cast<int>(reinterpret_cast<uintptr_t>(res)) <= 32)
                {
                    ShellExecute(nullptr, nullptr, L"notepad", filePath.c_str(), nullptr, SW_SHOW);
                }
            };

            auto openFolder = [](const auto& filePath) {
                HINSTANCE res = ShellExecute(nullptr, nullptr, filePath.c_str(), nullptr, nullptr, SW_SHOW);
                if (static_cast<int>(reinterpret_cast<uintptr_t>(res)) <= 32)
                {
                    ShellExecute(nullptr, nullptr, L"open", filePath.c_str(), nullptr, SW_SHOW);
                }
            };

            switch (target)
            {
            case SettingsTarget::DefaultsFile:
                openFile(CascadiaSettings::DefaultSettingsPath());
                break;
            case SettingsTarget::SettingsFile:
                openFile(CascadiaSettings::SettingsPath());
                break;
            case SettingsTarget::Directory:
                openFolder(CascadiaSettings::SettingsDirectory());
                break;
            case SettingsTarget::AllFiles:
                openFile(CascadiaSettings::DefaultSettingsPath());
                openFile(CascadiaSettings::SettingsPath());
                break;
            }
        }
    }

    // Method Description:
    // - Responds to the TabView control's Tab Closing event by removing
    //      the indicated tab from the set and focusing another one.
    //      The event is cancelled so App maintains control over the
    //      items in the tabview.
    // Arguments:
    // - sender: the control that originated this event
    // - eventArgs: the event's constituent arguments
    void TerminalPage::_OnTabCloseRequested(const IInspectable& /*sender*/, const MUX::Controls::TabViewTabCloseRequestedEventArgs& eventArgs)
    {
        const auto tabViewItem = eventArgs.Tab();
        if (auto tab{ _GetTabByTabViewItem(tabViewItem) })
        {
            _HandleCloseTabRequested(tab);
        }
    }

    TermControl TerminalPage::_CreateNewControlAndContent(const Settings::TerminalSettingsCreateResult& settings, const ITerminalConnection& connection)
    {
        // Do any initialization that needs to apply to _every_ TermControl we
        // create here.
        const auto content = _manager.CreateCore(*settings.DefaultSettings(), settings.UnfocusedSettings().try_as<IControlAppearance>(), connection);
        const TermControl control{ content };
        return _SetupControl(control);
    }

    TermControl TerminalPage::_AttachControlToContent(const uint64_t& contentId)
    {
        if (const auto& content{ _manager.TryLookupCore(contentId) })
        {
            // We have to pass in our current keybindings, because that's an
            // object that belongs to this TerminalPage, on this thread. If we
            // don't, then when we move the content to another thread, and it
            // tries to handle a key, it'll callback on the original page's
            // stack, inevitably resulting in a wrong_thread
            return _SetupControl(TermControl::NewControlByAttachingContent(content));
        }
        return nullptr;
    }

    TermControl TerminalPage::_SetupControl(const TermControl& term)
    {
        // GH#12515: ConPTY assumes it's hidden at the start. If we're not, let it know now.
        if (_visible)
        {
            term.WindowVisibilityChanged(_visible);
        }

        // Even in the case of re-attaching content from another window, this
        // will correctly update the control's owning HWND
        if (_hostingHwnd.has_value())
        {
            term.OwningHwnd(reinterpret_cast<uint64_t>(*_hostingHwnd));
        }

        term.KeyBindings(*_bindings);

        _RegisterTerminalEvents(term);
        return term;
    }

    // Method Description:
    // - Creates a pane and returns a shared_ptr to it
    // - The caller should handle where the pane goes after creation,
    //   either to split an already existing pane or to create a new tab with it
    // Arguments:
    // - newTerminalArgs: an object that may contain a blob of parameters to
    //   control which profile is created and with possible other
    //   configurations. See CascadiaSettings::BuildSettings for more details.
    // - sourceTab: an optional tab reference that indicates that the created
    //   pane should be a duplicate of the tab's focused pane
    // - existingConnection: optionally receives a connection from the outside
    //   world instead of attempting to create one
    // Return Value:
    // - If the newTerminalArgs required us to open the pane as a new elevated
    //   connection, then we'll return nullptr. Otherwise, we'll return a new
    //   Pane for this connection.
    std::shared_ptr<Pane> TerminalPage::_MakeTerminalPane(const NewTerminalArgs& newTerminalArgs,
                                                          const winrt::TerminalApp::Tab& sourceTab,
                                                          TerminalConnection::ITerminalConnection existingConnection)
    {
        // First things first - Check for making a pane from content ID.
        if (newTerminalArgs &&
            newTerminalArgs.ContentId() != 0)
        {
            // Don't need to worry about duplicating or anything - we'll
            // serialize the actual profile's GUID along with the content guid.
            const auto& profile = _settings.GetProfileForArgs(newTerminalArgs);
            const auto control = _AttachControlToContent(newTerminalArgs.ContentId());
            auto paneContent{ winrt::make<TerminalPaneContent>(profile, _terminalSettingsCache, control) };
            return std::make_shared<Pane>(paneContent);
        }

        Settings::TerminalSettingsCreateResult controlSettings{ nullptr };
        Profile profile{ nullptr };

        if (const auto& tabImpl{ _GetTabImpl(sourceTab) })
        {
            profile = tabImpl->GetFocusedProfile();
            if (profile)
            {
                // TODO GH#5047 If we cache the NewTerminalArgs, we no longer need to do this.
                profile = GetClosestProfileForDuplicationOfProfile(profile);
                controlSettings = Settings::TerminalSettings::CreateWithProfile(_settings, _currentWindowSettings(), profile);
                const auto workingDirectory = tabImpl->GetActiveTerminalControl().WorkingDirectory();
                if (Utils::IsValidDirectory(workingDirectory.c_str()))
                {
                    controlSettings.DefaultSettings()->StartingDirectory(workingDirectory);
                }
            }
        }
        if (!profile)
        {
            profile = _settings.GetProfileForArgs(newTerminalArgs);
            controlSettings = Settings::TerminalSettings::CreateWithNewTerminalArgs(_settings, _currentWindowSettings(), newTerminalArgs);
        }

        // Try to handle auto-elevation
        if (_maybeElevate(newTerminalArgs, controlSettings, profile))
        {
            return nullptr;
        }

        const auto sessionId = controlSettings.DefaultSettings()->SessionId();
        const auto hasSessionId = sessionId != winrt::guid{};

        TerminalConnection::ITerminalConnection connection{ nullptr };
        if (existingConnection)
        {
            connection = existingConnection;
            connection.Resize(controlSettings.DefaultSettings()->InitialRows(), controlSettings.DefaultSettings()->InitialCols());
        }
        else
        {
            if (!hasSessionId)
            {
                connection = _takePrespawnedConnection(newTerminalArgs, profile, *controlSettings.DefaultSettings());
            }
            if (!connection)
            {
                connection = _CreateConnectionFromSettings(profile, *controlSettings.DefaultSettings(), hasSessionId);
            }
        }

        TerminalConnection::ITerminalConnection debugConnection{ nullptr };
        if (_settings.GlobalSettings().DebugFeaturesEnabled())
        {
            const auto rAltState = winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::RightMenu);
            const auto lAltState = winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::LeftMenu);
            const auto bothAltsPressed = WI_IsFlagSet(lAltState, CoreVirtualKeyStates::Down) &&
                                         WI_IsFlagSet(rAltState, CoreVirtualKeyStates::Down);
            if (bothAltsPressed)
            {
                std::tie(connection, debugConnection) = OpenDebugTapConnection(connection);
            }
        }

        const auto control = _CreateNewControlAndContent(controlSettings, connection);

        if (hasSessionId)
        {
            using namespace std::string_view_literals;

            const auto settingsDir = CascadiaSettings::SettingsDirectory();
            const auto admin = IsRunningElevated();
            const auto filenamePrefix = admin ? L"elevated_"sv : L"buffer_"sv;
            const auto path = fmt::format(FMT_COMPILE(L"{}\\{}{}.txt"), settingsDir, filenamePrefix, sessionId);
            control.RestoreFromPath(path);
        }

        auto paneContent{ winrt::make<TerminalPaneContent>(profile, _terminalSettingsCache, control) };

        auto resultPane = std::make_shared<Pane>(paneContent);

        if (debugConnection) // this will only be set if global debugging is on and tap is active
        {
            auto newControl = _CreateNewControlAndContent(controlSettings, debugConnection);
            // Split (auto) with the debug tap.
            auto debugContent{ winrt::make<TerminalPaneContent>(profile, _terminalSettingsCache, newControl) };
            auto debugPane = std::make_shared<Pane>(debugContent);

            // Since we're doing this split directly on the pane (instead of going through Tab,
            // we need to handle the panes 'active' states

            // Set the pane we're splitting to active (otherwise Split will not do anything)
            resultPane->SetActive();
            auto [original, _] = resultPane->Split(SplitDirection::Automatic, 0.5f, debugPane);

            // Set the non-debug pane as active
            resultPane->ClearActive();
            original->SetActive();
        }

        return resultPane;
    }

    // NOTE: callers of _MakePane should be able to accept nullptr as a return
    // value gracefully.
    std::shared_ptr<Pane> TerminalPage::_MakePane(const INewContentArgs& contentArgs,
                                                  const winrt::TerminalApp::Tab& sourceTab,
                                                  TerminalConnection::ITerminalConnection existingConnection)

    {
        const auto& newTerminalArgs{ contentArgs.try_as<NewTerminalArgs>() };
        if (contentArgs == nullptr || newTerminalArgs != nullptr || contentArgs.Type().empty())
        {
            // Terminals are of course special, and have to deal with debug taps, duplicating the tab, etc.
            return _MakeTerminalPane(newTerminalArgs, sourceTab, existingConnection);
        }

        IPaneContent content{ nullptr };

        const auto& paneType{ contentArgs.Type() };
        if (paneType == L"scratchpad")
        {
            const auto& scratchPane{ winrt::make_self<ScratchpadContent>() };

            // This is maybe a little wacky - add our key event handler to the pane
            // we made. So that we can get actions for keys that the content didn't
            // handle.
            scratchPane->GetRoot().KeyDown({ get_weak(), &TerminalPage::_KeyDownHandler });

            content = *scratchPane;
        }
        else if (paneType == L"settings")
        {
            content = _makeSettingsContent();
        }
        else if (paneType == L"snippets")
        {
            // Prevent the user from opening a bunch of snippets panes.
            //
            // Look at the focused tab, and if it already has one, then just focus it.
            if (const auto& focusedTab{ _GetFocusedTabImpl() })
            {
                const auto rootPane{ focusedTab->GetRootPane() };
                const bool found = rootPane == nullptr ? false : rootPane->WalkTree([](const auto& p) -> bool {
                    if (const auto& snippets{ p->GetContent().try_as<SnippetsPaneContent>() })
                    {
                        snippets->Focus(FocusState::Programmatic);
                        return true;
                    }
                    return false;
                });
                // Bail out if we already found one.
                if (found)
                {
                    return nullptr;
                }
            }

            const auto& tasksContent{ winrt::make_self<SnippetsPaneContent>() };
            tasksContent->UpdateSettings(_settings, _currentWindowSettings());
            tasksContent->GetRoot().KeyDown({ this, &TerminalPage::_KeyDownHandler });
            tasksContent->DispatchCommandRequested({ this, &TerminalPage::_OnDispatchCommandRequested });
            if (const auto& termControl{ _GetActiveControl() })
            {
                tasksContent->SetLastActiveControl(termControl);
            }

            content = *tasksContent;
        }
        else if (paneType == L"x-markdown")
        {
            if (Feature_MarkdownPane::IsEnabled())
            {
                const auto& markdownContent{ winrt::make_self<MarkdownPaneContent>(L"") };
                markdownContent->UpdateSettings(_settings, _currentWindowSettings());
                markdownContent->GetRoot().KeyDown({ this, &TerminalPage::_KeyDownHandler });

                // This one doesn't use DispatchCommand, because we don't create
                // Command's freely at runtime like we do with just plain old actions.
                markdownContent->DispatchActionRequested([weak = get_weak()](const auto& sender, const auto& actionAndArgs) {
                    if (const auto& page{ weak.get() })
                    {
                        page->_actionDispatch->DoAction(sender, actionAndArgs);
                    }
                });
                if (const auto& termControl{ _GetActiveControl() })
                {
                    markdownContent->SetLastActiveControl(termControl);
                }

                content = *markdownContent;
            }
        }

        assert(content);

        return std::make_shared<Pane>(content);
    }

    void TerminalPage::_restartPaneConnection(
        const TerminalApp::TerminalPaneContent& paneContent,
        const winrt::Windows::Foundation::IInspectable&)
    {
        // Note: callers are likely passing in `nullptr` as the args here, as
        // the TermControl.RestartTerminalRequested event doesn't actually pass
        // any args upwards itself. If we ever change this, make sure you check
        // for nulls
        if (const auto& connection{ _duplicateConnectionForRestart(paneContent) })
        {
            // Reset the terminal's VT state before attaching the new connection.
            // The previous client may have left dirty modes (e.g., bracketed
            // paste, mouse tracking, alternate buffer, kitty keyboard) that
            // would corrupt input/output for the new shell process.
            const auto& termControl = paneContent.GetTermControl();
            termControl.HardResetWithoutErase();
            termControl.Connection(connection);
            connection.Start();
        }
    }

    // Method Description:
    // - Sets background image and applies its settings (stretch, opacity and alignment)
    // - Checks path validity
    // Arguments:
    // - newAppearance
    // Return Value:
    // - <none>
    void TerminalPage::_SetBackgroundImage(const winrt::Microsoft::Terminal::Settings::Model::IAppearanceConfig& newAppearance)
    {
        if (!_currentWindowSettings().UseBackgroundImageForWindow())
        {
            _tabContent.Background(nullptr);
            return;
        }

        const auto path = newAppearance.BackgroundImagePath().Resolved();
        if (path.empty())
        {
            _tabContent.Background(nullptr);
            return;
        }

        winrt::Windows::Foundation::Uri imageUri{ nullptr };
        try
        {
            imageUri = winrt::Windows::Foundation::Uri{ path };
        }
        catch (...)
        {
            LOG_CAUGHT_EXCEPTION();
            _tabContent.Background(nullptr);
            return;
        }
        // Check if the image brush is already pointing to the image
        // in the modified settings; if it isn't (or isn't there),
        // set a new image source for the brush

        auto brush = _tabContent.Background().try_as<Media::ImageBrush>();
        Media::Imaging::BitmapImage imageSource = brush == nullptr ? nullptr : brush.ImageSource().try_as<Media::Imaging::BitmapImage>();

        if (imageSource == nullptr ||
            imageSource.UriSource() == nullptr ||
            !imageSource.UriSource().Equals(imageUri))
        {
            Media::ImageBrush b{};
            // Note that BitmapImage handles the image load asynchronously,
            // which is especially important since the image
            // may well be both large and somewhere out on the
            // internet.
            Media::Imaging::BitmapImage image(imageUri);
            b.ImageSource(image);
            _tabContent.Background(b);
        }

        // Pull this into a separate block. If the image didn't change, but the
        // properties of the image did, we should still update them.
        if (const auto newBrush{ _tabContent.Background().try_as<Media::ImageBrush>() })
        {
            newBrush.Stretch(newAppearance.BackgroundImageStretchMode());
            newBrush.Opacity(newAppearance.BackgroundImageOpacity());
        }
    }

    // Method Description:
    // - Hook up keybindings, and refresh the UI of the terminal.
    //   This includes update the settings of all the tabs according
    //   to their profiles, update the title and icon of each tab, and
    //   finally create the tab flyout
    void TerminalPage::_RefreshUIForSettingsReload()
    {
        // Re-wire the keybindings to their handlers, as we'll have created a
        // new AppKeyBindings object.
        _HookupKeyBindings(_settings.ActionMap());

        // Refresh UI elements

        // Recreate the TerminalSettings cache here. We'll use that as we're
        // updating terminal panes, so that we don't have to build a _new_
        // TerminalSettings for every profile we update - we can just look them
        // up the previous ones we built.
        _terminalSettingsCache->Reset(_settings, _currentWindowSettings());

        const auto windowSettings = _currentWindowSettings();
        for (const auto& tab : _tabs)
        {
            if (auto tabImpl{ _GetTabImpl(tab) })
            {
                // Let the tab know that there are new settings. It's up to each content to decide what to do with them.
                tabImpl->UpdateSettings(_settings, windowSettings);

                // Update the icon of the tab for the currently focused profile in that tab.
                // Only do this for TerminalTabs. Other types of tabs won't have multiple panes
                // and profiles so the Title and Icon will be set once and only once on init.
                _UpdateTabIcon(*tabImpl);

                // Force the TerminalTab to re-grab its currently active control's title.
                tabImpl->UpdateTitle();
            }

            auto tabImpl{ winrt::get_self<Tab>(tab) };
            tabImpl->SetActionMap(_settings.ActionMap());
        }

        // An open settings sheet follows the new settings. If the style changed back to
        // the default, Settings moves into a tab, like it opens in that style.
        if (_settingsSheet)
        {
            if (_settings.GlobalSettings().SettingsUiStyle() == SettingsUiStyle::GitHub)
            {
                _settingsSheet.UpdateSettings(_settings, windowSettings);
            }
            else
            {
                _CloseSettingsSheet();
                OpenSettingsUI();
            }
        }

        if (const auto focusedTab{ _GetFocusedTabImpl() })
        {
            if (const auto profile{ focusedTab->GetFocusedProfile() })
            {
                _SetBackgroundImage(profile.DefaultAppearance());
            }
        }

        // repopulate the new tab button's flyout with entries for each
        // profile, which might have changed
        _UpdateTabWidthMode();
        _CreateNewTabFlyout();

        // Reload the current value of alwaysOnTop from the settings file. This
        // will let the user hot-reload this setting, but any runtime changes to
        // the alwaysOnTop setting will be lost.
        _isAlwaysOnTop = _currentWindowSettings().AlwaysOnTop();
        AlwaysOnTopChanged.raise(*this, nullptr);

        _showTabsFullscreen = _currentWindowSettings().ShowTabsFullscreen();
        _ApplyVerticalTabsSetting();

        // Settings AllowDependentAnimations will affect whether animations are
        // enabled application-wide, so we don't need to check it each time we
        // want to create an animation.
        WUX::Media::Animation::Timeline::AllowDependentAnimations(!_currentWindowSettings().DisableAnimations());

        _tabRow.ShowElevationShield(IsRunningElevated() && _currentWindowSettings().ShowAdminShield());

        const auto canDragDrop = _tabDragDropEnabled();
        _tabView.CanReorderTabs(canDragDrop);
        _tabView.CanDragTabs(canDragDrop);

        // Apply the ShowWorkspacesButton theme setting.
        if (const auto theme = _settings.GlobalSettings().CurrentTheme(_currentWindowSettings()))
        {
            _tabRow.ShowWorkspacesButton(theme.Window() ? theme.Window().ShowWorkspacesButton() : true);
        }

        Media::SolidColorBrush transparent{ StaticColors::Transparent };
        _tabView.Background(transparent);

        ////////////////////////////////////////////////////////////////////////
        // Begin Theme handling
        _updateThemeColors();

        _updateAllTabCloseButtons();

        // The user may have changed the "show title in titlebar" setting.
        TitleChanged.raise(*this, nullptr);
    }

    void TerminalPage::_updateAllTabCloseButtons()
    {
        // Update the state of the CloseButtonOverlayMode property of
        // our TabView, to match the tab.showCloseButton property in the theme.
        //
        // Also update every tab's individual IsClosable to match the same property.
        const auto theme = _settings.GlobalSettings().CurrentTheme(_currentWindowSettings());
        const auto visibility = (theme && theme.Tab()) ?
                                    theme.Tab().ShowCloseButton() :
                                    Settings::Model::TabCloseButtonVisibility::Always;

        _tabItemMiddleClickHookEnabled = visibility == Settings::Model::TabCloseButtonVisibility::Never;

        for (const auto& tab : _tabs)
        {
            tab.CloseButtonVisibility(visibility);
        }

        switch (visibility)
        {
        case Settings::Model::TabCloseButtonVisibility::Never:
            _tabView.CloseButtonOverlayMode(MUX::Controls::TabViewCloseButtonOverlayMode::Auto);
            break;
        case Settings::Model::TabCloseButtonVisibility::Hover:
            _tabView.CloseButtonOverlayMode(MUX::Controls::TabViewCloseButtonOverlayMode::OnPointerOver);
            break;
        case Settings::Model::TabCloseButtonVisibility::ActiveOnly:
        default:
            _tabView.CloseButtonOverlayMode(MUX::Controls::TabViewCloseButtonOverlayMode::Always);
            break;
        }
    }

    // Method Description:
    // - Sets the initial actions to process on startup. We'll make a copy of
    //   this list, and process these actions when we're loaded.
    // - This function will have no effective result after Create() is called.
    // Arguments:
    // - actions: a list of Actions to process on startup.
    // Return Value:
    // - <none>
    void TerminalPage::SetStartupActions(std::vector<ActionAndArgs> actions)
    {
        _startupActions = std::move(actions);
    }

    void TerminalPage::SetStartupConnection(ITerminalConnection connection)
    {
        _startupConnection = std::move(connection);
    }

    winrt::TerminalApp::IDialogPresenter TerminalPage::DialogPresenter() const
    {
        return _dialogPresenter.get();
    }

    void TerminalPage::DialogPresenter(winrt::TerminalApp::IDialogPresenter dialogPresenter)
    {
        _dialogPresenter = dialogPresenter;
    }

    // Method Description:
    // - Get the combined taskbar state for the page. This is the combination of
    //   all the states of all the tabs, which are themselves a combination of
    //   all their panes. Taskbar states are given a priority based on the rules
    //   in:
    //   https://docs.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-itaskbarlist3-setprogressstate
    //   under "How the Taskbar Button Chooses the Progress Indicator for a Group"
    // Arguments:
    // - <none>
    // Return Value:
    // - A TaskbarState object representing the combined taskbar state and
    //   progress percentage of all our tabs.
    winrt::TerminalApp::TaskbarState TerminalPage::TaskbarState() const
    {
        auto state{ winrt::make<winrt::TerminalApp::implementation::TaskbarState>() };

        for (const auto& tab : _tabs)
        {
            if (auto tabImpl{ _GetTabImpl(tab) })
            {
                auto tabState{ tabImpl->GetCombinedTaskbarState() };
                // lowest priority wins
                if (tabState.Priority() < state.Priority())
                {
                    state = tabState;
                }
            }
        }

        return state;
    }

    // Method Description:
    // - This is the method that App will call when the titlebar
    //   has been clicked. It dismisses any open flyouts.
    // Arguments:
    // - <none>
    // Return Value:
    // - <none>
    void TerminalPage::TitlebarClicked()
    {
        if (_newTabButton && _newTabButton.Flyout())
        {
            _newTabButton.Flyout().Hide();
        }
        _DismissTabContextMenus();
    }

    // Method Description:
    // - Notifies all attached console controls that the visibility of the
    //   hosting window has changed. The underlying PTYs may need to know this
    //   for the proper response to `::GetConsoleWindow()` from a Win32 console app.
    // Arguments:
    // - showOrHide: Show is true; hide is false.
    // Return Value:
    // - <none>
    void TerminalPage::WindowVisibilityChanged(const bool showOrHide)
    {
        _visible = showOrHide;
        for (const auto& tab : _tabs)
        {
            if (auto tabImpl{ _GetTabImpl(tab) })
            {
                // Manually enumerate the panes in each tab; this will let us recycle TerminalSettings
                // objects but only have to iterate one time.
                tabImpl->GetRootPane()->WalkTree([&](auto&& pane) {
                    if (auto control = pane->GetTerminalControl())
                    {
                        control.WindowVisibilityChanged(showOrHide);
                    }
                });
            }
        }
    }

    // Method Description:
    // - Called when the user tries to do a search using keybindings.
    //   This will tell the active terminal control of the passed tab
    //   to create a search box and enable find process.
    // Arguments:
    // - tab: the tab where the search box should be created
    // Return Value:
    // - <none>
    void TerminalPage::_Find(const Tab& tab)
    {
        if (const auto& control{ tab.GetActiveTerminalControl() })
        {
            control.CreateSearchBoxControl();
        }
    }

    // Method Description:
    // - Toggles borderless mode. Hides the tab row, and raises our
    //   FocusModeChanged event.
    // Arguments:
    // - <none>
    // Return Value:
    // - <none>
    void TerminalPage::ToggleFocusMode()
    {
        SetFocusMode(!_isInFocusMode);
    }

    void TerminalPage::SetFocusMode(const bool inFocusMode)
    {
        const auto newInFocusMode = inFocusMode;
        if (newInFocusMode != FocusMode())
        {
            _isInFocusMode = newInFocusMode;
            _UpdateTabView();
            _UpdateVerticalTabsPaneToggle(false);
            FocusModeChanged.raise(*this, nullptr);
        }
    }

    // Method Description:
    // - Toggles fullscreen mode. Hides the tab row, and raises our
    //   FullscreenChanged event.
    // Arguments:
    // - <none>
    // Return Value:
    // - <none>
    void TerminalPage::ToggleFullscreen()
    {
        SetFullscreen(!_isFullscreen);
    }

    // Method Description:
    // - Toggles always on top mode. Raises our AlwaysOnTopChanged event.
    // Arguments:
    // - <none>
    // Return Value:
    // - <none>
    void TerminalPage::ToggleAlwaysOnTop()
    {
        _isAlwaysOnTop = !_isAlwaysOnTop;
        AlwaysOnTopChanged.raise(*this, nullptr);
    }

    // Method Description:
    // - Sets the tab split button color when a new tab color is selected
    // Arguments:
    // - color: The color of the newly selected tab, used to properly calculate
    //          the foreground color of the split button (to match the font
    //          color of the tab)
    // - accentColor: the actual color we are going to use to paint the tab row and
    //                split button, so that there is some contrast between the tab
    //                and the non-client are behind it
    // Return Value:
    // - <none>
    void TerminalPage::_SetNewTabButtonColor(const til::color color, const til::color accentColor)
    {
        // Every theme pass ends up here (several during startup alone), and re-inserting the
        // same eight brushes and toggling the visual state is ~0.7 ms of XAML work each time.
        const std::pair colors{ color, accentColor };
        if (_newTabButtonColors == colors)
        {
            return;
        }
        _newTabButtonColors = colors;

        constexpr auto lightnessThreshold = 0.6f;
        // TODO GH#3327: Look at what to do with the tab button when we have XAML theming
        const auto isBrightColor = ColorFix::GetLightness(color) >= lightnessThreshold;
        const auto isLightAccentColor = ColorFix::GetLightness(accentColor) >= lightnessThreshold;
        const auto hoverColorAdjustment = isLightAccentColor ? -0.05f : 0.05f;
        const auto pressedColorAdjustment = isLightAccentColor ? -0.1f : 0.1f;

        const auto foregroundColor = isBrightColor ? StaticColors::Black : StaticColors::White;
        auto hoverColor = til::color{ ColorFix::AdjustLightness(accentColor, hoverColorAdjustment) };
        auto pressedColor = til::color{ ColorFix::AdjustLightness(accentColor, pressedColorAdjustment) };
        if (accentColor.a != 0xff)
        {
            // Over a translucent (Mica) row, adjusting the lightness of the
            // row color yields opaque near-black boxes. Use the stock
            // subtle-fill overlays instead.
            const til::color overlay{ foregroundColor };
            hoverColor = overlay.with_alpha(isBrightColor ? 0x09 : 0x0F);
            pressedColor = overlay.with_alpha(isBrightColor ? 0x06 : 0x0A);
        }

        Media::SolidColorBrush backgroundBrush{ accentColor };
        Media::SolidColorBrush backgroundHoverBrush{ hoverColor };
        Media::SolidColorBrush backgroundPressedBrush{ pressedColor };
        Media::SolidColorBrush foregroundBrush{ foregroundColor };

        _newTabButton.Resources().Insert(winrt::box_value(L"SplitButtonBackground"), backgroundBrush);
        _newTabButton.Resources().Insert(winrt::box_value(L"SplitButtonBackgroundPointerOver"), backgroundHoverBrush);
        _newTabButton.Resources().Insert(winrt::box_value(L"SplitButtonBackgroundPressed"), backgroundPressedBrush);

        // Load bearing: The SplitButton uses SplitButtonForegroundSecondary for
        // the secondary button, but {TemplateBinding Foreground} for the
        // primary button.
        _newTabButton.Resources().Insert(winrt::box_value(L"SplitButtonForeground"), foregroundBrush);
        _newTabButton.Resources().Insert(winrt::box_value(L"SplitButtonForegroundPointerOver"), foregroundBrush);
        _newTabButton.Resources().Insert(winrt::box_value(L"SplitButtonForegroundPressed"), foregroundBrush);
        _newTabButton.Resources().Insert(winrt::box_value(L"SplitButtonForegroundSecondary"), foregroundBrush);
        _newTabButton.Resources().Insert(winrt::box_value(L"SplitButtonForegroundSecondaryPressed"), foregroundBrush);

        _newTabButton.Background(backgroundBrush);
        _newTabButton.Foreground(foregroundBrush);

        // This is just like what we do in Tab::_RefreshVisualState. We need
        // to manually toggle the visual state, so the setters in the visual
        // state group will re-apply, and set our currently selected colors in
        // the resources.
        VisualStateManager::GoToState(_newTabButton, L"FlyoutOpen", true);
        VisualStateManager::GoToState(_newTabButton, L"Normal", true);
    }

    // Method Description:
    // - Clears the tab split button color to a system color
    //   (or white if none is found) when the tab's color is cleared
    // - Clears the tab row color to a system color
    //   (or white if none is found) when the tab's color is cleared
    // Arguments:
    // - <none>
    // Return Value:
    // - <none>
    void TerminalPage::_ClearNewTabButtonColor()
    {
        _newTabButtonColors.reset();

        // TODO GH#3327: Look at what to do with the tab button when we have XAML theming
        winrt::hstring keys[] = {
            L"SplitButtonBackground",
            L"SplitButtonBackgroundPointerOver",
            L"SplitButtonBackgroundPressed",
            L"SplitButtonForeground",
            L"SplitButtonForegroundSecondary",
            L"SplitButtonForegroundPointerOver",
            L"SplitButtonForegroundPressed",
            L"SplitButtonForegroundSecondaryPressed"
        };

        // simply clear any of the colors in the split button's dict
        for (auto keyString : keys)
        {
            auto key = winrt::box_value(keyString);
            if (_newTabButton.Resources().HasKey(key))
            {
                _newTabButton.Resources().Remove(key);
            }
        }

        const auto res = Application::Current().Resources();

        const auto defaultBackgroundKey = winrt::box_value(L"TabViewItemHeaderBackground");
        const auto defaultForegroundKey = winrt::box_value(L"SystemControlForegroundBaseHighBrush");
        winrt::Microsoft::UI::Xaml::Media::SolidColorBrush backgroundBrush;
        winrt::Microsoft::UI::Xaml::Media::SolidColorBrush foregroundBrush;

        // TODO: Related to GH#3917 - I think if the system is set to "Dark"
        // theme, but the app is set to light theme, then this lookup still
        // returns to us the dark theme brushes. There's gotta be a way to get
        // the right brushes...
        // See also GH#5741
        if (res.HasKey(defaultBackgroundKey))
        {
            auto obj = res.Lookup(defaultBackgroundKey);
            backgroundBrush = obj.try_as<winrt::Microsoft::UI::Xaml::Media::SolidColorBrush>();
        }
        else
        {
            backgroundBrush = winrt::Microsoft::UI::Xaml::Media::SolidColorBrush{ StaticColors::Black };
        }

        if (res.HasKey(defaultForegroundKey))
        {
            auto obj = res.Lookup(defaultForegroundKey);
            foregroundBrush = obj.try_as<winrt::Microsoft::UI::Xaml::Media::SolidColorBrush>();
        }
        else
        {
            foregroundBrush = winrt::Microsoft::UI::Xaml::Media::SolidColorBrush{ StaticColors::White };
        }

        _newTabButton.Background(backgroundBrush);
        _newTabButton.Foreground(foregroundBrush);
    }

    // Function Description:
    // - This is a helper method to get the commandline out of a
    //   ExecuteCommandline action, break it into subcommands, and attempt to
    //   parse it into actions. This is used by _HandleExecuteCommandline for
    //   processing commandlines in the current WT window.
    // Arguments:
    // - args: the ExecuteCommandlineArgs to synthesize a list of startup actions for.
    // Return Value:
    // - an empty list if we failed to parse; otherwise, a list of actions to execute.
    std::vector<ActionAndArgs> TerminalPage::ConvertExecuteCommandlineToActions(const ExecuteCommandlineArgs& args)
    {
        ::TerminalApp::AppCommandlineArgs appArgs;
        if (appArgs.ParseArgs(args) == 0)
        {
            return appArgs.GetStartupActions();
        }

        return {};
    }

    void TerminalPage::_FocusActiveControl(IInspectable /*sender*/,
                                           IInspectable /*eventArgs*/)
    {
        _FocusCurrentTab(false);
    }

    bool TerminalPage::FocusMode() const
    {
        return _isInFocusMode;
    }

    bool TerminalPage::Fullscreen() const
    {
        return _isFullscreen;
    }

    // Method Description:
    // - Returns true if we're currently in "Always on top" mode. When we're in
    //   always on top mode, the window should be on top of all other windows.
    //   If multiple windows are all "always on top", they'll maintain their own
    //   z-order, with all the windows on top of all other non-topmost windows.
    // Arguments:
    // - <none>
    // Return Value:
    // - true if we should be in "always on top" mode
    bool TerminalPage::AlwaysOnTop() const
    {
        return _isAlwaysOnTop;
    }

    // Method Description:
    // - Returns true if the tab row should be visible when we're in full screen
    //   state.
    // Arguments:
    // - <none>
    // Return Value:
    // - true if the tab row should be visible in full screen state
    bool TerminalPage::ShowTabsFullscreen() const
    {
        return _showTabsFullscreen;
    }

    // Method Description:
    // - Updates the visibility of the tab row when in fullscreen state.
    void TerminalPage::SetShowTabsFullscreen(bool newShowTabsFullscreen)
    {
        if (_showTabsFullscreen == newShowTabsFullscreen)
        {
            return;
        }

        _showTabsFullscreen = newShowTabsFullscreen;
        _UpdateVerticalTabsPaneToggle(false);

        // if we're currently in fullscreen, update tab view to make
        // sure tabs are given the correct visibility
        if (_isFullscreen)
        {
            _UpdateTabView();
        }
    }

    void TerminalPage::SetFullscreen(bool newFullscreen)
    {
        if (_isFullscreen == newFullscreen)
        {
            return;
        }
        _isFullscreen = newFullscreen;
        _UpdateTabView();
        _UpdateVerticalTabsPaneToggle(false);
        if (_fullBleedChrome)
        {
            // Fullscreen windows don't drag.
            _UpdateTopCenterPill();
            _UpdateChromeDragRects();
        }
        FullscreenChanged.raise(*this, nullptr);
    }

    // Method Description:
    // - Updates the page's state for isMaximized when the window changes externally.
    void TerminalPage::Maximized(bool newMaximized)
    {
        _isMaximized = newMaximized;
        _UpdateWindowPillButtons();
    }

    // Method Description:
    // - Asks the window to change its maximized state.
    void TerminalPage::RequestSetMaximized(bool newMaximized)
    {
        if (_isMaximized == newMaximized)
        {
            return;
        }
        _isMaximized = newMaximized;
        ChangeMaximizeRequested.raise(*this, nullptr);
    }

    TerminalApp::IPaneContent TerminalPage::_makeSettingsContent()
    {
        if (auto app{ winrt::Microsoft::UI::Xaml::Application::Current().try_as<winrt::TerminalApp::App>() })
        {
            if (auto appPrivate{ winrt::get_self<implementation::App>(app) })
            {
                // Lazily load the Settings UI components so that we don't do it on startup.
                appPrivate->PrepareForSettingsUI();
            }
        }
        WT_STARTUP_MARK("sui.open.metadataProvider");

        // Create the SUI pane content
        auto settingsContent{ winrt::make_self<SettingsPaneContent>(_settings, _currentWindowSettings()) };
        _hookUpSettingsUI(settingsContent->SettingsUI());
        return *settingsContent;
    }

    void TerminalPage::_hookUpSettingsUI(const winrt::Microsoft::Terminal::Settings::Editor::MainPage& sui)
    {
        if (_hostingHwnd)
        {
            sui.SetHostingWindow(reinterpret_cast<uint64_t>(*_hostingHwnd));
        }

        // GH#8767 - let unhandled keys in the SUI try to run commands too.
        sui.KeyDown({ get_weak(), &TerminalPage::_KeyDownHandler });

        sui.OpenJson([weakThis{ get_weak() }](auto&& /*s*/, winrt::Microsoft::Terminal::Settings::Model::SettingsTarget e) {
            if (auto page{ weakThis.get() })
            {
                page->_LaunchSettings(e);
            }
        });

        sui.ShowLoadWarningsDialog([weakThis{ get_weak() }](auto&& /*s*/, const winrt::Windows::Foundation::Collections::IVectorView<winrt::Microsoft::Terminal::Settings::Model::SettingsLoadWarnings>& warnings) {
            if (auto page{ weakThis.get() })
            {
                page->ShowLoadWarningsDialog.raise(*page, warnings);
            }
        });
    }

    // GitHub settings style: Settings opens as a sheet over the current tab, with a
    // scrim around it, instead of in its own tab. X or Esc closes it and focus goes
    // back to the terminal.
    void TerminalPage::_OpenSettingsSheet()
    {
        if (!_settingsSheet)
        {
            if (const auto app{ Application::Current().try_as<winrt::TerminalApp::App>() })
            {
                winrt::get_self<implementation::App>(app)->PrepareForSettingsUI();
            }
            _settingsSheet = winrt::Microsoft::Terminal::Settings::Editor::MainPage{ _settings, _currentWindowSettings() };
            _hookUpSettingsUI(_settingsSheet);
            _settingsSheet.CloseRequested([weakThis{ get_weak() }](auto&&, auto&&) {
                if (const auto page{ weakThis.get() })
                {
                    page->_CloseSettingsSheet();
                }
            });
            // Focus it once it's live (at startup that can be after this returns).
            _settingsSheet.Loaded([](const auto& sender, auto&&) {
                sender.template as<Controls::Page>().Focus(FocusState::Programmatic);
            });
            SettingsSheetHost().Visibility(Visibility::Visible);
            SettingsSheetHost().Children().Append(_settingsSheet);
            return;
        }
        _settingsSheet.Focus(FocusState::Programmatic);
    }

    void TerminalPage::_CloseSettingsSheet()
    {
        if (!_settingsSheet)
        {
            return;
        }
        _FocusPaneBeforeSheetCloses();
        SettingsSheetHost().Visibility(Visibility::Collapsed);
        SettingsSheetHost().Children().Clear();
        _settingsSheet = nullptr;
        _FocusCurrentTab(false);
    }

    // Method Description:
    // - Creates a settings UI tab and focuses it. If there's already a settings UI tab open,
    //   just focus the existing one.
    // Arguments:
    // - <none>
    // Return Value:
    // - <none>
    void TerminalPage::OpenSettingsUI()
    {
        WT_STARTUP_MARK("sui.open.begin");
        // (A Settings tab opened before the style changed stays in use. With no tab for the sheet to cover, e.g. a restored layout that starts with Settings, it opens as a tab, or the window closes with zero tabs: #48.)
        if (!_settingsTab && _settings.GlobalSettings().SettingsUiStyle() == SettingsUiStyle::GitHub && _tabs.Size() > 0)
        {
            _OpenSettingsSheet();
            return;
        }
        // If we're holding the settings tab's switch command, don't create a new one, switch to the existing one.
        if (!_settingsTab)
        {
            // Create the tab
            auto resultPane = std::make_shared<Pane>(_makeSettingsContent());
            _settingsTab = _CreateNewTabFromPane(resultPane);
            WT_STARTUP_MARK("sui.open.tabCreated");
            if (::Microsoft::Console::Utils::StartupTrace::File() != INVALID_HANDLE_VALUE)
            {
                auto dq = DispatcherQueue();
                dq.TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::High, [] { WT_STARTUP_MARK("sui.ui.free.high"); });
                dq.TryEnqueue([] { WT_STARTUP_MARK("sui.ui.free.normal"); });
                dq.TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [] { WT_STARTUP_MARK("sui.ui.free.low"); });
                auto token = std::make_shared<winrt::event_token>();
                *token = winrt::Microsoft::UI::Xaml::Media::CompositionTarget::Rendering([token](auto&&, auto&&) {
                    WT_STARTUP_MARK("sui.render.first");
                    winrt::Microsoft::UI::Xaml::Media::CompositionTarget::Rendering(*token);
                });
            }
        }
        else
        {
            _tabView.SelectedItem(_settingsTab.TabViewItem());
        }
    }

    // Method Description:
    // - Returns a com_ptr to the implementation type of the given tab if it's a Tab.
    //   If the tab is not a TerminalTab, returns nullptr.
    // Arguments:
    // - tab: the projected type of a Tab
    // Return Value:
    // - If the tab is a TerminalTab, a com_ptr to the implementation type.
    //   If the tab is not a TerminalTab, nullptr
    winrt::com_ptr<Tab> TerminalPage::_GetTabImpl(const TerminalApp::Tab& tab)
    {
        winrt::com_ptr<Tab> tabImpl;
        tabImpl.copy_from(winrt::get_self<Tab>(tab));
        return tabImpl;
    }

    // Method Description:
    // - Computes the delta for scrolling the tab's viewport.
    // Arguments:
    // - scrollDirection - direction (up / down) to scroll
    // - rowsToScroll - the number of rows to scroll
    // Return Value:
    // - delta - Signed delta, where a negative value means scrolling up.
    int TerminalPage::_ComputeScrollDelta(ScrollDirection scrollDirection, const uint32_t rowsToScroll)
    {
        return scrollDirection == ScrollUp ? -1 * rowsToScroll : rowsToScroll;
    }

    // Method Description:
    // - Reads system settings for scrolling (based on the step of the mouse scroll).
    // Upon failure fallbacks to default.
    // Return Value:
    // - The number of rows to scroll or a magic value of WHEEL_PAGESCROLL
    // indicating that we need to scroll an entire view height
    uint32_t TerminalPage::_ReadSystemRowsToScroll()
    {
        uint32_t systemRowsToScroll;
        if (!SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &systemRowsToScroll, 0))
        {
            LOG_LAST_ERROR();

            // If SystemParametersInfoW fails, which it shouldn't, fall back to
            // Windows' default value.
            return DefaultRowsToScroll;
        }

        return systemRowsToScroll;
    }

    // Method Description:
    // - Update the RequestedTheme of the specified FrameworkElement and all its
    //   Parent elements. We need to do this so that we can actually theme all
    //   of the elements of the TeachingTip. See GH#9717
    // Arguments:
    // - element: The TeachingTip to set the theme on.
    // Return Value:
    // - <none>
    void TerminalPage::_UpdateTeachingTipTheme(winrt::Microsoft::UI::Xaml::FrameworkElement element)
    {
        auto theme{ _settings.GlobalSettings().CurrentTheme(_currentWindowSettings()) };
        auto requestedTheme{ theme.RequestedTheme() };
        while (element)
        {
            element.RequestedTheme(requestedTheme);
            element = element.Parent().try_as<winrt::Microsoft::UI::Xaml::FrameworkElement>();
        }
    }

    // Method Description:
    // - Display the name and ID of this window in a TeachingTip. If the window
    //   has no name, the name will be presented as "<unnamed-window>".
    // - This can be invoked by either:
    //   * An identifyWindow action, that displays the info only for the current
    //     window
    //   * An identifyWindows action, that displays the info for all windows.
    // Arguments:
    // - <none>
    // Return Value:
    // - <none>
    // Opens the command palette in action mode. Used by the title bar's
    // "Search commands" box.
    void TerminalPage::OpenCommandPalette()
    {
        const auto p = LoadCommandPalette();
        p.EnableCommandPaletteMode(CommandPaletteLaunchMode::Action);
        p.Visibility(Visibility::Visible);
    }

    void TerminalPage::IdentifyWindow()
    {
        // If we haven't ever loaded the TeachingTip, then do so now and
        // create the toast for it.
        if (_windowIdToast == nullptr)
        {
            if (auto tip{ FindName(L"WindowIdToast").try_as<MUX::Controls::TeachingTip>() })
            {
                _windowIdToast = std::make_shared<Toast>(tip);
                // IsLightDismissEnabled == true is bugged and poorly interacts with multi-windowing.
                // It causes the tip to be immediately dismissed when another tip is opened in another window.
                tip.IsLightDismissEnabled(false);
                // Make sure to use the weak ref when setting up this callback.
                tip.Closed({ get_weak(), &TerminalPage::_FocusActiveControl });
            }
        }
        _UpdateTeachingTipTheme(WindowIdToast().try_as<winrt::Microsoft::UI::Xaml::FrameworkElement>());

        if (_windowIdToast != nullptr)
        {
            _windowIdToast->Open();
        }
    }

    void TerminalPage::ShowTerminalWorkingDirectory()
    {
        // If we haven't ever loaded the TeachingTip, then do so now and
        // create the toast for it.
        if (_windowCwdToast == nullptr)
        {
            if (auto tip{ FindName(L"WindowCwdToast").try_as<MUX::Controls::TeachingTip>() })
            {
                _windowCwdToast = std::make_shared<Toast>(tip);
                // Make sure to use the weak ref when setting up this
                // callback.
                tip.Closed({ get_weak(), &TerminalPage::_FocusActiveControl });
            }
        }
        _UpdateTeachingTipTheme(WindowCwdToast().try_as<winrt::Microsoft::UI::Xaml::FrameworkElement>());

        if (_windowCwdToast != nullptr)
        {
            _windowCwdToast->Open();
        }
    }

    // Method Description:
    // - Called when the user hits the "Ok" button on the WindowRenamer TeachingTip.
    // - Will raise an event that will bubble up to the monarch, asking if this
    //   name is acceptable.
    //   - we'll eventually get called back in TerminalPage::WindowName(hstring).
    // Arguments:
    // - <unused>
    // Return Value:
    // - <none>
    void TerminalPage::_WindowRenamerActionClick(const IInspectable& /*sender*/,
                                                 const IInspectable& /*eventArgs*/)
    {
        auto newName = WindowRenamerTextBox().Text();
        _RequestWindowRename(newName);
    }

    void TerminalPage::_RequestWindowRename(const winrt::hstring& newName)
    {
        auto request = winrt::make<implementation::RenameWindowRequestedArgs>(newName);
        // The WindowRenamer is _not_ a Toast - we want it to stay open until
        // the user dismisses it.
        if (WindowRenamer())
        {
            WindowRenamer().IsOpen(false);
        }
        RenameWindowRequested.raise(*this, request);
        // We can't just use request.Successful here, because the handler might
        // (will) be handling this asynchronously, so when control returns to
        // us, this hasn't actually been handled yet. We'll get called back in
        // RenameFailed if this fails.
        //
        // Theoretically we could do a IAsyncOperation<RenameWindowResult> kind
        // of thing with co_return winrt::make<RenameWindowResult>(false).
    }

    // Method Description:
    // - Used to track if the user pressed enter with the renamer open. If we
    //   immediately focus it after hitting Enter on the command palette, then
    //   the Enter keydown will dismiss the command palette and open the
    //   renamer, and then the enter keyup will go to the renamer. So we need to
    //   make sure both a down and up go to the renamer.
    // Arguments:
    // - e: the KeyRoutedEventArgs describing the key that was released
    // Return Value:
    // - <none>
    void TerminalPage::_WindowRenamerKeyDown(const IInspectable& /*sender*/,
                                             const winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e)
    {
        const auto key = e.OriginalKey();
        if (key == winrt::Windows::System::VirtualKey::Enter)
        {
            _renamerPressedEnter = true;
        }
    }

    // Method Description:
    // - Manually handle Enter and Escape for committing and dismissing a window
    //   rename. This is highly similar to the TabHeaderControl's KeyUp handler.
    // Arguments:
    // - e: the KeyRoutedEventArgs describing the key that was released
    // Return Value:
    // - <none>
    void TerminalPage::_WindowRenamerKeyUp(const IInspectable& sender,
                                           const winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e)
    {
        const auto key = e.OriginalKey();
        if (key == winrt::Windows::System::VirtualKey::Enter && _renamerPressedEnter)
        {
            // User is done making changes, close the rename box
            _WindowRenamerActionClick(sender, nullptr);
        }
        else if (key == winrt::Windows::System::VirtualKey::Escape)
        {
            // User wants to discard the changes they made
            WindowRenamerTextBox().Text(_WindowProperties.WindowName());
            WindowRenamer().IsOpen(false);
            _renamerPressedEnter = false;
        }
    }

    // Method Description:
    // - This function stops people from duplicating the base profile, because
    //   it gets ~ ~ weird ~ ~ when they do. Remove when TODO GH#5047 is done.
    Profile TerminalPage::GetClosestProfileForDuplicationOfProfile(const Profile& profile) const noexcept
    {
        if (profile == _settings.ProfileDefaults())
        {
            return _settings.FindProfile(_currentWindowSettings().DefaultProfile());
        }
        return profile;
    }

    // Function Description:
    // - Helper to launch a new WT instance elevated. It'll do this by spawning
    //   a helper process, that will ask the shell to elevate the process for
    //   us. This might cause a UAC prompt. The elevation is performed on a
    //   background thread, as to not block the UI thread.
    // Arguments:
    // - newTerminalArgs: A NewTerminalArgs describing the terminal instance
    //   that should be spawned. The Profile should be filled in with the GUID
    //   of the profile we want to launch.
    // Return Value:
    // - <none>
    // Important: Don't take the param by reference, since we'll be doing work
    // on another thread.
    void TerminalPage::_OpenElevatedWT(NewTerminalArgs newTerminalArgs)
    {
        // BODGY
        //
        // We're going to construct the commandline we want, then toss it to a
        // helper process called `elevate-shim.exe` that happens to live next to
        // us. elevate-shim.exe will be the one to call ShellExecute with the
        // args that we want (to elevate the given profile).
        //
        // We can't be the one to call ShellExecute ourselves. ShellExecute
        // requires that the calling process stays alive until the child is
        // spawned. However, in the case of something like `wt -p
        // AlwaysElevateMe`, then the original WT will try to ShellExecute a new
        // wt.exe (elevated) and immediately exit, preventing ShellExecute from
        // successfully spawning the elevated WT.

        std::filesystem::path exePath = wil::GetModuleFileNameW<std::wstring>(nullptr);
        exePath.replace_filename(L"elevate-shim.exe");

        // Build the commandline to pass to wt for this set of NewTerminalArgs
        auto cmdline{
            fmt::format(FMT_COMPILE(L"new-tab {}"), newTerminalArgs.ToCommandline())
        };

        wil::unique_process_information pi;
        STARTUPINFOW si{};
        si.cb = sizeof(si);

        LOG_IF_WIN32_BOOL_FALSE(CreateProcessW(exePath.c_str(),
                                               cmdline.data(),
                                               nullptr,
                                               nullptr,
                                               FALSE,
                                               0,
                                               nullptr,
                                               nullptr,
                                               &si,
                                               &pi));

        // TODO: GH#8592 - It may be useful to pop a Toast here in the original
        // Terminal window informing the user that the tab was opened in a new
        // window.
    }

    // Method Description:
    // - If the requested settings want us to elevate this new terminal
    //   instance, and we're not currently elevated, then open the new terminal
    //   as an elevated instance (using _OpenElevatedWT). Does nothing if we're
    //   already elevated, or if the control settings don't want to be elevated.
    // Arguments:
    // - newTerminalArgs: The NewTerminalArgs for this terminal instance
    // - controlSettings: The constructed TerminalSettingsCreateResult for this Terminal instance
    // - profile: The Profile we're using to launch this Terminal instance
    // Return Value:
    // - true iff we tossed this request to an elevated window. Callers can use
    //   this result to early-return if needed.
    bool TerminalPage::_maybeElevate(const NewTerminalArgs& newTerminalArgs,
                                     const Settings::TerminalSettingsCreateResult& controlSettings,
                                     const Profile& profile)
    {
        // When duplicating a tab there aren't any newTerminalArgs.
        if (!newTerminalArgs)
        {
            return false;
        }

        const auto defaultSettings = controlSettings.DefaultSettings();

        // If we don't even want to elevate we can return early.
        // If we're already elevated we can also return, because it doesn't get any more elevated than that.
        if (!defaultSettings->Elevate() || IsRunningElevated())
        {
            return false;
        }

        // Manually set the Profile of the NewTerminalArgs to the guid we've
        // resolved to. If there was a profile in the NewTerminalArgs, this
        // will be that profile's GUID. If there wasn't, then we'll use
        // whatever the default profile's GUID is.
        newTerminalArgs.Profile(::Microsoft::Console::Utils::GuidToString(profile.Guid()));
        newTerminalArgs.StartingDirectory(_evaluatePathForCwd(defaultSettings->StartingDirectory()));
        _OpenElevatedWT(newTerminalArgs);
        return true;
    }

    // Method Description:
    // - Handles the change of connection state.
    // If the connection state is failure show information bar suggesting to configure termination behavior
    // (unless user asked not to show this message again)
    // Arguments:
    // - sender: the ICoreState instance containing the connection state
    // Return Value:
    // - <none>
    safe_void_coroutine TerminalPage::_ConnectionStateChangedHandler(const IInspectable& sender, const IInspectable& /*args*/)
    {
        if (const auto coreState{ sender.try_as<winrt::Microsoft::Terminal::Control::ICoreState>() })
        {
            const auto newConnectionState = coreState.ConnectionState();
            const auto weak = get_weak();
            co_await wil::resume_foreground(DispatcherQueue());
            const auto strong = weak.get();
            if (!strong)
            {
                co_return;
            }

            _adjustProcessPriorityThrottled->Run();

            if (newConnectionState == ConnectionState::Failed && !_IsMessageDismissed(InfoBarMessage::CloseOnExitInfo))
            {
                if (const auto infoBar = FindName(L"CloseOnExitInfoBar").try_as<MUX::Controls::InfoBar>())
                {
                    infoBar.IsOpen(true);
                }
            }
        }
    }

    // Method Description:
    // - Persists the user's choice not to show information bar guiding to configure termination behavior.
    // Then hides this information buffer.
    // Arguments:
    // - <none>
    // Return Value:
    // - <none>
    void TerminalPage::_CloseOnExitInfoDismissHandler(const IInspectable& /*sender*/, const IInspectable& /*args*/) const
    {
        _DismissMessage(InfoBarMessage::CloseOnExitInfo);
        if (const auto infoBar = FindName(L"CloseOnExitInfoBar").try_as<MUX::Controls::InfoBar>())
        {
            infoBar.IsOpen(false);
        }
    }

    // Method Description:
    // - Checks whether information bar message was dismissed earlier (in the application state)
    // Arguments:
    // - message: message to look for in the state
    // Return Value:
    // - true, if the message was dismissed
    bool TerminalPage::_IsMessageDismissed(const InfoBarMessage& message)
    {
        if (const auto dismissedMessages{ ApplicationState::SharedInstance().DismissedMessages() })
        {
            for (const auto& dismissedMessage : dismissedMessages)
            {
                if (dismissedMessage == message)
                {
                    return true;
                }
            }
        }
        return false;
    }

    // Method Description:
    // - Persists the user's choice to dismiss information bar message (in application state)
    // Arguments:
    // - message: message to dismiss
    // Return Value:
    // - <none>
    void TerminalPage::_DismissMessage(const InfoBarMessage& message)
    {
        const auto applicationState = ApplicationState::SharedInstance();
        std::vector<InfoBarMessage> messages;

        if (const auto values = applicationState.DismissedMessages())
        {
            messages.resize(values.Size());
            values.GetMany(0, messages);
        }

        if (std::none_of(messages.begin(), messages.end(), [&](const auto& m) { return m == message; }))
        {
            messages.emplace_back(message);
        }

        applicationState.DismissedMessages(std::move(messages));
    }

    void TerminalPage::_updateThemeColors()
    {
        if (_settings == nullptr)
        {
            return;
        }

        const auto theme = _settings.GlobalSettings().CurrentTheme(_currentWindowSettings());
        auto requestedTheme{ theme.RequestedTheme() };

        {
            _updatePaneResources(requestedTheme);

            for (const auto& tab : _tabs)
            {
                if (auto tabImpl{ _GetTabImpl(tab) })
                {
                    // The root pane will propagate the theme change to all its children.
                    if (const auto& rootPane{ tabImpl->GetRootPane() })
                    {
                        rootPane->UpdateResources(_paneResources);
                    }
                }
            }
        }

        const auto res = Application::Current().Resources();

        // Use our helper to lookup the theme-aware version of the resource.
        const auto tabViewBackgroundKey = winrt::box_value(L"TabViewBackground");
        const auto backgroundSolidBrush = ThemeLookup(res, requestedTheme, tabViewBackgroundKey).as<Media::SolidColorBrush>();

        til::color bgColor = backgroundSolidBrush.Color();

        Media::Brush terminalBrush{ nullptr };
        if (const auto tab{ _GetFocusedTabImpl() })
        {
            if (const auto& pane{ tab->GetActivePane() })
            {
                if (const auto& lastContent{ pane->GetLastFocusedContent() })
                {
                    terminalBrush = lastContent.BackgroundBrush();
                }
            }
        }
        WindowAcrylic(terminalBrush && terminalBrush.try_as<Media::AcrylicBrush>()); // the window blurs behind the focused pane's acrylic (#7)
        // GH#19604: Get the theme's tabRow color to use as the acrylic tint.
        const auto tabRowBg{ theme.TabRow() ? (_activated ? theme.TabRow().Background() :
                                                            theme.TabRow().UnfocusedBackground()) :
                                              ThemeColor{ nullptr } };

        if (_currentWindowSettings().UseAcrylicInTabRow() && (_activated || _currentWindowSettings().EnableUnfocusedAcrylic()))
        {
            if (tabRowBg)
            {
                bgColor = ThemeColor::ColorFromBrush(tabRowBg.Evaluate(res, terminalBrush, true));
            }

            const auto acrylicBrush = Media::AcrylicBrush();
            // WinUI 3's AcrylicBrush is in-app only (no BackgroundSource). Host/backdrop
            // acrylic comes from the window's SystemBackdrop instead.
            acrylicBrush.FallbackColor(bgColor);
            acrylicBrush.TintColor(bgColor);
            acrylicBrush.TintOpacity(0.5);

            TitlebarBrush(acrylicBrush);
        }
        else if (tabRowBg)
        {
            const auto themeBrush{ tabRowBg.Evaluate(res, terminalBrush, true) };
            bgColor = ThemeColor::ColorFromBrush(themeBrush);
            // If the tab content returned nullptr for the terminalBrush, we
            // _don't_ want to use it as the tab row background. We want to just
            // use the default tab row background.
            TitlebarBrush(themeBrush ? themeBrush : backgroundSolidBrush);
        }
        else
        {
            // Nothing was set in the theme - fall back to our original `TabViewBackground` color.
            TitlebarBrush(backgroundSolidBrush);
        }

        if (!_currentWindowSettings().ShowTabsInTitlebar())
        {
            _tabRow.Background(TitlebarBrush());
        }

        // The vertical tabs pane shares the title bar's material so the two
        // read as one surface. High Contrast always uses the system window color.
        if (const auto pane = VerticalTabsPane())
        {
            // One instance (agile, live values): AccessibilitySettings' factory isn't agile, so C++/WinRT doesn't
            // cache it, and this runs on every theme update.
            static const winrt::Windows::UI::ViewManagement::AccessibilitySettings accessibilitySettings;
            if (accessibilitySettings.HighContrast())
            {
                pane.Background(Application::Current().Resources().TryLookup(winrt::box_value(L"SystemColorWindowColorBrush")).try_as<winrt::Microsoft::UI::Xaml::Media::Brush>());
            }
            else
            {
                pane.Background(TitlebarBrush());
            }
            if (const auto strip = BottomTabsStrip())
            {
                strip.Background(pane.Background());
            }
        }

        // The built-in themes use a transparent tab row so Mica shows through.
        // Contrast decisions must be made against what is actually visible,
        // not transparent black, or Light mode gets white text on a light row.
        const til::color visibleRowColor = bgColor.layer_over(til::color{ backgroundSolidBrush.Color() });

        // Second: Update the colors of our individual TabViewItems. This
        // applies tab.background to the tabs via Tab::ThemeColor.
        //
        // Do this second, so that we already know the bgColor of the titlebar.
        {
            const auto tabBackground = theme.Tab() ? theme.Tab().Background() : nullptr;
            const auto tabUnfocusedBackground = theme.Tab() ? theme.Tab().UnfocusedBackground() : nullptr;
            for (const auto& tab : _tabs)
            {
                winrt::com_ptr<Tab> tabImpl;
                tabImpl.copy_from(winrt::get_self<Tab>(tab));
                tabImpl->ThemeColor(tabBackground, tabUnfocusedBackground, visibleRowColor);
            }
        }
        // Update the new tab button to have better contrast with the new color.
        // In theory, it would be convenient to also change these for the
        // inactive tabs as well, but we're leaving that as a follow up.
        _SetNewTabButtonColor(visibleRowColor, bgColor);

        // Third: the window frame. This is basically the same logic as the tab row background.
        // We'll set our `FrameBrush` property, for the window to later use.
        const auto windowTheme{ theme.Window() };
        if (auto windowFrame{ windowTheme ? (_activated ? windowTheme.Frame() :
                                                          windowTheme.UnfocusedFrame()) :
                                            ThemeColor{ nullptr } })
        {
            const auto themeBrush{ windowFrame.Evaluate(res, terminalBrush, true) };
            FrameBrush(themeBrush);
        }
        else
        {
            // Nothing was set in the theme - fall back to null. The window will
            // use that as an indication to use the default window frame.
            FrameBrush(nullptr);
        }
    }

    // Function Description:
    // - Attempts to load some XAML resources that Panes will need. This includes:
    //   * The Color they'll use for active Panes's borders - SystemAccentColor
    //   * The Brush they'll use for inactive Panes - TabViewBackground (to match the
    //     color of the titlebar)
    // Arguments:
    // - requestedTheme: this should be the currently active Theme for the app
    // Return Value:
    // - <none>
    void TerminalPage::_updatePaneResources(const winrt::Microsoft::UI::Xaml::ElementTheme& requestedTheme)
    {
        const auto res = Application::Current().Resources();
        const auto accentColorKey = winrt::box_value(L"SystemAccentColor");
        if (res.HasKey(accentColorKey))
        {
            const auto colorFromResources = ThemeLookup(res, requestedTheme, accentColorKey);
            // If SystemAccentColor is _not_ a Color for some reason, use
            // Transparent as the color, so we don't do this process again on
            // the next pane (by leaving s_focusedBorderBrush nullptr)
            auto actualColor = winrt::unbox_value_or<Color>(colorFromResources, StaticColors::Black);
            _paneResources.focusedBorderBrush = SolidColorBrush(actualColor);
        }
        else
        {
            // DON'T use Transparent here - if it's "Transparent", then it won't
            // be able to hittest for clicks, and then clicking on the border
            // will eat focus.
            _paneResources.focusedBorderBrush = SolidColorBrush{ StaticColors::Black };
        }

        const auto unfocusedBorderBrushKey = winrt::box_value(L"UnfocusedBorderBrush");
        if (res.HasKey(unfocusedBorderBrushKey))
        {
            // MAKE SURE TO USE ThemeLookup, so that we get the correct resource for
            // the requestedTheme, not just the value from the resources (which
            // might not respect the settings' requested theme)
            auto obj = ThemeLookup(res, requestedTheme, unfocusedBorderBrushKey);
            _paneResources.unfocusedBorderBrush = obj.try_as<winrt::Microsoft::UI::Xaml::Media::SolidColorBrush>();
        }
        else
        {
            // DON'T use Transparent here - if it's "Transparent", then it won't
            // be able to hittest for clicks, and then clicking on the border
            // will eat focus.
            _paneResources.unfocusedBorderBrush = SolidColorBrush{ StaticColors::Black };
        }

        const auto broadcastColorKey = winrt::box_value(L"BroadcastPaneBorderColor");
        if (res.HasKey(broadcastColorKey))
        {
            // MAKE SURE TO USE ThemeLookup
            auto obj = ThemeLookup(res, requestedTheme, broadcastColorKey);
            _paneResources.broadcastBorderBrush = obj.try_as<winrt::Microsoft::UI::Xaml::Media::SolidColorBrush>();
        }
        else
        {
            // DON'T use Transparent here - if it's "Transparent", then it won't
            // be able to hittest for clicks, and then clicking on the border
            // will eat focus.
            _paneResources.broadcastBorderBrush = SolidColorBrush{ StaticColors::Black };
        }
    }

    void TerminalPage::_adjustProcessPriority() const
    {
        // Windowing is single-threaded, so this will not cause a race condition.
        static uint64_t s_lastUpdateHash{ 0 };
        static bool s_supported{ true };

        if (!s_supported || !_hostingHwnd.has_value())
        {
            return;
        }

        std::array<HANDLE, 32> processes;
        auto it = processes.begin();
        const auto end = processes.end();

        auto&& appendFromControl = [&](auto&& control) {
            if (it == end)
            {
                return;
            }
            if (control)
            {
                if (const auto conn{ control.Connection() })
                {
                    if (const auto pty{ conn.try_as<winrt::Microsoft::Terminal::TerminalConnection::ConptyConnection>() })
                    {
                        if (const uint64_t process{ pty.RootProcessHandle() }; process != 0)
                        {
                            *it++ = reinterpret_cast<HANDLE>(process);
                        }
                    }
                }
            }
        };

        auto&& appendFromTab = [&](auto&& tabImpl) {
            if (const auto pane{ tabImpl->GetRootPane() })
            {
                pane->WalkTree([&](auto&& child) {
                    if (const auto& control{ child->GetTerminalControl() })
                    {
                        appendFromControl(control);
                    }
                });
            }
        };

        if (!_activated)
        {
            // When a window is out of focus, we want to attach all of the processes
            // under it to the window so they all go into the background at the same time.
            for (auto&& tab : _tabs)
            {
                if (auto tabImpl{ _GetTabImpl(tab) })
                {
                    appendFromTab(tabImpl);
                }
            }
        }
        else
        {
            // When a window is in focus, propagate our foreground boost (if we have one)
            // to current all panes in the current tab.
            if (auto tabImpl{ _GetFocusedTabImpl() })
            {
                appendFromTab(tabImpl);
            }
        }

        const auto count{ gsl::narrow_cast<DWORD>(it - processes.begin()) };
        const auto hash = til::hash((void*)processes.data(), count * sizeof(HANDLE));

        if (hash == s_lastUpdateHash)
        {
            return;
        }

        s_lastUpdateHash = hash;
        const auto hr = TerminalTrySetWindowAssociatedProcesses(_hostingHwnd.value(), count, count ? processes.data() : nullptr);

        if (S_FALSE == hr)
        {
            // Don't bother trying again or logging. The wrapper tells us it's unsupported.
            s_supported = false;
            return;
        }

        TraceLoggingWrite(
            g_hTerminalAppProvider,
            "CalledNewQoSAPI",
            TraceLoggingValue(reinterpret_cast<uintptr_t>(_hostingHwnd.value()), "hwnd"),
            TraceLoggingValue(count),
            TraceLoggingHResult(hr));
#ifdef _DEBUG
        OutputDebugStringW(fmt::format(FMT_COMPILE(L"Submitted {} processes to TerminalTrySetWindowAssociatedProcesses; return=0x{:08x}\n"), count, hr).c_str());
#endif
    }

    void TerminalPage::SetStartupShowWindowCommand(const uint32_t command) noexcept
    {
        _deferStartupFocus = command == SW_SHOWNOACTIVATE ||
                             command == SW_SHOWNA ||
                             command == SW_SHOWMINNOACTIVE;
    }

    void TerminalPage::WindowActivated(const bool activated)
    {
        // Stash if we're activated. Use that when we reload
        // the settings, change active panes, etc.
        _activated = activated;
        if (!activated)
        {
            // Alt+Tab: Alt's release goes to the next window.
            AltKeyReleased();
        }
        if (activated && std::exchange(_deferStartupFocus, false))
        {
            const auto xamlRoot = XamlRoot();
            const bool overlayOpen = _commandPaletteIs(Visibility::Visible) ||
                                     _suggestionsControlIs(Visibility::Visible) ||
                                     (xamlRoot && VisualTreeHelper::GetOpenPopupsForXamlRoot(xamlRoot).Size() > 0);
            if (!overlayOpen)
            {
                if (const auto tab{ _GetFocusedTabImpl() })
                {
                    tab->Focus(FocusState::Programmatic);
                    if (!tab->GetActiveTerminalControl())
                    {
                        if (const auto content{ tab->GetActiveContent() })
                        {
                            content.Focus(FocusState::Programmatic);
                        }
                    }
                }
            }
        }
        _updateThemeColors();

        // Quiet chrome: an inactive window dims its tab row while the backdrop
        // falls back to a solid fill.
        if (_tabRow)
        {
            _tabRow.Opacity(activated ? 1.0 : 0.8);
        }

        _adjustProcessPriorityThrottled->Run();

        if (const auto& tab{ _GetFocusedTabImpl() })
        {
            if (tab->TabStatus().IsInputBroadcastActive())
            {
                tab->GetRootPane()->WalkTree([activated](const auto& p) {
                    if (const auto& control{ p->GetTerminalControl() })
                    {
                        control.CursorVisibility(activated ?
                                                     Microsoft::Terminal::Control::CursorDisplayState::Shown :
                                                     Microsoft::Terminal::Control::CursorDisplayState::Default);
                    }
                });
            }
        }
    }

    safe_void_coroutine TerminalPage::_ControlCompletionsChangedHandler(const IInspectable sender,
                                                                        const CompletionsChangedEventArgs args)
    {
        // This won't even get hit if the velocity flag is disabled - we gate
        // registering for the event based off of
        // Feature_ShellCompletions::IsEnabled back in _RegisterTerminalEvents

        // User must explicitly opt-in on Preview builds
        if (!_currentWindowSettings().EnableShellCompletionMenu())
        {
            co_return;
        }

        // Parse the json string into a collection of actions
        try
        {
            auto commandsCollection = Command::ParsePowerShellMenuComplete(args.MenuJson(),
                                                                           args.ReplacementLength());

            auto weakThis{ get_weak() };
            DispatcherQueue().TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Normal, [weakThis, commandsCollection, sender]() {
                // On the UI thread...
                if (const auto& page{ weakThis.get() })
                {
                    // Open the Suggestions UI with the commands from the control
                    page->_OpenSuggestions(sender.try_as<TermControl>(), commandsCollection, SuggestionsMode::Menu, L"");
                }
            });
        }
        CATCH_LOG();
    }

    void TerminalPage::_OpenSuggestions(
        const TermControl& sender,
        IVector<Command> commandsCollection,
        winrt::TerminalApp::SuggestionsMode mode,
        winrt::hstring filterText)

    {
        // ON THE UI THREAD
        assert(DispatcherQueue().HasThreadAccess());

        if (commandsCollection == nullptr)
        {
            return;
        }
        if (commandsCollection.Size() == 0)
        {
            if (const auto p = SuggestionsElement())
            {
                p.Visibility(Visibility::Collapsed);
            }
            return;
        }

        const auto& control{ sender ? sender : _GetActiveControl() };
        if (!control)
        {
            return;
        }

        const auto& sxnUi{ LoadSuggestionsUI() };

        const auto characterSize{ control.CharacterDimensions() };
        // This is in control-relative space. We'll need to convert it to page-relative space.
        const auto cursorPos{ control.CursorPositionInDips() };
        const auto controlTransform = control.TransformToVisual(this->Root());
        const auto realCursorPos{ controlTransform.TransformPoint({ cursorPos.X, cursorPos.Y }) }; // == controlTransform + cursorPos
        const winrt::Windows::Foundation::Size windowDimensions{ gsl::narrow_cast<float>(ActualWidth()), gsl::narrow_cast<float>(ActualHeight()) };

        sxnUi.Open(mode,
                   commandsCollection,
                   filterText,
                   realCursorPos,
                   windowDimensions,
                   characterSize.Height);
    }

    void TerminalPage::_PopulateContextMenu(const TermControl& control,
                                            const MUX::Controls::CommandBarFlyout& menu,
                                            const bool withSelection)
    {
        // withSelection can be used to add actions that only appear if there's
        // selected text, like "search the web"

        if (!control || !menu)
        {
            return;
        }

        // Helper lambda for dispatching an ActionAndArgs onto the
        // ShortcutActionDispatch. Used below to wire up each menu entry to the
        // respective action.

        auto weak = get_weak();
        auto makeCallback = [weak](const ActionAndArgs& actionAndArgs) {
            return [weak, actionAndArgs](auto&&, auto&&) {
                if (auto page{ weak.get() })
                {
                    page->_actionDispatch->DoAction(actionAndArgs);
                }
            };
        };

        auto makeItem = [&makeCallback](const winrt::hstring& label,
                                        const winrt::hstring& icon,
                                        const auto& action,
                                        auto& targetMenu) {
            AppBarButton button{};

            if (!icon.empty())
            {
                auto iconElement = UI::IconPathConverter::IconWUX(icon);
                Automation::AutomationProperties::SetAccessibilityView(iconElement, Automation::Peers::AccessibilityView::Raw);
                button.Icon(iconElement);
            }

            button.Label(label);
            button.Click(makeCallback(action));
            targetMenu.SecondaryCommands().Append(button);
        };

        auto makeMenuItem = [](const winrt::hstring& label,
                               const winrt::hstring& icon,
                               const auto& subMenu,
                               auto& targetMenu) {
            AppBarButton button{};

            if (!icon.empty())
            {
                auto iconElement = UI::IconPathConverter::IconWUX(icon);
                Automation::AutomationProperties::SetAccessibilityView(iconElement, Automation::Peers::AccessibilityView::Raw);
                button.Icon(iconElement);
            }

            button.Label(label);
            button.Flyout(subMenu);
            targetMenu.SecondaryCommands().Append(button);
        };

        auto makeContextItem = [&makeCallback](const winrt::hstring& label,
                                               const winrt::hstring& icon,
                                               const winrt::hstring& tooltip,
                                               const auto& action,
                                               const auto& subMenu,
                                               auto& targetMenu) {
            AppBarButton button{};

            if (!icon.empty())
            {
                auto iconElement = UI::IconPathConverter::IconWUX(icon);
                Automation::AutomationProperties::SetAccessibilityView(iconElement, Automation::Peers::AccessibilityView::Raw);
                button.Icon(iconElement);
            }

            button.Label(label);
            button.Click(makeCallback(action));
            WUX::Controls::ToolTipService::SetToolTip(button, box_value(tooltip));
            button.ContextFlyout(subMenu);
            targetMenu.SecondaryCommands().Append(button);
        };

        const auto focusedProfile = _GetFocusedTabImpl()->GetFocusedProfile();
        auto separatorItem = AppBarSeparator{};
        auto activeProfiles = _settings.ActiveProfiles();
        auto activeProfileCount = gsl::narrow_cast<int>(activeProfiles.Size());
        MUX::Controls::CommandBarFlyout splitPaneMenu{};

        // Wire up each item to the action that should be performed. By actually
        // connecting these to actions, we ensure the implementation is
        // consistent. This also leaves room for customizing this menu with
        // actions in the future.

        makeItem(RS_(L"DuplicateTabText"), L"\xF5ED", ActionAndArgs{ ShortcutAction::DuplicateTab, nullptr }, menu);

        const auto focusedProfileName = focusedProfile.Name();
        const auto focusedProfileIcon = focusedProfile.Icon().Resolved();
        const auto splitPaneDuplicateText = RS_(L"SplitPaneDuplicateText") + L" " + focusedProfileName; // SplitPaneDuplicateText

        const auto splitPaneRightText = RS_(L"SplitPaneRightText");
        const auto splitPaneDownText = RS_(L"SplitPaneDownText");
        const auto splitPaneUpText = RS_(L"SplitPaneUpText");
        const auto splitPaneLeftText = RS_(L"SplitPaneLeftText");
        const auto splitPaneToolTipText = RS_(L"SplitPaneToolTipText");

        MUX::Controls::CommandBarFlyout splitPaneContextMenu{};
        makeItem(splitPaneRightText, focusedProfileIcon, ActionAndArgs{ ShortcutAction::SplitPane, SplitPaneArgs{ SplitType::Duplicate, SplitDirection::Right, .5, nullptr } }, splitPaneContextMenu);
        makeItem(splitPaneDownText, focusedProfileIcon, ActionAndArgs{ ShortcutAction::SplitPane, SplitPaneArgs{ SplitType::Duplicate, SplitDirection::Down, .5, nullptr } }, splitPaneContextMenu);
        makeItem(splitPaneUpText, focusedProfileIcon, ActionAndArgs{ ShortcutAction::SplitPane, SplitPaneArgs{ SplitType::Duplicate, SplitDirection::Up, .5, nullptr } }, splitPaneContextMenu);
        makeItem(splitPaneLeftText, focusedProfileIcon, ActionAndArgs{ ShortcutAction::SplitPane, SplitPaneArgs{ SplitType::Duplicate, SplitDirection::Left, .5, nullptr } }, splitPaneContextMenu);

        makeContextItem(splitPaneDuplicateText, focusedProfileIcon, splitPaneToolTipText, ActionAndArgs{ ShortcutAction::SplitPane, SplitPaneArgs{ SplitType::Duplicate, SplitDirection::Automatic, .5, nullptr } }, splitPaneContextMenu, splitPaneMenu);

        // add menu separator
        const auto separatorAutoItem = AppBarSeparator{};

        splitPaneMenu.SecondaryCommands().Append(separatorAutoItem);

        for (auto profileIndex = 0; profileIndex < activeProfileCount; profileIndex++)
        {
            const auto profile = activeProfiles.GetAt(profileIndex);
            const auto profileName = profile.Name();
            const auto profileIcon = profile.Icon().Resolved();

            NewTerminalArgs args{};
            args.Profile(profileName);

            MUX::Controls::CommandBarFlyout splitPaneContextMenu{};
            makeItem(splitPaneRightText, profileIcon, ActionAndArgs{ ShortcutAction::SplitPane, SplitPaneArgs{ SplitType::Manual, SplitDirection::Right, .5, args } }, splitPaneContextMenu);
            makeItem(splitPaneDownText, profileIcon, ActionAndArgs{ ShortcutAction::SplitPane, SplitPaneArgs{ SplitType::Manual, SplitDirection::Down, .5, args } }, splitPaneContextMenu);
            makeItem(splitPaneUpText, profileIcon, ActionAndArgs{ ShortcutAction::SplitPane, SplitPaneArgs{ SplitType::Manual, SplitDirection::Up, .5, args } }, splitPaneContextMenu);
            makeItem(splitPaneLeftText, profileIcon, ActionAndArgs{ ShortcutAction::SplitPane, SplitPaneArgs{ SplitType::Manual, SplitDirection::Left, .5, args } }, splitPaneContextMenu);

            makeContextItem(profileName, profileIcon, splitPaneToolTipText, ActionAndArgs{ ShortcutAction::SplitPane, SplitPaneArgs{ SplitType::Manual, SplitDirection::Automatic, .5, args } }, splitPaneContextMenu, splitPaneMenu);
        }

        makeMenuItem(RS_(L"SplitPaneText"), L"\xF246", splitPaneMenu, menu);

        // Only wire up "Close Pane" if there's multiple panes.
        if (_GetFocusedTabImpl()->GetLeafPaneCount() > 1)
        {
            MUX::Controls::CommandBarFlyout swapPaneMenu{};
            const auto rootPane = _GetFocusedTabImpl()->GetRootPane();
            const auto mruPanes = _GetFocusedTabImpl()->GetMruPanes();
            auto activePane = _GetFocusedTabImpl()->GetActivePane();
            rootPane->WalkTree([&](auto p) {
                if (const auto& c{ p->GetTerminalControl() })
                {
                    if (c == control)
                    {
                        activePane = p;
                    }
                }
            });

            if (auto neighbor = rootPane->NavigateDirection(activePane, FocusDirection::Down, mruPanes))
            {
                makeItem(RS_(L"SwapPaneDownText"), neighbor->GetProfile().Icon().Resolved(), ActionAndArgs{ ShortcutAction::SwapPane, SwapPaneArgs{ FocusDirection::Down } }, swapPaneMenu);
            }

            if (auto neighbor = rootPane->NavigateDirection(activePane, FocusDirection::Right, mruPanes))
            {
                makeItem(RS_(L"SwapPaneRightText"), neighbor->GetProfile().Icon().Resolved(), ActionAndArgs{ ShortcutAction::SwapPane, SwapPaneArgs{ FocusDirection::Right } }, swapPaneMenu);
            }

            if (auto neighbor = rootPane->NavigateDirection(activePane, FocusDirection::Up, mruPanes))
            {
                makeItem(RS_(L"SwapPaneUpText"), neighbor->GetProfile().Icon().Resolved(), ActionAndArgs{ ShortcutAction::SwapPane, SwapPaneArgs{ FocusDirection::Up } }, swapPaneMenu);
            }

            if (auto neighbor = rootPane->NavigateDirection(activePane, FocusDirection::Left, mruPanes))
            {
                makeItem(RS_(L"SwapPaneLeftText"), neighbor->GetProfile().Icon().Resolved(), ActionAndArgs{ ShortcutAction::SwapPane, SwapPaneArgs{ FocusDirection::Left } }, swapPaneMenu);
            }

            makeMenuItem(RS_(L"SwapPaneText"), L"\xF1CB", swapPaneMenu, menu);

            makeItem(RS_(L"TogglePaneZoomText"), L"\xE8A3", ActionAndArgs{ ShortcutAction::TogglePaneZoom, nullptr }, menu);
            makeItem(RS_(L"CloseOtherPanesText"), L"\xE89F", ActionAndArgs{ ShortcutAction::CloseOtherPanes, nullptr }, menu);
            makeItem(RS_(L"PaneClose"), L"\xE89F", ActionAndArgs{ ShortcutAction::ClosePane, nullptr }, menu);
        }

        if (control.ConnectionState() >= ConnectionState::Closed)
        {
            makeItem(RS_(L"RestartConnectionText"), L"\xE72C", ActionAndArgs{ ShortcutAction::RestartConnection, nullptr }, menu);
        }

        if (withSelection)
        {
            makeItem(RS_(L"SearchWebText"), L"\xF6FA", ActionAndArgs{ ShortcutAction::SearchForText, nullptr }, menu);
        }

        makeItem(RS_(L"TabClose"), L"\xE711", ActionAndArgs{ ShortcutAction::CloseTab, CloseTabArgs{ _GetFocusedTabIndex().value() } }, menu);
    }

    void TerminalPage::_PopulateQuickFixMenu(const TermControl& control,
                                             const Controls::MenuFlyout& menu)
    {
        if (!control || !menu)
        {
            return;
        }

        // Helper lambda for dispatching a SendInput ActionAndArgs onto the
        // ShortcutActionDispatch. Used below to wire up each menu entry to the
        // respective action. Then clear the quick fix menu.
        auto weak = get_weak();
        auto makeCallback = [weak](const hstring& suggestion) {
            return [weak, suggestion](auto&&, auto&&) {
                if (auto page{ weak.get() })
                {
                    const auto actionAndArgs = ActionAndArgs{ ShortcutAction::SendInput, SendInputArgs{ hstring{ L"\u0003" } + suggestion } };
                    page->_actionDispatch->DoAction(actionAndArgs);
                    if (auto ctrl = page->_GetActiveControl())
                    {
                        ctrl.ClearQuickFix();
                    }

                    TraceLoggingWrite(
                        g_hTerminalAppProvider,
                        "QuickFixSuggestionUsed",
                        TraceLoggingDescription("Event emitted when a winget suggestion from is used"),
                        TraceLoggingValue("QuickFixMenu", "Source"),
                        TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
                        TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));
                }
            };
        };

        // Wire up each item to the action that should be performed. By actually
        // connecting these to actions, we ensure the implementation is
        // consistent. This also leaves room for customizing this menu with
        // actions in the future.

        menu.Items().Clear();
        const auto quickFixes = control.CommandHistory().QuickFixes();
        for (const auto& qf : quickFixes)
        {
            MenuFlyoutItem item{};

            auto iconElement = UI::IconPathConverter::IconWUX(L"\ue74c");
            Automation::AutomationProperties::SetAccessibilityView(iconElement, Automation::Peers::AccessibilityView::Raw);
            item.Icon(iconElement);

            item.Text(qf);
            item.Click(makeCallback(qf));
            ToolTipService::SetToolTip(item, box_value(qf));
            menu.Items().Append(item);
        }
    }

    // Rebuild the workspace flyout contents. Called every time the flyout opens
    // so it reflects the current set of persisted workspaces.
    void TerminalPage::_PopulateWorkspaceFlyout()
    {
        if (!_workspaceFlyout)
        {
            return;
        }

        _workspaceFlyout.Items().Clear();

        // --- "Name / Rename this window" ---
        {
            MenuFlyoutItem item{};
            item.Text(_WindowProperties.WindowName().empty() ? RS_(L"NameThisWindowMenuItem") : RS_(L"RenameThisWindowMenuItem"));

            auto iconElement = UI::IconPathConverter::IconWUX(L"\uE8AC"); // Rename glyph
            Automation::AutomationProperties::SetAccessibilityView(iconElement, Automation::Peers::AccessibilityView::Raw);
            item.Icon(iconElement);

            item.Click([weakThis{ get_weak() }](auto&&, auto&&) {
                if (auto page{ weakThis.get() })
                {
                    page->_actionDispatch->DoAction(ActionAndArgs{ ShortcutAction::OpenWindowRenamer, nullptr });
                }
            });
            _workspaceFlyout.Items().Append(item);
        }

        // --- Gather open window info first so we can filter workspaces ---
        const auto windowListReq{ winrt::make<WindowListRequest>() };
        RequestWindowList.raise(*this, windowListReq);
        const auto windowEntries = windowListReq.Entries();

        std::set<winrt::hstring> openWindowNames;
        if (windowEntries)
        {
            for (const auto& entry : windowEntries)
            {
                const auto& name = entry.Name();
                if (!name.empty())
                {
                    openWindowNames.emplace(name);
                }
            }
        }

        // --- Saved workspaces section (only those not currently open) ---
        // Collect workspace names that aren't currently open so we can show
        // them both as top-level "open" items and inside the delete sub-menu.
        const auto workspaces = ApplicationState::SharedInstance().AllPersistedWorkspaces();
        if (workspaces && workspaces.Size() > 0)
        {
            bool addedSeparator = false;

            for (const auto& pair : workspaces)
            {
                const auto name = pair.Key();

                // Skip workspaces that correspond to a currently-open window.
                if (openWindowNames.contains(name))
                {
                    continue;
                }

                if (!addedSeparator)
                {
                    _workspaceFlyout.Items().Append(MenuFlyoutSeparator{});
                    addedSeparator = true;
                }

                MenuFlyoutItem item{};
                item.Text(name);

                auto iconElement = UI::IconPathConverter::IconWUX(L"\uE8F1"); // SwitchApps glyph
                Automation::AutomationProperties::SetAccessibilityView(iconElement, Automation::Peers::AccessibilityView::Raw);
                item.Icon(iconElement);

                item.Click([weakThis{ get_weak() }, name](auto&&, auto&&) {
                    if (auto page{ weakThis.get() })
                    {
                        page->_OpenWorkspaceWindow(name);
                    }
                });

                // Right-click to delete: attach a context flyout with a
                // "Delete workspace?" item that opens a confirmation dialog.
                {
                    WUX::Controls::MenuFlyout deleteFlyout{};
                    deleteFlyout.Placement(WUX::Controls::Primitives::FlyoutPlacementMode::BottomEdgeAlignedRight);

                    WUX::Controls::MenuFlyoutItem deleteItem{};
                    deleteItem.Text(RS_(L"DeleteWorkspaceMenuItem"));

                    auto trashIcon = UI::IconPathConverter::IconWUX(L"\xE74D"); // Delete  glyph

                    deleteItem.Click([weakThis{ get_weak() }, name](auto&&, auto&&) -> safe_void_coroutine {
                        auto page{ weakThis.get() };
                        if (!page)
                        {
                            co_return;
                        }

                        // Build and show a confirmation ContentDialog.
                        ContentDialog dialog{};
                        dialog.Title(winrt::box_value(winrt::hstring{ RS_fmt(L"ConfirmDeleteWorkspaceTitle", name) }));
                        dialog.Content(winrt::box_value(winrt::hstring{ RS_fmt(L"ConfirmDeleteWorkspaceBody", name) }));
                        dialog.PrimaryButtonText(RS_(L"ConfirmDeleteWorkspaceDelete"));
                        dialog.CloseButtonText(RS_(L"ConfirmDeleteWorkspaceCancel"));
                        dialog.DefaultButton(ContentDialogButton::Close);

                        if (auto presenter{ page->_dialogPresenter.get() })
                        {
                            const auto result = co_await presenter.ShowDialog(dialog);
                            // Re-check after co_await
                            page = weakThis.get();
                            if (!page)
                            {
                                co_return;
                            }
                            if (result == ContentDialogResult::Primary)
                            {
                                ApplicationState::SharedInstance().RemoveWorkspace(name);
                                page->_PopulateWorkspaceFlyout();
                            }
                        }
                    });

                    deleteFlyout.Items().Append(deleteItem);
                    WUX::Controls::Primitives::FlyoutBase::SetAttachedFlyout(item, deleteFlyout);
                    item.ContextRequested([item](auto&&, auto&&) {
                        WUX::Controls::Primitives::FlyoutBase::ShowAttachedFlyout(item);
                    });
                }

                _workspaceFlyout.Items().Append(item);
            }
        }

        // --- Open windows section ---
        if (windowEntries && windowEntries.Size() > 0)
        {
            _workspaceFlyout.Items().Append(MenuFlyoutSeparator{});

            const auto thisWindowId = _WindowProperties.WindowId();

            for (const auto& entry : windowEntries)
            {
                const auto id = entry.Id();
                const auto& name = entry.Name();

                winrt::hstring displayText;
                if (name.empty())
                {
                    displayText = winrt::hstring{ RS_fmt(L"WindowListUnnamedEntry", id) };
                }
                else
                {
                    displayText = winrt::hstring{ fmt::format(FMT_COMPILE(L"#{}: {}"), id, name) };
                }

                MenuFlyoutItem item{};
                item.Text(displayText);

                if (id == thisWindowId)
                {
                    auto iconElement = UI::IconPathConverter::IconWUX(L"\uE73E"); // CheckMark glyph
                    Automation::AutomationProperties::SetAccessibilityView(iconElement, Automation::Peers::AccessibilityView::Raw);
                    item.Icon(iconElement);
                    item.IsEnabled(false);
                }
                else
                {
                    auto iconElement = UI::IconPathConverter::IconWUX(L"\uE737"); // ChromeRestore glyph
                    Automation::AutomationProperties::SetAccessibilityView(iconElement, Automation::Peers::AccessibilityView::Raw);
                    item.Icon(iconElement);

                    item.Click([weakThis{ get_weak() }, id](auto&&, auto&&) {
                        if (auto page{ weakThis.get() })
                        {
                            page->SummonWindowByIdRequested.raise(*page, winrt::make<SummonWindowByIdRequestedArgs>(id));
                        }
                    });
                }

                _workspaceFlyout.Items().Append(item);
            }
        }

        _workspaceFlyout.Items().Append(MenuFlyoutSeparator{});

        MenuFlyoutItem newWindowItem{};
        newWindowItem.Text(RS_(L"NewWindowMenuItem"));

        auto newWindowIcon = UI::IconPathConverter::IconWUX(L"\uE78B");
        Automation::AutomationProperties::SetAccessibilityView(newWindowIcon, Automation::Peers::AccessibilityView::Raw);
        newWindowItem.Icon(newWindowIcon);

        newWindowItem.Click([weakThis{ get_weak() }](auto&&, auto&&) {
            if (auto page{ weakThis.get() })
            {
                page->_actionDispatch->DoAction(ActionAndArgs{ ShortcutAction::NewWindow, nullptr });
            }
        });
        _workspaceFlyout.Items().Append(newWindowItem);
    }

    // Handler for our WindowProperties's PropertyChanged event. We'll use this
    // to pop the "Identify Window" toast when the user renames our window.
    void TerminalPage::_windowPropertyChanged(const IInspectable& /*sender*/, const WUX::Data::PropertyChangedEventArgs& args)
    {
        if (args.PropertyName() != L"WindowName")
        {
            return;
        }

        // Keep the workspace dropdown label in sync with the window name.
        // Use raw WindowName() so clearing the name hides the text.
        _tabRow.WorkspaceName(_WindowProperties.WindowName());

        // DON'T display the confirmation if this is the name we were
        // given on startup!
        if (_startupState == StartupState::Initialized)
        {
            IdentifyWindow();
        }
    }

    void TerminalPage::_onTabDragStarting(const winrt::Microsoft::UI::Xaml::Controls::TabView&,
                                          const winrt::Microsoft::UI::Xaml::Controls::TabViewTabDragStartingEventArgs& e)
    {
        // Get the tab impl from this event.
        const auto eventTab = e.Tab();
        const auto tabBase = _GetTabByTabViewItem(eventTab);
        winrt::com_ptr<Tab> tabImpl;
        tabImpl.copy_from(winrt::get_self<Tab>(tabBase));
        if (tabImpl)
        {
            // First: stash the tab we started dragging.
            // We're going to be asked for this.
            _stashed.draggedTab = tabImpl;

            // Stash the offset from where we started the drag to the
            // tab's origin. We'll use that offset in the future to help
            // position the dropped window.
            const auto inverseScale = 1.0f / static_cast<float>(eventTab.XamlRoot().RasterizationScale());
            POINT cursorPos;
            GetCursorPos(&cursorPos);
            ScreenToClient(*_hostingHwnd, &cursorPos);
            _stashed.dragOffset.X = cursorPos.x * inverseScale;
            _stashed.dragOffset.Y = cursorPos.y * inverseScale;

            // Into the DataPackage, let's stash our own window ID.
            const auto id{ _WindowProperties.WindowId() };

            // Get our PID
            const auto pid{ GetCurrentProcessId() };

            e.Data().Properties().Insert(L"windowId", winrt::box_value(id));
            e.Data().Properties().Insert(L"pid", winrt::box_value<uint32_t>(pid));
            e.Data().RequestedOperation(DataPackageOperation::Move);

            // The next thing that will happen:
            //  * Another TerminalPage will get a TabStripDragOver, then get a
            //    TabStripDrop
            //    * This will be handled by the _other_ page asking the monarch
            //      to ask us to send our content to them.
            //  * We'll get a TabDroppedOutside to indicate that this tab was
            //    dropped _not_ on a TabView.
            //    * This will be handled by _onTabDroppedOutside, which will
            //      raise a MoveContent (to a new window) event.
        }
    }

    void TerminalPage::_onTabStripDragOver(const winrt::Windows::Foundation::IInspectable& /*sender*/,
                                           const winrt::Microsoft::UI::Xaml::DragEventArgs& e)
    {
        // We must mark that we can accept the drag/drop. The system will never
        // call TabStripDrop on us if we don't indicate that we're willing.
        const auto& props{ e.DataView().Properties() };
        if (props.HasKey(L"windowId") &&
            props.HasKey(L"pid") &&
            (winrt::unbox_value_or<uint32_t>(props.TryLookup(L"pid"), 0u) == GetCurrentProcessId()))
        {
            e.AcceptedOperation(DataPackageOperation::Move);
        }

        // You may think to yourself, this is a great place to increase the
        // width of the TabView artificially, to make room for the new tab item.
        // However, we'll never get a message that the tab left the tab view
        // (without being dropped). So there's no good way to resize back down.
    }

    // Method Description:
    // - Called on the TARGET of a tab drag/drop. We'll unpack the DataPackage
    //   to find who the tab came from. We'll then ask the Monarch to ask the
    //   sender to move that tab to us.
    void TerminalPage::_onTabStripDrop(winrt::Windows::Foundation::IInspectable /*sender*/,
                                       winrt::Microsoft::UI::Xaml::DragEventArgs e)
    {
        // Get the PID and make sure it is the same as ours.
        if (const auto& pidObj{ e.DataView().Properties().TryLookup(L"pid") })
        {
            const auto pid{ winrt::unbox_value_or<uint32_t>(pidObj, 0u) };
            if (pid != GetCurrentProcessId())
            {
                // The PID doesn't match ours. We can't handle this drop.
                return;
            }
        }
        else
        {
            // No PID? We can't handle this drop. Bail.
            return;
        }

        const auto& windowIdObj{ e.DataView().Properties().TryLookup(L"windowId") };
        if (windowIdObj == nullptr)
        {
            // No windowId? Bail.
            return;
        }
        const uint64_t src{ winrt::unbox_value<uint64_t>(windowIdObj) };

        // Figure out where in the tab strip we're dropping this tab. Add that
        // index to the request. This is largely taken from the WinUI sample
        // app.

        // First we need to get the position in the List to drop to
        auto index = -1;

        // Determine which items in the list our pointer is between.
        for (auto i = 0u; i < _tabView.TabItems().Size(); i++)
        {
            if (const auto& item{ _tabView.ContainerFromIndex(i).try_as<winrt::MUX::Controls::TabViewItem>() })
            {
                const auto posX{ e.GetPosition(item).X }; // The point of the drop, relative to the tab
                const auto itemWidth{ item.ActualWidth() }; // The right of the tab
                // If the drag point is on the left half of the tab, then insert here.
                if (posX < itemWidth / 2)
                {
                    index = i;
                    break;
                }
            }
        }

        // `this` is safe to use
        const auto request = winrt::make_self<RequestReceiveContentArgs>(src, _WindowProperties.WindowId(), index);

        // This will go up to the monarch, who will then dispatch the request
        // back down to the source TerminalPage, who will then perform a
        // RequestMoveContent to move their tab to us.
        RequestReceiveContent.raise(*this, *request);
    }

    // Method Description:
    // - This is called on the drag/drop SOURCE TerminalPage, when the monarch has
    //   requested that we send our tab to another window. We'll need to
    //   serialize the tab, and send it to the monarch, who will then send it to
    //   the destination window.
    // - Fortunately, sending the tab is basically just a MoveTab action, so we
    //   can largely reuse that.
    void TerminalPage::SendContentToOther(winrt::TerminalApp::RequestReceiveContentArgs args)
    {
        // validate that we're the source window of the tab in this request
        if (args.SourceWindow() != _WindowProperties.WindowId())
        {
            return;
        }
        if (!_stashed.draggedTab)
        {
            return;
        }

        if (_stashed.listDragActive)
        {
            // Still inside the vertical list's DoDragDrop on this thread: don't
            // tear down the dragged item (or this window) under it. Finish the
            // move from DragItemsCompleted instead.
            _stashed.pendingSend = std::pair{ args.TargetWindow(), args.TabIndex() };
            return;
        }

        _sendDraggedTabToWindow(winrt::to_hstring(args.TargetWindow()), args.TabIndex(), std::nullopt);
    }

    void TerminalPage::_onTabDroppedOutside(winrt::IInspectable /*sender*/,
                                            winrt::MUX::Controls::TabViewTabDroppedOutsideEventArgs /*e*/)
    {
        // Get the current cursor position in screen DIPs (WinUI 3 has no CoreWindow).
        POINT cursor{};
        GetCursorPos(&cursor);
        const auto cursorScale = XamlRoot() ? static_cast<float>(XamlRoot().RasterizationScale()) : 1.0f;
        const winrt::Windows::Foundation::Point pointerPoint{ cursor.x / cursorScale, cursor.y / cursorScale };

        // This is called when a tab FROM OUR WINDOW was dropped outside the
        // tabview. We already know which tab was being dragged. We'll just
        // invoke a moveTab action with the target window being -1. That will
        // force the creation of a new window.

        TearOutLog::Log("page TabDroppedOutside window=%llu cursor=%ld,%ld hasDraggedTab=%d", static_cast<unsigned long long>(_WindowProperties.WindowId()), cursor.x, cursor.y, _stashed.draggedTab ? 1 : 0);
        if (!_stashed.draggedTab)
        {
            return;
        }

        // We need to convert the pointer point to a point that we can use
        // to position the new window. We'll use the drag offset from before
        // so that the tab in the new window is positioned so that it's
        // basically still directly under the cursor.

        // -1 is the magic number for "new window"
        // 0 as the tab index, because we don't care. It's making a new window. It'll be the only tab.
        const winrt::Windows::Foundation::Point adjusted = {
            pointerPoint.X - _stashed.dragOffset.X,
            pointerPoint.Y - _stashed.dragOffset.Y,
        };
        _sendDraggedTabToWindow(winrt::hstring{ L"-1" }, 0, adjusted);
    }

    void TerminalPage::_sendDraggedTabToWindow(const winrt::hstring& windowId,
                                               const uint32_t tabIndex,
                                               std::optional<winrt::Windows::Foundation::Point> dragPoint)
    {
        TearOutLog::Log("page sendDraggedTabToWindow from=%llu to=%ls index=%u tabsBefore=%u", static_cast<unsigned long long>(_WindowProperties.WindowId()), windowId.c_str(), tabIndex, _tabs.Size());
        auto startupActions = _stashed.draggedTab->BuildStartupActions(BuildStartupKind::Content);
        _DetachTabFromWindow(_stashed.draggedTab);

        _MoveContent(std::move(startupActions), windowId, tabIndex, dragPoint);
        // _RemoveTab will make sure to null out the _stashed.draggedTab
        _RemoveTab(*_stashed.draggedTab);
    }

    static winrt::Microsoft::UI::Xaml::FrameworkElement _findDescendantByName(const winrt::Microsoft::UI::Xaml::DependencyObject& root, const std::wstring_view name)
    {
        const auto count = VisualTreeHelper::GetChildrenCount(root);
        for (int32_t i = 0; i < count; ++i)
        {
            const auto child = VisualTreeHelper::GetChild(root, i);
            if (const auto fe = child.try_as<FrameworkElement>(); fe && fe.Name() == name)
            {
                return fe;
            }
            if (auto found = _findDescendantByName(child, name))
            {
                return found;
            }
        }
        return nullptr;
    }

    // Method Description:
    // - Applies the "useVerticalTabs" setting: shows the vertical tabs pane and
    //   hides the TabView's own tab strip (its header and new tab button stay
    //   in the title bar), or the reverse.
    void TerminalPage::_ApplyVerticalTabsSetting()
    {
        // "tabsPosition" left, right and bottom are full-bleed: the tabs run
        // along that edge of the window, and the title bar goes away. The
        // sidebars use the vertical tabs pane; the bottom has its own strip.
        const auto position = _tabsPositionOverride.value_or(_currentWindowSettings().TabsPosition());
        const auto fullBleed = position != TabsPosition::Top;
        _verticalTabsEnabled = _currentWindowSettings().UseVerticalTabs() || fullBleed;
        _tabsAtBottom = position == TabsPosition::Bottom;

        // The pane is x:Load="False": it's created the first time vertical tabs are turned on.
        if (!VerticalTabsPane())
        {
            if (!_verticalTabsEnabled)
            {
                _ApplyFullBleedChrome(TabsPosition::Top);
                _SetHorizontalTabStripVisible(true);
                VerticalTabsPaneChanged.raise(*this, nullptr);
                return;
            }
            std::ignore = FindName(L"VerticalTabsPane");
            // Give the new pane the title bar's material.
            _updateThemeColors();
        }
        if (_tabsAtBottom && !BottomTabsStrip())
        {
            std::ignore = FindName(L"BottomTabsStrip");
            _updateThemeColors();
        }

        VerticalTabsPane().Visibility(_verticalTabsEnabled && !_tabsAtBottom ? Visibility::Visible : Visibility::Collapsed);
        if (const auto strip = BottomTabsStrip())
        {
            strip.Visibility(_tabsAtBottom ? Visibility::Visible : Visibility::Collapsed);
        }
        if (_verticalTabsEnabled)
        {
            // Only the list in use mirrors the tabs.
            const auto list = _TabsList();
            _WireTabsList(list);
            if (const auto other = _tabsAtBottom ? VerticalTabsList() : BottomTabsList(); other && other.ItemsSource())
            {
                _syncingVerticalTabs = true;
                other.ItemsSource(nullptr);
                _syncingVerticalTabs = false;
            }
            if (!list.ItemsSource())
            {
                list.ItemsSource(_verticalTabItems);
            }
            _ApplyFullBleedChrome(position);
            _RefreshVerticalTabs();
            _UpdateVerticalTabsPaneToggle(false);
        }
        else
        {
            _ApplyFullBleedChrome(TabsPosition::Top);
            _syncingVerticalTabs = true;
            _verticalTabItems.Clear();
            _syncingVerticalTabs = false;
        }

        _SetHorizontalTabStripVisible(!_verticalTabsEnabled);
        VerticalTabsPaneChanged.raise(*this, nullptr);
    }

    // The list that mirrors the tabs: the sidebar's, or the bottom strip's.
    ListView TerminalPage::_TabsList()
    {
        return _tabsAtBottom ? BottomTabsList() : VerticalTabsList();
    }

    // The element that holds that list: the sidebar, or the bottom strip.
    FrameworkElement TerminalPage::_TabsPane()
    {
        if (_tabsAtBottom)
        {
            return BottomTabsStrip();
        }
        return VerticalTabsPane();
    }

    void TerminalPage::_WireTabsList(const ListView& list)
    {
        // Dragging is driven by _VerticalTabsPointerPressed (live reorder,
        // tear-out and merge); the ListView's own item drag would only act
        // on release, so keep it off.
        list.CanDragItems(false);
        list.CanReorderItems(false);
        list.AllowDrop(_tabDragDropEnabled());

        const auto bottom = list == BottomTabsList();
        if (std::exchange(bottom ? _bottomTabsListWired : _verticalTabsListWired, true))
        {
            return;
        }

        // Give each tab a UIA name (the ListViewItem otherwise has none,
        // since its content is a Tab object).
        list.ContainerContentChanging([weakThis = get_weak()](const auto&, const ContainerContentChangingEventArgs& args) {
            if (const auto tab = args.Item().try_as<TerminalApp::Tab>())
            {
                Automation::AutomationProperties::SetName(args.ItemContainer(), tab.Title());
            }
            if (const auto page = weakThis.get(); page && page->_fullBleedChrome)
            {
                if (const auto container = args.ItemContainer().try_as<ListViewItem>())
                {
                    page->_SetRailTabContent(container, false);
                }
            }
        });
        // The ListViewItem marks presses handled, so listen for handled ones too.
        list.AddHandler(UIElement::PointerPressedEvent(),
                        winrt::box_value(winrt::Microsoft::UI::Xaml::Input::PointerEventHandler{ get_weak(), &TerminalPage::_VerticalTabsPointerPressed }),
                        true);

        if (bottom)
        {
            // The tabs scroll once they don't fit beside the strip's buttons.
            BottomTabsStrip().SizeChanged([weakThis = get_weak()](auto&&, auto&&) {
                if (const auto page = weakThis.get())
                {
                    page->_UpdateBottomStripLayout();
                    page->_UpdateChromeDragRects();
                }
            });
            BottomTabsActions().SizeChanged([weakThis = get_weak()](auto&&, auto&&) {
                if (const auto page = weakThis.get())
                {
                    page->_UpdateBottomStripLayout();
                }
            });
            list.SizeChanged([weakThis = get_weak()](auto&&, auto&&) {
                if (const auto page = weakThis.get())
                {
                    page->_UpdateChromeDragRects();
                }
            });
            return;
        }

        // The title bar lines its buttons up with the pane's right edge.
        VerticalTabsPane().SizeChanged([weakThis = get_weak()](auto&&, const SizeChangedEventArgs& args) {
            const auto page = weakThis.get();
            if (!page)
            {
                return;
            }
            // Full-bleed has no title bar to line up; the window's drag
            // areas follow the sidebar once it stops moving.
            if (page->_fullBleedChrome)
            {
                if (!page->_railAnimating)
                {
                    page->_UpdateChromeDragRects();
                }
                return;
            }
            if (args.NewSize().Width != args.PreviousSize().Width)
            {
                page->VerticalTabsPaneChanged.raise(*page, nullptr);
            }
        });
    }

    void TerminalPage::_SetHorizontalTabStripVisible(bool visible)
    {
        // The tab strip is the "TabListView" part of the TabView template, which
        // only exists once the TabView has been loaded.
        if (const auto strip = _findDescendantByName(_tabView, L"TabListView"))
        {
            strip.Visibility(visible ? Visibility::Visible : Visibility::Collapsed);
            _tabViewLoadedRevoker.revoke();
            return;
        }

        if (!_tabViewLoadedRevoker)
        {
            _tabViewLoadedRevoker = _tabView.Loaded(winrt::auto_revoke, [weakThis = get_weak()](auto&&, auto&&) {
                if (const auto page = weakThis.get())
                {
                    page->_tabViewLoadedRevoker.revoke();
                    if (const auto strip = _findDescendantByName(page->_tabView, L"TabListView"))
                    {
                        strip.Visibility(page->_verticalTabsEnabled ? Visibility::Collapsed : Visibility::Visible);
                    }
                }
            });
        }
    }

    // Method Description:
    // - Mirrors _tabs into the vertical tabs list and syncs its selection with
    //   the focused tab. The list is only rebuilt when the order changed, so
    //   item containers (and any in-flight drag) are preserved otherwise.
    void TerminalPage::_RefreshVerticalTabs()
    {
        if (!_verticalTabsEnabled)
        {
            return;
        }

        auto same = _verticalTabItems.Size() == _tabs.Size();
        for (uint32_t i = 0; same && i < _tabs.Size(); ++i)
        {
            same = _verticalTabItems.GetAt(i) == _tabs.GetAt(i);
        }

        _syncingVerticalTabs = true;
        auto restore = wil::scope_exit([this]() { _syncingVerticalTabs = false; });

        if (!same)
        {
            std::vector<TerminalApp::Tab> items(_tabs.begin(), _tabs.end());
            _verticalTabItems.ReplaceAll(items);
        }

        const auto list = _TabsList();
        if (const auto focused = _GetFocusedTab())
        {
            if (list.SelectedItem() != focused)
            {
                _SelectAndRevealTab(list, focused);
            }
        }
        if (_fullBleedChrome)
        {
            _UpdateRailTabs(false);
        }
    }

    void TerminalPage::_VerticalTabsPaneToggleClick(const IInspectable& /*sender*/, const RoutedEventArgs& /*e*/)
    {
        ToggleVerticalTabsPane();
        // Resync the check mark in case the toggle did nothing.
        _UpdateVerticalTabsPaneToggle(false);
    }

    void TerminalPage::_VerticalTabCloseClick(const IInspectable& sender, const RoutedEventArgs& /*e*/)
    {
        if (const auto button = sender.try_as<Button>())
        {
            if (const auto tab = button.Tag().try_as<TerminalApp::Tab>())
            {
                _HandleCloseTabRequested(tab);
            }
        }
    }

    void TerminalPage::_VerticalTabsSelectionChanged(const IInspectable& /*sender*/, const SelectionChangedEventArgs& /*e*/)
    {
        if (_syncingVerticalTabs)
        {
            return;
        }
        if (const auto tab = _TabsList().SelectedItem().try_as<TerminalApp::Tab>())
        {
            uint32_t index{};
            if (_tabs.IndexOf(tab, index))
            {
                _SelectTab(index);
            }
        }
    }

    // Method Description:
    // - The vertical list's equivalent of _onTabDragStarting: stash the tab and
    //   tag the DataPackage so any window's tab strip (horizontal or vertical)
    //   can ask us for the tab via RequestReceiveContent.
    void TerminalPage::_VerticalTabsDragItemsStarting(const IInspectable& /*sender*/, const DragItemsStartingEventArgs& e)
    {
        if (e.Items().Size() == 0)
        {
            return;
        }
        const auto tab = e.Items().GetAt(0).try_as<TerminalApp::Tab>();
        if (!tab)
        {
            return;
        }

        _stashed.draggedTab.copy_from(winrt::get_self<Tab>(tab));
        _stashed.listDragActive = true;
        _verticalPress.listDragStarted = true;
        _stashed.pendingSend.reset();

        if (_hostingHwnd)
        {
            const auto inverseScale = XamlRoot() ? 1.0f / static_cast<float>(XamlRoot().RasterizationScale()) : 1.0f;
            POINT cursorPos{};
            GetCursorPos(&cursorPos);
            ScreenToClient(*_hostingHwnd, &cursorPos);
            _stashed.dragOffset.X = cursorPos.x * inverseScale;
            _stashed.dragOffset.Y = cursorPos.y * inverseScale;
        }

        e.Data().Properties().Insert(L"windowId", winrt::box_value(_WindowProperties.WindowId()));
        e.Data().Properties().Insert(L"pid", winrt::box_value<uint32_t>(GetCurrentProcessId()));
        e.Data().RequestedOperation(DataPackageOperation::Move);
        TearOutLog::Log("page vertical DragItemsStarting window=%llu tabs=%u", static_cast<unsigned long long>(_WindowProperties.WindowId()), _tabs.Size());
    }

    void TerminalPage::_VerticalTabsDragItemsCompleted(const ListViewBase& /*sender*/, const DragItemsCompletedEventArgs& e)
    {
        _stashed.listDragActive = false;
        POINT cursor{};
        GetCursorPos(&cursor);
        const auto overOwnPane = _IsScreenPointOverElement(_TabsPane(), cursor);
        const auto overOtherWindow = _IsPointOverAnyTerminalWindow(cursor, this);
        TearOutLog::Log("page vertical DragItemsCompleted window=%llu dropResult=%d cursor=%ld,%ld overOwnPane=%d overOtherWindow=%d pendingSend=%d tabs=%u",
                        static_cast<unsigned long long>(_WindowProperties.WindowId()),
                        static_cast<int>(e.DropResult()),
                        cursor.x,
                        cursor.y,
                        overOwnPane ? 1 : 0,
                        overOtherWindow ? 1 : 0,
                        _stashed.pendingSend ? 1 : 0,
                        _tabs.Size());
        if (const auto pending = std::exchange(_stashed.pendingSend, std::nullopt))
        {
            // Dropped onto another window's tab strip, which asked us for the
            // tab mid-drag. Move it now that the drag operation has unwound.
            const auto tabToSend = _stashed.draggedTab;
            DispatcherQueue().TryEnqueue([weakThis{ get_weak() }, tabToSend, pending]() {
                const auto self = weakThis.get();
                if (!self || !tabToSend)
                {
                    return;
                }
                uint32_t idx{};
                if (!self->_tabs.IndexOf(*tabToSend, idx))
                {
                    return;
                }
                self->_stashed.draggedTab = tabToSend;
                self->_sendDraggedTabToWindow(winrt::to_hstring(pending->first), pending->second, std::nullopt);
            });
            return;
        }

        // Released outside our own tabs pane and not onto another window that
        // accepted it: that's a tear-out, the same as dragging a horizontal tab
        // off its strip. (The terminal area of our own window counts as outside.)
        if (!overOwnPane && (e.DropResult() == DataPackageOperation::None || !overOtherWindow))
        {
            if (_stashed.draggedTab && e.DropResult() == DataPackageOperation::None)
            {
                _VerticalTabReleasedOutside(_stashed.draggedTab, cursor, "list drag");
            }
            else if (_stashed.draggedTab && !overOtherWindow)
            {
                _VerticalTabReleasedOutside(_stashed.draggedTab, cursor, "list drag");
            }
            return;
        }
        if (e.DropResult() == DataPackageOperation::None)
        {
            return;
        }

        // An in-list reorder: the ListView already moved the item within
        // _verticalTabItems. Apply the same move to _tabs and the TabView.
        if (e.Items().Size() == 0)
        {
            return;
        }
        if (const auto tab = e.Items().GetAt(0).try_as<TerminalApp::Tab>())
        {
            uint32_t from{};
            uint32_t to{};
            if (_tabs.IndexOf(tab, from) && _verticalTabItems.IndexOf(tab, to) && from != to)
            {
                _TryMoveTab(from, gsl::narrow_cast<int32_t>(to));
            }
        }
    }

    // Vertical tabs are dragged with the pointer rather than the ListView's own
    // item drag (which only acts on release). A press on a tab is tracked by a
    // timer until the button is released: inside the pane the tab is reordered
    // live; once it leaves the pane it is torn out into a window that follows
    // the pointer, and hovering another window's tabs merges it there (Edge-style).
    void TerminalPage::_VerticalTabsPointerPressed(const IInspectable& /*sender*/, const winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e)
    {
        if (!_tabDragDropEnabled() || !_hostingHwnd ||
            e.Pointer().PointerDeviceType() != winrt::Microsoft::UI::Input::PointerDeviceType::Mouse ||
            !e.GetCurrentPoint(nullptr).Properties().IsLeftButtonPressed() ||
            (_verticalPress.timer && _verticalPress.timer.IsRunning()))
        {
            return;
        }

        // Find the tab under the press, ignoring presses on the close button.
        winrt::com_ptr<Tab> pressedTab;
        for (auto node = e.OriginalSource().try_as<DependencyObject>(); node; node = Media::VisualTreeHelper::GetParent(node))
        {
            if (node.try_as<Controls::Primitives::ButtonBase>())
            {
                return;
            }
            if (const auto container = node.try_as<ListViewItem>())
            {
                if (const auto tab = _TabsList().ItemFromContainer(container).try_as<TerminalApp::Tab>())
                {
                    pressedTab.copy_from(winrt::get_self<Tab>(tab));
                }
                break;
            }
        }
        if (!pressedTab)
        {
            return;
        }

        auto& press = _verticalPress;
        press.tab = pressedTab->get_weak();
        GetCursorPos(&press.start);
        press.moved = false;
        press.listDragStarted = false;
        press.holderWindowId = _WindowProperties.WindowId();
        press.tornWindowId = 0;
        press.following = false;
        press.transferred = false;
        press.tearFailed = false;
        press.reorderCooldown = 0;
        RECT windowRect{};
        GetWindowRect(*_hostingHwnd, &windowRect);
        press.grab = { press.start.x - windowRect.left, press.start.y - windowRect.top };

        const auto inverseScale = XamlRoot() ? 1.0f / static_cast<float>(XamlRoot().RasterizationScale()) : 1.0f;
        POINT client = press.start;
        ScreenToClient(*_hostingHwnd, &client);
        _stashed.dragOffset = { client.x * inverseScale, client.y * inverseScale };

        // Have a hidden window ready (as TabView does on a press), so tearing
        // out doesn't wait for a window to be created.
        if (_tabs.Size() > 1)
        {
            const auto request = winrt::make<winrt::TerminalApp::implementation::TearOutWindowRequestArgs>(false, 0ull);
            RequestTearOutWindow.raise(*this, request);
        }

        if (!press.timer)
        {
            press.timer = DispatcherQueue().CreateTimer();
            press.timer.Interval(std::chrono::milliseconds{ 15 });
            press.timer.Tick([weakThis{ get_weak() }](auto&&, auto&&) {
                if (const auto self = weakThis.get())
                {
                    self->_VerticalPressTick();
                }
            });
        }
        press.timer.Start();
        TearOutLog::Log("page vertical press window=%llu at %ld,%ld tabs=%u", static_cast<unsigned long long>(_WindowProperties.WindowId()), press.start.x, press.start.y, _tabs.Size());
    }

    void TerminalPage::_VerticalPressTick()
    {
        auto& press = _verticalPress;
        POINT cursor{};
        GetCursorPos(&cursor);
        const auto threshold = GetSystemMetrics(SM_CXDRAG) * 2;
        if (!press.moved && (std::abs(cursor.x - press.start.x) > threshold || std::abs(cursor.y - press.start.y) > threshold))
        {
            press.moved = true;
            TearOutLog::Log("page vertical drag start window=%llu at %ld,%ld", static_cast<unsigned long long>(_WindowProperties.WindowId()), cursor.x, cursor.y);
        }

        const auto button = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
        if (GetAsyncKeyState(button) & 0x8000)
        {
            if (press.moved)
            {
                try
                {
                    _VerticalDragTick(cursor);
                }
                CATCH_LOG();
            }
            return;
        }

        press.timer.Stop();
        _VerticalDragFinish(cursor);
    }

    // Returns the screen rectangle (in pixels) of an element of this page.
    std::optional<RECT> TerminalPage::_ElementScreenRect(const FrameworkElement& element)
    {
        try
        {
            if (!element || !_hostingHwnd || element.Visibility() != Visibility::Visible)
            {
                return std::nullopt;
            }
            const auto root = element.XamlRoot();
            if (!root || element.ActualWidth() <= 0 || element.ActualHeight() <= 0)
            {
                return std::nullopt;
            }
            const auto scale = root.RasterizationScale();
            const auto b = element.TransformToVisual(nullptr).TransformBounds({ 0, 0, static_cast<float>(element.ActualWidth()), static_cast<float>(element.ActualHeight()) });
            POINT topLeft{ std::lround(b.X * scale), std::lround(b.Y * scale) };
            POINT bottomRight{ std::lround((b.X + b.Width) * scale), std::lround((b.Y + b.Height) * scale) };
            ClientToScreen(*_hostingHwnd, &topLeft);
            ClientToScreen(*_hostingHwnd, &bottomRight);
            return RECT{ topLeft.x, topLeft.y, bottomRight.x, bottomRight.y };
        }
        catch (...)
        {
            return std::nullopt;
        }
    }

    // The area that holds this window's tabs: the vertical tabs pane, or the
    // horizontal tab row.
    FrameworkElement TerminalPage::_TabArea()
    {
        if (_verticalTabsEnabled)
        {
            return _TabsPane();
        }
        return _tabRow ? _tabRow.try_as<FrameworkElement>() : nullptr;
    }

    bool TerminalPage::_IsOverTabArea(POINT screenPoint)
    {
        if (!_hostingHwnd || !IsWindowVisible(*_hostingHwnd) || IsIconic(*_hostingHwnd))
        {
            return false;
        }
        const auto rect = _ElementScreenRect(_TabArea());
        return rect && PtInRect(&*rect, screenPoint);
    }

    std::optional<RECT> TerminalPage::_TabItemScreenRect(uint32_t index)
    {
        if (index >= _tabs.Size())
        {
            return std::nullopt;
        }
        if (_verticalTabsEnabled)
        {
            return _ElementScreenRect(_TabsList().ContainerFromIndex(index).try_as<FrameworkElement>());
        }
        return _ElementScreenRect(_tabs.GetAt(index).TabViewItem());
    }

    // The index a tab dropped at screenPoint would take. Empty while the tab
    // layout isn't up to date (a container is missing).
    std::optional<uint32_t> TerminalPage::_TabInsertIndexAt(POINT screenPoint)
    {
        const auto count = _tabs.Size();
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto rect = _TabItemScreenRect(i);
            if (!rect)
            {
                return std::nullopt;
            }
            // The sidebar's tabs run down; the bottom strip's and the TabView's across.
            const auto vertical = _verticalTabsEnabled && !_tabsAtBottom;
            const auto coordinate = vertical ? screenPoint.y : screenPoint.x;
            const auto middle = vertical ? (rect->top + rect->bottom) / 2 : (rect->left + rect->right) / 2;
            if (coordinate < middle)
            {
                return i;
            }
        }
        return count;
    }

    bool TerminalPage::_ReorderTabTo(uint32_t from, POINT screenPoint)
    {
        const auto target = _TabInsertIndexAt(screenPoint);
        if (!target)
        {
            return false;
        }
        const auto to = *target > from ? *target - 1 : *target;
        if (to == from || to >= _tabs.Size())
        {
            return false;
        }
        TearOutLog::Log("page live reorder window=%llu %u -> %u", static_cast<unsigned long long>(_WindowProperties.WindowId()), from, to);
        _TryMoveTab(from, gsl::narrow_cast<int32_t>(to));
        return true;
    }

    // Gets a window for a tear-out: the hidden standby, adopted as a real
    // Terminal window. Returns its window id, or 0.
    uint64_t TerminalPage::_AdoptTearOutWindow()
    {
        const auto prepare = winrt::make<winrt::TerminalApp::implementation::TearOutWindowRequestArgs>(false, 0ull);
        RequestTearOutWindow.raise(*this, prepare);
        const auto appWindowId = prepare.AppWindowId();
        if (!appWindowId)
        {
            return 0;
        }
        const auto adopt = winrt::make<winrt::TerminalApp::implementation::TearOutWindowRequestArgs>(true, appWindowId);
        RequestTearOutWindow.raise(*this, adopt);
        return adopt.TerminalWindowId();
    }

    void TerminalPage::_ShowTornWindowAt(TerminalPage& torn, int x, int y)
    {
        if (!torn._hostingHwnd)
        {
            return;
        }
        const auto hwnd = *torn._hostingHwnd;
        _SetTornOutHideGuard(&torn, true);
        SetWindowPos(hwnd, HWND_TOP, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        if (!IsWindowVisible(hwnd))
        {
            ShowWindow(hwnd, SW_SHOWNA);
        }
    }

    // A torn-out window holding the dragged tab must not be hidden until the
    // drag ends. IslandWindow refuses to hide a window with this property.
    void TerminalPage::_SetTornOutHideGuard(const TerminalPage* page, bool on)
    {
        if (!page || !page->_hostingHwnd)
        {
            return;
        }
        if (on)
        {
            SetPropW(*page->_hostingHwnd, L"WT.TornOutHoldsTabs", reinterpret_cast<HANDLE>(1));
        }
        else
        {
            RemovePropW(*page->_hostingHwnd, L"WT.TornOutHoldsTabs");
        }
    }

    // Closes windows emptied during a tear-out drag (their last tab moved to
    // another window), once the drag is over. Windows that got a tab back are
    // kept.
    void TerminalPage::_FlushTearOutClosePending()
    {
        for (const auto& weak : s_livePages)
        {
            const auto other = weak.get();
            if (!other)
            {
                continue;
            }
            _SetTornOutHideGuard(other.get(), false);
            if (other->_closePendingAfterTearOut && other->_tabs.Size() > 0)
            {
                // The tab was dragged back into this window.
                other->_closePendingAfterTearOut = false;
            }
            else if (other->_closePendingAfterTearOut && other->_tabs.Size() == 0)
            {
                TearOutLog::Log("page closing window %llu emptied by tear-out (standby=%d)", static_cast<unsigned long long>(other->_WindowProperties.WindowId()), other->_tearOutStandby ? 1 : 0);
                other->_closePendingAfterTearOut = false;
                if (!other->_tearOutStandby)
                {
                    other->CloseWindowRequested.raise(*other, nullptr);
                }
            }
        }
    }

    // After a tab left this window, re-select the remaining focused tab and
    // restore the window title from it once the list settles.
    void TerminalPage::_FinishVerticalTearOutTitle()
    {
        DispatcherQueue().TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weakSelf = get_weak()]() {
            const auto page = weakSelf.get();
            if (!page || page->_tabs.Size() == 0)
            {
                return;
            }
            if (const auto focused = page->_GetFocusedTab())
            {
                if (page->_verticalTabsEnabled)
                {
                    page->_TabsList().SelectedItem(nullptr);
                    page->_RefreshVerticalTabs();
                }
                page->_UpdateTitle(*winrt::get_self<Tab>(focused));
            }
        });
    }

    void TerminalPage::_VerticalDragTick(POINT cursor)
    {
        auto& press = _verticalPress;
        const auto myId = _WindowProperties.WindowId();
        const auto holder = _FindPageByWindowId(press.holderWindowId);
        if (!holder)
        {
            TearOutLog::Log("page vertical drag: holder window %llu gone, stopping", static_cast<unsigned long long>(press.holderWindowId));
            press.timer.Stop();
            _VerticalDragFinish(cursor);
            return;
        }
        winrt::com_ptr<Tab> dragged = press.transferred ? holder->_GetFocusedTabImpl() : press.tab.get();
        uint32_t index{};
        if (!dragged || !holder->_tabs.IndexOf(*dragged, index))
        {
            TearOutLog::Log("page vertical drag: dragged tab gone, stopping");
            press.timer.Stop();
            _VerticalDragFinish(cursor);
            return;
        }

        if (press.reorderCooldown > 0)
        {
            --press.reorderCooldown;
        }

        if (!press.following)
        {
            // Still in this window: reorder live while over our own tabs.
            if (_IsOverTabArea(cursor))
            {
                if (press.reorderCooldown == 0 && _ReorderTabTo(index, cursor))
                {
                    press.reorderCooldown = 3;
                }
                return;
            }
            if (press.tearFailed)
            {
                return;
            }

            RECT sourceRect{};
            GetWindowRect(*_hostingHwnd, &sourceRect);
            if (_tabs.Size() <= 1)
            {
                // The only tab: this window itself follows the pointer.
                if (IsZoomed(*_hostingHwnd))
                {
                    ShowWindow(*_hostingHwnd, SW_RESTORE);
                    GetWindowRect(*_hostingHwnd, &sourceRect);
                    press.grab.x = std::min<LONG>(press.grab.x, std::max<LONG>(40, sourceRect.right - sourceRect.left - 40));
                }
                press.tornWindowId = myId;
                press.following = true;
                s_tearOutLoopActive = true;
                TearOutLog::Log("page vertical only-tab drag: window %llu follows the pointer", static_cast<unsigned long long>(myId));
            }
            else
            {
                // Measure where the tab sits in our list (down the sidebar, or across the bottom) before it leaves, so
                // the new window lands with its (first) tab under the pointer.
                LONG itemOffset = 0;
                if (const auto first = _TabItemScreenRect(0), mine = _TabItemScreenRect(index); first && mine)
                {
                    itemOffset = _tabsAtBottom ? mine->left - first->left : mine->top - first->top;
                }
                if (IsZoomed(*_hostingHwnd))
                {
                    WINDOWPLACEMENT placement{ sizeof(placement) };
                    GetWindowPlacement(*_hostingHwnd, &placement);
                    const auto width = placement.rcNormalPosition.right - placement.rcNormalPosition.left;
                    sourceRect = { 0, 0, width, placement.rcNormalPosition.bottom - placement.rcNormalPosition.top };
                    press.grab.x = std::min<LONG>(press.grab.x, std::max<LONG>(40, width - 40));
                }

                const auto tornId = _AdoptTearOutWindow();
                const auto torn = _FindPageByWindowId(tornId);
                if (!torn || !torn->_hostingHwnd)
                {
                    TearOutLog::Log("page vertical tear-out: no window to tear out into (id=%llu)", static_cast<unsigned long long>(tornId));
                    press.tearFailed = true;
                    return;
                }
                s_tearOutLoopActive = true;
                // If moving the tab fails part-way, don't leave the tear-out
                // state set (windows emptied later would never close), and
                // close the adopted window if it never got the tab.
                auto undoTearOut = wil::scope_exit([&]() noexcept {
                    if (press.following)
                    {
                        return;
                    }
                    try
                    {
                        s_tearOutLoopActive = false;
                        press.tearFailed = true;
                        TearOutLog::Log("page vertical tear-out FAILED into window %llu (tabs=%u); undoing", static_cast<unsigned long long>(tornId), torn->_tabs.Size());
                        _FlushTearOutClosePending();
                        if (torn->_tabs.Size() == 0)
                        {
                            torn->CloseWindowRequested.raise(*torn, nullptr);
                        }
                        else
                        {
                            _SetTornOutHideGuard(torn.get(), false);
                            ShowWindow(*torn->_hostingHwnd, SW_SHOWNA);
                        }
                    }
                    CATCH_LOG();
                });
                (_tabsAtBottom ? press.grab.x : press.grab.y) -= itemOffset;
                SetWindowPos(*torn->_hostingHwnd,
                             HWND_TOP,
                             cursor.x - press.grab.x,
                             cursor.y - press.grab.y,
                             sourceRect.right - sourceRect.left,
                             sourceRect.bottom - sourceRect.top,
                             SWP_NOACTIVATE);
                _stashed.draggedTab = dragged;
                _sendDraggedTabToWindow(winrt::to_hstring(tornId), 0, std::nullopt);
                _ShowTornWindowAt(*torn, cursor.x - press.grab.x, cursor.y - press.grab.y);
                press.transferred = true;
                press.tornWindowId = tornId;
                press.holderWindowId = tornId;
                press.following = true;
                _FinishVerticalTearOutTitle();
                TearOutLog::Log("page vertical tear-out: tab %u of window %llu -> new window %llu (tabs now %u / %u) visible=%d",
                                index,
                                static_cast<unsigned long long>(myId),
                                static_cast<unsigned long long>(tornId),
                                _tabs.Size(),
                                torn->_tabs.Size(),
                                IsWindowVisible(*torn->_hostingHwnd) ? 1 : 0);
            }
            return;
        }

        const auto torn = _FindPageByWindowId(press.tornWindowId);
        if (!torn || !torn->_hostingHwnd)
        {
            press.timer.Stop();
            _VerticalDragFinish(cursor);
            return;
        }

        // Is the pointer over another window's tabs?
        winrt::com_ptr<TerminalPage> target;
        for (const auto& weak : s_livePages)
        {
            const auto page = weak.get();
            if (page && page != torn && !page->_tearOutStandby && page->_IsOverTabArea(cursor))
            {
                target = page;
                break;
            }
        }

        if (press.holderWindowId != press.tornWindowId)
        {
            // Merged into another window.
            if (target == holder)
            {
                if (press.reorderCooldown == 0 && holder->_ReorderTabTo(index, cursor))
                {
                    press.reorderCooldown = 3;
                }
                return;
            }
            const auto destination = target ? target : torn;
            const auto destinationIndex = target ? target->_TabInsertIndexAt(cursor).value_or(target->_tabs.Size()) : 0u;
            holder->_stashed.draggedTab = dragged;
            holder->_sendDraggedTabToWindow(winrt::to_hstring(destination->_WindowProperties.WindowId()), destinationIndex, std::nullopt);
            press.holderWindowId = destination->_WindowProperties.WindowId();
            if (!target)
            {
                _ShowTornWindowAt(*torn, cursor.x - press.grab.x, cursor.y - press.grab.y);
            }
            TearOutLog::Log("page vertical unmerge: tab left window %llu -> window %llu%s", static_cast<unsigned long long>(holder->_WindowProperties.WindowId()), static_cast<unsigned long long>(press.holderWindowId), target ? "" : " (following again)");
            return;
        }

        if (target)
        {
            const auto destinationIndex = target->_TabInsertIndexAt(cursor).value_or(target->_tabs.Size());
            torn->_stashed.draggedTab = dragged;
            torn->_sendDraggedTabToWindow(winrt::to_hstring(target->_WindowProperties.WindowId()), destinationIndex, std::nullopt);
            press.holderWindowId = target->_WindowProperties.WindowId();
            press.transferred = true;
            press.reorderCooldown = 3;
            if (torn->_tabs.Size() == 0)
            {
                _SetTornOutHideGuard(torn.get(), false);
                ShowWindow(*torn->_hostingHwnd, SW_HIDE);
            }
            TearOutLog::Log("page vertical merge: tab -> window %llu index %u (hid window %llu)", static_cast<unsigned long long>(press.holderWindowId), destinationIndex, static_cast<unsigned long long>(press.tornWindowId));
            return;
        }

        // Follow the pointer.
        SetWindowPos(*torn->_hostingHwnd, nullptr, cursor.x - press.grab.x, cursor.y - press.grab.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    void TerminalPage::_VerticalDragFinish(POINT cursor)
    {
        auto& press = _verticalPress;
        TearOutLog::Log("page vertical release window=%llu at %ld,%ld moved=%d following=%d holder=%llu torn=%llu",
                        static_cast<unsigned long long>(_WindowProperties.WindowId()),
                        cursor.x,
                        cursor.y,
                        press.moved ? 1 : 0,
                        press.following ? 1 : 0,
                        static_cast<unsigned long long>(press.holderWindowId),
                        static_cast<unsigned long long>(press.tornWindowId));
        const auto wasFollowing = press.following;
        const auto holderId = press.holderWindowId;
        press.tab = nullptr;
        press.following = false;
        press.transferred = false;
        if (!wasFollowing)
        {
            return;
        }

        s_tearOutLoopActive = false;
        DispatcherQueue().TryEnqueue([holderId]() {
            _FlushTearOutClosePending();
            if (const auto holder = _FindPageByWindowId(holderId); holder && holder->_hostingHwnd && holder->_tabs.Size() > 0)
            {
                if (!IsWindowVisible(*holder->_hostingHwnd))
                {
                    ShowWindow(*holder->_hostingHwnd, SW_SHOWNA);
                }
                SetForegroundWindow(*holder->_hostingHwnd);
                if (const auto focused = holder->_GetFocusedTab())
                {
                    holder->_FinishVerticalTearOutTitle();
                    focused.Focus(FocusState::Programmatic);
                }
                TearOutLog::Log("page vertical drag done: tab in window %llu (tabs=%u)", static_cast<unsigned long long>(holderId), holder->_tabs.Size());
            }
        });
    }
    // A vertical tab was released outside our tabs pane. Over another Terminal
    // window, move it there; elsewhere, tear it out into a new window (or, for
    // the only tab, move this window).
    void TerminalPage::_VerticalTabReleasedOutside(const winrt::com_ptr<Tab>& tab, POINT cursor, const char* via)
    {
        if (_tabs.Size() <= 1)
        {
            if (_hostingHwnd)
            {
                const auto scale = XamlRoot() ? static_cast<float>(XamlRoot().RasterizationScale()) : 1.0f;
                SetWindowPos(*_hostingHwnd,
                             nullptr,
                             cursor.x - static_cast<int>(_stashed.dragOffset.X * scale),
                             cursor.y - static_cast<int>(_stashed.dragOffset.Y * scale),
                             0,
                             0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                TearOutLog::Log("page vertical only-tab drag (%s): moved window %llu", via, static_cast<unsigned long long>(_WindowProperties.WindowId()));
            }
            return;
        }

        uint64_t targetWindow = 0;
        for (const auto& weak : s_livePages)
        {
            const auto page = weak.get();
            if (!page || page.get() == this || !page->_hostingHwnd || !IsWindowVisible(*page->_hostingHwnd) || IsIconic(*page->_hostingHwnd))
            {
                continue;
            }
            RECT bounds{};
            if (GetWindowRect(*page->_hostingHwnd, &bounds) && PtInRect(&bounds, cursor))
            {
                targetWindow = page->_WindowProperties.WindowId();
                break;
            }
        }

        // Defer: we may be inside a drag or pointer callback for this very item.
        DispatcherQueue().TryEnqueue([weakThis{ get_weak() }, tab, targetWindow, via]() {
            const auto self = weakThis.get();
            uint32_t idx{};
            if (!self || !tab || !self->_tabs.IndexOf(*tab, idx))
            {
                TearOutLog::Log("page vertical tear-out (%s) skipped: tab no longer in window", via);
                return;
            }
            self->_stashed.draggedTab = tab;
            if (targetWindow)
            {
                const auto target = _FindPageByWindowId(targetWindow);
                const auto index = target ? target->_tabs.Size() : 0u;
                TearOutLog::Log("page vertical drop (%s): moving tab %u of window %llu to window %llu", via, idx, static_cast<unsigned long long>(self->_WindowProperties.WindowId()), static_cast<unsigned long long>(targetWindow));
                self->_sendDraggedTabToWindow(winrt::to_hstring(targetWindow), index, std::nullopt);
            }
            else
            {
                TearOutLog::Log("page vertical tear-out (%s): moving tab %u of window %llu to a new window", via, idx, static_cast<unsigned long long>(self->_WindowProperties.WindowId()));
                self->_onTabDroppedOutside(nullptr, nullptr);
            }

            // Once the list settles, re-select the remaining focused tab and
            // restore the window title from it.
            self->DispatcherQueue().TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weakSelf = self->get_weak()]() {
                const auto page = weakSelf.get();
                if (!page || page->_tabs.Size() == 0)
                {
                    return;
                }
                if (const auto focused = page->_GetFocusedTab())
                {
                    if (const auto list = page->_TabsList())
                    {
                        list.SelectedItem(nullptr);
                    }
                    page->_RefreshVerticalTabs();
                    page->_UpdateTitle(*winrt::get_self<Tab>(focused));
                }
            });
        });
    }

    static bool _isDragFromWindow(const DragEventArgs& e, const uint64_t windowId)
    {
        const auto& props{ e.DataView().Properties() };
        return winrt::unbox_value_or<uint64_t>(props.TryLookup(L"windowId"), 0) == windowId &&
               winrt::unbox_value_or<uint32_t>(props.TryLookup(L"pid"), 0u) == GetCurrentProcessId();
    }

    void TerminalPage::_VerticalTabsDragOver(const IInspectable& sender, const DragEventArgs& e)
    {
        // Our own tabs are reordered by the ListView itself.
        if (_isDragFromWindow(e, _WindowProperties.WindowId()))
        {
            return;
        }
        _onTabStripDragOver(sender, e);
    }

    void TerminalPage::_VerticalTabsDrop(const IInspectable& /*sender*/, const DragEventArgs& e)
    {
        const auto& props{ e.DataView().Properties() };
        if (_isDragFromWindow(e, _WindowProperties.WindowId()) ||
            winrt::unbox_value_or<uint32_t>(props.TryLookup(L"pid"), 0u) != GetCurrentProcessId())
        {
            return;
        }
        const auto windowIdObj{ props.TryLookup(L"windowId") };
        if (!windowIdObj)
        {
            return;
        }
        const auto src{ winrt::unbox_value<uint64_t>(windowIdObj) };

        // Insert before the first item whose midpoint is past the pointer
        // (below it in the sidebar, right of it in the bottom strip).
        auto index = -1;
        const auto list = _TabsList();
        for (uint32_t i = 0; i < _verticalTabItems.Size(); i++)
        {
            if (const auto item{ list.ContainerFromIndex(i).try_as<ListViewItem>() })
            {
                const auto position = e.GetPosition(item);
                if (_tabsAtBottom ? position.X < item.ActualWidth() / 2 : position.Y < item.ActualHeight() / 2)
                {
                    index = gsl::narrow_cast<int>(i);
                    break;
                }
            }
        }

        const auto request = winrt::make_self<RequestReceiveContentArgs>(src, _WindowProperties.WindowId(), index);
        RequestReceiveContent.raise(*this, *request);
    }

    bool TerminalPage::s_tearOutLoopActive{ false };
    uint64_t TerminalPage::s_tearOutCloseGuardUntil{ 0 };
    uint64_t TerminalPage::s_tearOutCloseGuardWindow{ 0 };
    std::vector<winrt::weak_ref<TerminalPage>> TerminalPage::s_livePages{};
    uint64_t TerminalPage::s_tearOutAppWindowId{ 0 };
    TerminalPage::TornOutTab TerminalPage::s_tornOut{};

    winrt::com_ptr<TerminalPage> TerminalPage::_FindPageByWindowId(uint64_t windowId)
    {
        if (windowId == 0)
        {
            return nullptr;
        }
        for (const auto& weak : s_livePages)
        {
            if (const auto page = weak.get(); page && page->_WindowProperties.WindowId() == windowId)
            {
                return page;
            }
        }
        return nullptr;
    }

    // Finds the page and tab for a TabViewItem that TabView reports in its
    // tear-out events. After a tear-out that's the original item, which no
    // longer belongs to any page: map it to the tab now holding the session.
    std::pair<winrt::com_ptr<TerminalPage>, winrt::com_ptr<Tab>> TerminalPage::_ResolveDraggedTab(const winrt::MUX::Controls::TabViewItem& item)
    {
        if (!item)
        {
            return {};
        }
        if (const auto owner = _FindPageOwningTabViewItem(item))
        {
            return { owner, owner->_GetTabImpl(owner->_GetTabByTabViewItem(item)) };
        }
        if (const auto torn = s_tornOut.item.get(); torn && torn == item)
        {
            if (const auto page = _FindPageByWindowId(s_tornOut.currentWindowId))
            {
                return { page, page->_GetFocusedTabImpl() };
            }
        }
        return {};
    }

    winrt::com_ptr<TerminalPage> TerminalPage::_FindPageOwningTabViewItem(const winrt::MUX::Controls::TabViewItem& item)
    {
        winrt::com_ptr<TerminalPage> found;
        std::erase_if(s_livePages, [&](const auto& weak) {
            const auto page = weak.get();
            if (!page)
            {
                return true;
            }
            if (!found)
            {
                for (const auto& tab : page->_tabs)
                {
                    if (tab.TabViewItem() == item)
                    {
                        found = page;
                        break;
                    }
                }
            }
            return false;
        });
        return found;
    }

    // Tracks the TabView-driven move-size loop of our window, so that a window
    // emptied mid-drag (its last tab was dropped onto another window) is only
    // closed once the loop has finished.
    void TerminalPage::_hookTearOutMoveSize()
    {
        if (_nonClientPointerSource)
        {
            return;
        }
        try
        {
            const auto xamlRoot = _tabView.XamlRoot();
            if (!xamlRoot)
            {
                return;
            }
            const auto appWindowId = xamlRoot.ContentIslandEnvironment().AppWindowId();
            _nonClientPointerSource = winrt::Microsoft::UI::Input::InputNonClientPointerSource::GetForWindowId(appWindowId);
            _enteringMoveSizeToken = _nonClientPointerSource.EnteringMoveSize([](auto&&, auto&&) {
                s_tearOutLoopActive = true;
            });
            _exitedMoveSizeToken = _nonClientPointerSource.ExitedMoveSize([weakThis{ get_weak() }](auto&&, auto&&) {
                s_tearOutLoopActive = false;
                // Only a drag that actually tore a tab out arms the close guard,
                // and only for the window holding it; plain moves/snaps don't.
                if (s_tornOut.tornWindowId && s_tornOut.currentWindowId == s_tornOut.tornWindowId)
                {
                    s_tearOutCloseGuardWindow = s_tornOut.tornWindowId;
                    s_tearOutCloseGuardUntil = GetTickCount64() + 1000;
                }
                TearOutLog::Log("page ExitedMoveSize tornWindow=%llu currentWindow=%llu mergedIntoVertical=%d", static_cast<unsigned long long>(s_tornOut.tornWindowId), static_cast<unsigned long long>(s_tornOut.currentWindowId), s_tornOut.mergedIntoVertical ? 1 : 0);
                const auto page = weakThis.get();
                if (!page)
                {
                    return;
                }
                if (page->_tearOutHoverTimer)
                {
                    page->_tearOutHoverTimer.Stop();
                }
                page->DispatcherQueue().TryEnqueue([weakThis]() {
                    if (const auto self = weakThis.get())
                    {
                        self->_TryDropTornOutTabOnVerticalPane();
                    }
                    s_tornOut = {};
                    _FlushTearOutClosePending();
                });
            });
        }
        CATCH_LOG();
    }

    void TerminalPage::_onTabTearOutWindowRequested(const winrt::MUX::Controls::TabView& /*sender*/,
                                                    const winrt::MUX::Controls::TabViewTabTearOutWindowRequestedEventArgs& args)
    {
        // TabView asks for a window up front (on every tab press). We hand it a
        // hidden, pre-initialized standby window; it is only adopted as a real
        // Terminal window if the tab actually gets torn out.
        const auto request = winrt::make<winrt::TerminalApp::implementation::TearOutWindowRequestArgs>(false, 0ull);
        RequestTearOutWindow.raise(*this, request);
        s_tearOutAppWindowId = request.AppWindowId();
        TearOutLog::Log("page TabTearOutWindowRequested window=%llu tabs=%u -> appWindowId=%llu", static_cast<unsigned long long>(_WindowProperties.WindowId()), _tabs.Size(), static_cast<unsigned long long>(s_tearOutAppWindowId));
        if (s_tearOutAppWindowId)
        {
            args.NewWindowId(winrt::Microsoft::UI::WindowId{ s_tearOutAppWindowId });
        }
    }

    void TerminalPage::_onTabTearOutRequested(const winrt::MUX::Controls::TabView& /*sender*/,
                                              const winrt::MUX::Controls::TabViewTabTearOutRequestedEventArgs& args)
    {
        const auto tabs = args.Tabs();
        if (tabs.empty())
        {
            return;
        }
        const auto item = tabs[0].try_as<winrt::MUX::Controls::TabViewItem>();
        const auto [owner, tabImpl] = _ResolveDraggedTab(item);
        TearOutLog::Log("page TabTearOutRequested raisedOn=%llu NewWindowId=%llu storedAppWindowId=%llu owner=%llu ownerTabs=%u tornWindow=%llu currentWindow=%llu",
                        static_cast<unsigned long long>(_WindowProperties.WindowId()),
                        static_cast<unsigned long long>(args.NewWindowId().Value),
                        static_cast<unsigned long long>(s_tearOutAppWindowId),
                        owner ? static_cast<unsigned long long>(owner->_WindowProperties.WindowId()) : 0ull,
                        owner ? owner->_tabs.Size() : 0u,
                        static_cast<unsigned long long>(s_tornOut.tornWindowId),
                        static_cast<unsigned long long>(s_tornOut.currentWindowId));
        if (!owner || !tabImpl)
        {
            TearOutLog::Log("page TabTearOutRequested: dragged tab not found, ignoring");
            return;
        }

        // The tab was torn out earlier in this same gesture, dropped onto a
        // window, and is now being torn out again: TabView re-shows the window
        // it originally tore out into, so send the session back there.
        if (const auto tornWindow = _FindPageByWindowId(s_tornOut.tornWindowId);
            tornWindow && tornWindow != owner && s_tornOut.item.get() == item)
        {
            tornWindow->_closePendingAfterTearOut = false;
            owner->_stashed.draggedTab = tabImpl;
            owner->_sendDraggedTabToWindow(winrt::to_hstring(s_tornOut.tornWindowId), 0, std::nullopt);
            s_tornOut.currentWindowId = s_tornOut.tornWindowId;
            _SetTornOutHideGuard(tornWindow.get(), true);
            _EnsureTornOutWindowShown(s_tornOut.tornWindowId);
            return;
        }

        // NOTE: args.NewWindowId() is never filled in by TabView; use the
        // window we handed out in TabTearOutWindowRequested.
        const auto request = winrt::make<winrt::TerminalApp::implementation::TearOutWindowRequestArgs>(true, s_tearOutAppWindowId);
        owner->RequestTearOutWindow.raise(*owner, request);
        const auto terminalWindowId = request.TerminalWindowId();
        TearOutLog::Log("page TabTearOutRequested adopted appWindowId=%llu as terminal window %llu", static_cast<unsigned long long>(s_tearOutAppWindowId), static_cast<unsigned long long>(terminalWindowId));
        if (terminalWindowId == 0)
        {
            return;
        }

        owner->_stashed.draggedTab = tabImpl;
        owner->_sendDraggedTabToWindow(winrt::to_hstring(terminalWindowId), 0, std::nullopt);
        s_tornOut = { winrt::make_weak(item), terminalWindowId, terminalWindowId };
        if (const auto torn = _FindPageByWindowId(terminalWindowId))
        {
            _SetTornOutHideGuard(torn.get(), true);
            TearOutLog::Log("page TabTearOutRequested moved: source %llu now has %u tabs, torn window %llu has %u tabs", static_cast<unsigned long long>(owner->_WindowProperties.WindowId()), owner->_tabs.Size(), static_cast<unsigned long long>(terminalWindowId), torn->_tabs.Size());
        }
        _EnsureTornOutWindowShown(terminalWindowId);

        // TabView only merges into horizontal tab strips; watch for the torn
        // window being dragged over a vertical tabs pane ourselves.
        if (!_tearOutHoverTimer)
        {
            _tearOutHoverTimer = DispatcherQueue().CreateTimer();
            _tearOutHoverTimer.Interval(std::chrono::milliseconds{ 30 });
            _tearOutHoverTimer.Tick([weakThis{ get_weak() }](auto&&, auto&&) {
                if (const auto self = weakThis.get())
                {
                    try
                    {
                        self->_TearOutHoverTick();
                    }
                    CATCH_LOG();
                }
            });
        }
        _tearOutHoverTimer.Start();
    }

    void TerminalPage::_TearOutHoverTick()
    {
        if (!s_tearOutLoopActive || !s_tornOut.item.get())
        {
            _tearOutHoverTimer.Stop();
            return;
        }
        POINT cursor{};
        GetCursorPos(&cursor);
        const auto torn = _FindPageByWindowId(s_tornOut.tornWindowId);
        if (!torn || !torn->_hostingHwnd)
        {
            return;
        }

        winrt::com_ptr<TerminalPage> target;
        for (const auto& weak : s_livePages)
        {
            const auto page = weak.get();
            if (page && page != torn && page->_verticalTabsEnabled && !page->_tearOutStandby && page->_IsOverTabArea(cursor))
            {
                target = page;
                break;
            }
        }

        if (s_tornOut.mergedIntoVertical)
        {
            const auto holder = _FindPageByWindowId(s_tornOut.currentWindowId);
            const auto dragged = holder ? holder->_GetFocusedTabImpl() : nullptr;
            if (!holder || !dragged)
            {
                s_tornOut.mergedIntoVertical = false;
                return;
            }
            uint32_t index{};
            if (target == holder)
            {
                if (holder->_tabs.IndexOf(*dragged, index))
                {
                    holder->_ReorderTabTo(index, cursor);
                }
                return;
            }
            const auto destination = target ? target : torn;
            const auto destinationIndex = target ? target->_TabInsertIndexAt(cursor).value_or(target->_tabs.Size()) : 0u;
            holder->_stashed.draggedTab = dragged;
            holder->_sendDraggedTabToWindow(winrt::to_hstring(destination->_WindowProperties.WindowId()), destinationIndex, std::nullopt);
            s_tornOut.currentWindowId = destination->_WindowProperties.WindowId();
            s_tornOut.mergedIntoVertical = target != nullptr;
            if (!target)
            {
                _SetTornOutHideGuard(torn.get(), true);
                ShowWindow(*torn->_hostingHwnd, SW_SHOWNA);
            }
            TearOutLog::Log("page tear-out hover: tab left vertical pane of window %llu -> window %llu", static_cast<unsigned long long>(holder->_WindowProperties.WindowId()), static_cast<unsigned long long>(s_tornOut.currentWindowId));
            return;
        }

        if (target && s_tornOut.currentWindowId == s_tornOut.tornWindowId && torn->_tabs.Size() == 1)
        {
            const auto destinationIndex = target->_TabInsertIndexAt(cursor).value_or(target->_tabs.Size());
            torn->_stashed.draggedTab = torn->_GetFocusedTabImpl();
            if (!torn->_stashed.draggedTab)
            {
                return;
            }
            torn->_sendDraggedTabToWindow(winrt::to_hstring(target->_WindowProperties.WindowId()), destinationIndex, std::nullopt);
            s_tornOut.currentWindowId = target->_WindowProperties.WindowId();
            s_tornOut.mergedIntoVertical = true;
            if (torn->_tabs.Size() == 0)
            {
                _SetTornOutHideGuard(torn.get(), false);
                ShowWindow(*torn->_hostingHwnd, SW_HIDE);
            }
            TearOutLog::Log("page tear-out hover: merged torn tab into vertical pane of window %llu index %u", static_cast<unsigned long long>(s_tornOut.currentWindowId), destinationIndex);
        }
    }

    // TabView shows the torn-out window right after TabTearOutRequested, but it
    // also queued a Hide() when the drag started (to let the window paint once).
    // If that Hide runs late, the window holding the moved session stays hidden
    // and TabView would close it on release. Re-show it after that Hide; a
    // window that really was merged away has no tabs and is left alone.
    void TerminalPage::_EnsureTornOutWindowShown(uint64_t terminalWindowId)
    {
        const auto page = _FindPageByWindowId(terminalWindowId);
        if (!page)
        {
            return;
        }
        page->DispatcherQueue().TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [terminalWindowId]() {
            const auto torn = _FindPageByWindowId(terminalWindowId);
            if (!torn || !torn->_hostingHwnd || torn->_tabs.Size() == 0)
            {
                return;
            }
            const auto visible = IsWindowVisible(*torn->_hostingHwnd);
            TearOutLog::Log("page EnsureTornOutWindowShown window=%llu tabs=%u visible=%d", static_cast<unsigned long long>(terminalWindowId), torn->_tabs.Size(), visible ? 1 : 0);
            if (!visible)
            {
                ShowWindow(*torn->_hostingHwnd, SW_SHOWNA);
            }
        });
    }

    bool TerminalPage::_IsPointOverAnyTerminalWindow(POINT screenPoint, const TerminalPage* exclude)
    {
        for (const auto& weak : s_livePages)
        {
            const auto page = weak.get();
            if (!page || page.get() == exclude || !page->_hostingHwnd || !IsWindowVisible(*page->_hostingHwnd) || IsIconic(*page->_hostingHwnd))
            {
                continue;
            }
            RECT bounds{};
            if (GetWindowRect(*page->_hostingHwnd, &bounds) && PtInRect(&bounds, screenPoint))
            {
                return true;
            }
        }
        return false;
    }

    bool TerminalPage::_IsScreenPointOverElement(const FrameworkElement& element, POINT screenPoint)
    {
        try
        {
            const auto root = element ? element.XamlRoot() : nullptr;
            if (!root || !_hostingHwnd || element.Visibility() != Visibility::Visible)
            {
                return false;
            }
            POINT client = screenPoint;
            ScreenToClient(*_hostingHwnd, &client);
            const auto scale = static_cast<float>(root.RasterizationScale());
            const winrt::Windows::Foundation::Point pt{ client.x / scale, client.y / scale };
            const auto bounds = element.TransformToVisual(nullptr).TransformBounds({ 0, 0, static_cast<float>(element.ActualWidth()), static_cast<float>(element.ActualHeight()) });
            return pt.X >= bounds.X && pt.X < bounds.X + bounds.Width &&
                   pt.Y >= bounds.Y && pt.Y < bounds.Y + bounds.Height;
        }
        catch (...)
        {
            return false;
        }
    }

    void TerminalPage::_onExternalTornOutTabsDropping(const winrt::MUX::Controls::TabView& /*sender*/,
                                                      const winrt::MUX::Controls::TabViewExternalTornOutTabsDroppingEventArgs& args)
    {
        const auto tabs = args.Tabs();
        if (!tabs.empty())
        {
            const auto [owner, tabImpl] = _ResolveDraggedTab(tabs[0].try_as<winrt::MUX::Controls::TabViewItem>());
            // Never "drop" a tab onto the window it's already in: TabView would
            // hide that window and close it, session and all, on release. Nor
            // onto the torn-out window itself (it travels with the pointer).
            args.AllowDrop(owner && tabImpl && owner.get() != this && _WindowProperties.WindowId() != s_tornOut.tornWindowId);
            TearOutLog::Log("page ExternalTornOutTabsDropping target=%llu owner=%llu allow=%d", static_cast<unsigned long long>(_WindowProperties.WindowId()), owner ? static_cast<unsigned long long>(owner->_WindowProperties.WindowId()) : 0ull, args.AllowDrop() ? 1 : 0);
        }
    }

    void TerminalPage::_onExternalTornOutTabsDropped(const winrt::MUX::Controls::TabView& /*sender*/,
                                                     const winrt::MUX::Controls::TabViewExternalTornOutTabsDroppedEventArgs& args)
    {
        const auto tabs = args.Tabs();
        if (tabs.empty())
        {
            return;
        }
        const auto item = tabs[0].try_as<winrt::MUX::Controls::TabViewItem>();
        const auto [source, tabImpl] = _ResolveDraggedTab(item);
        if (!source || !tabImpl || source.get() == this)
        {
            return;
        }

        const auto dropIndex = std::max(0, args.DropIndex());
        TearOutLog::Log("page ExternalTornOutTabsDropped target=%llu source=%llu index=%d", static_cast<unsigned long long>(_WindowProperties.WindowId()), static_cast<unsigned long long>(source->_WindowProperties.WindowId()), dropIndex);
        source->_stashed.draggedTab = tabImpl;
        source->_sendDraggedTabToWindow(winrt::to_hstring(_WindowProperties.WindowId()), gsl::narrow_cast<uint32_t>(dropIndex), std::nullopt);
        if (s_tornOut.item.get() == item)
        {
            s_tornOut.currentWindowId = _WindowProperties.WindowId();
            s_tornOut.mergedIntoVertical = false;
        }
    }

    // A torn-out tab released over another window's vertical tabs pane: TabView
    // only knows about horizontal tab strips, so merge it into that pane here.
    bool TerminalPage::_TryDropTornOutTabOnVerticalPane()
    {
        if (!s_tornOut.item.get() || s_tornOut.currentWindowId != s_tornOut.tornWindowId)
        {
            return false;
        }
        const auto holder = _FindPageByWindowId(s_tornOut.tornWindowId);
        if (!holder || holder->_tabs.Size() != 1)
        {
            return false;
        }

        POINT cursor{};
        if (!GetCursorPos(&cursor))
        {
            return false;
        }

        for (const auto& weak : s_livePages)
        {
            const auto target = weak.get();
            if (!target || target == holder || !target->_verticalTabsEnabled || !target->_hostingHwnd ||
                !IsWindowVisible(*target->_hostingHwnd) || IsIconic(*target->_hostingHwnd))
            {
                continue;
            }
            try
            {
                const auto pane = target->_TabsPane();
                const auto root = pane.XamlRoot();
                if (!root)
                {
                    continue;
                }
                POINT client = cursor;
                ScreenToClient(*target->_hostingHwnd, &client);
                const auto scale = static_cast<float>(root.RasterizationScale());
                const winrt::Windows::Foundation::Point pt{ client.x / scale, client.y / scale };
                const auto bounds = pane.TransformToVisual(nullptr).TransformBounds({ 0, 0, static_cast<float>(pane.ActualWidth()), static_cast<float>(pane.ActualHeight()) });
                if (pt.X < bounds.X || pt.X >= bounds.X + bounds.Width ||
                    pt.Y < bounds.Y || pt.Y >= bounds.Y + bounds.Height)
                {
                    continue;
                }

                auto index = static_cast<uint32_t>(-1);
                const auto list = target->_TabsList();
                for (uint32_t i = 0; i < target->_verticalTabItems.Size(); i++)
                {
                    if (const auto container = list.ContainerFromIndex(i).try_as<ListViewItem>())
                    {
                        const auto r = container.TransformToVisual(nullptr).TransformBounds({ 0, 0, static_cast<float>(container.ActualWidth()), static_cast<float>(container.ActualHeight()) });
                        if (target->_tabsAtBottom ? pt.X < r.X + r.Width / 2 : pt.Y < r.Y + r.Height / 2)
                        {
                            index = i;
                            break;
                        }
                    }
                }

                holder->_stashed.draggedTab = holder->_GetFocusedTabImpl();
                if (!holder->_stashed.draggedTab)
                {
                    return false;
                }
                holder->_sendDraggedTabToWindow(winrt::to_hstring(target->_WindowProperties.WindowId()), index, std::nullopt);
                return true;
            }
            CATCH_LOG();
        }
        return false;
    }

    // TabView reorders its own TabItems while dragging with CanTearOutTabs; it
    // does not raise TabDragStarting/Completed, so mirror the order into _tabs.
    void TerminalPage::_SyncTabsToTabViewOrder()
    {
        const auto items = _tabView.TabItems();
        const auto count = items.Size();
        if (count != _tabs.Size())
        {
            return;
        }

        std::vector<winrt::TerminalApp::Tab> ordered;
        ordered.reserve(count);
        auto changed = false;
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto tab = _GetTabByTabViewItem(items.GetAt(i));
            if (!tab)
            {
                return;
            }
            changed |= (tab != _tabs.GetAt(i));
            ordered.emplace_back(tab);
        }

        if (changed)
        {
            _tabs.ReplaceAll(ordered);
            _UpdateTabIndices();
        }
    }

    /// <summary>
    /// Creates a sub flyout menu for profile items in the split button menu that when clicked will show a menu item for
    /// Run as Administrator
    /// </summary>
    /// <param name="profileIndex">The index for the profileMenuItem</param>
    /// <returns>MenuFlyout that will show when the context is request on a profileMenuItem</returns>
    WUX::Controls::MenuFlyout TerminalPage::_CreateRunAsAdminFlyout(int profileIndex)
    {
        // Create the MenuFlyout and set its placement
        WUX::Controls::MenuFlyout profileMenuItemFlyout{};
        profileMenuItemFlyout.Placement(WUX::Controls::Primitives::FlyoutPlacementMode::BottomEdgeAlignedRight);

        // Create the menu item and an icon to use in the menu
        WUX::Controls::MenuFlyoutItem runAsAdminItem{};
        WUX::Controls::FontIcon adminShieldIcon{};

        adminShieldIcon.Glyph(L"\xEA18");
        adminShieldIcon.FontFamily(Media::FontFamily{ L"Segoe Fluent Icons, Segoe MDL2 Assets" });

        runAsAdminItem.Icon(adminShieldIcon);
        runAsAdminItem.Text(RS_(L"RunAsAdminFlyout/Text"));

        // Click handler for the flyout item
        runAsAdminItem.Click([profileIndex, weakThis{ get_weak() }](auto&&, auto&&) {
            if (auto page{ weakThis.get() })
            {
                TraceLoggingWrite(
                    g_hTerminalAppProvider,
                    "NewTabMenuItemElevateSubmenuItemClicked",
                    TraceLoggingDescription("Event emitted when the elevate submenu item from the new tab menu is invoked"),
                    TraceLoggingValue(page->NumberOfTabs(), "TabCount", "The count of tabs currently opened in this window"),
                    TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
                    TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));

                NewTerminalArgs args{ profileIndex };
                args.Elevate(true);
                page->_OpenNewTerminalViaDropdown(args);
            }
        });

        profileMenuItemFlyout.Items().Append(runAsAdminItem);

        return profileMenuItemFlyout;
    }

    // A key chord the way the menus show it ("Ctrl+Shift+P"). Keys without a character, such as F1, use the settings-file form.
    winrt::hstring TerminalPage::KeyChordDisplayText(const KeyChord& keyChord)
    {
        const auto mappedCh = MapVirtualKeyW(keyChord.Vkey(), MAPVK_VK_TO_CHAR);
        if (mappedCh == 0)
        {
            return KeyChordSerialization::ToString(keyChord);
        }
        return winrt::hstring{ _FormatOverrideShortcutText(keyChord.Modifiers()) + gsl::narrow_cast<wchar_t>(mappedCh) };
    }

    // GetKeyBindingForAction still returns a default key that the user unbound ("id": null) or gave to
    // another action, so only show it if it still runs the action; otherwise use any key that does.
    winrt::hstring TerminalPage::BoundKeyChordText(const ActionMap& actionMap, const std::wstring_view actionId)
    {
        const winrt::hstring id{ actionId };
        auto keyChord{ actionMap.GetKeyBindingForAction(id) };
        if (keyChord)
        {
            const auto cmd{ actionMap.GetActionByKeyChord(keyChord) };
            if (!cmd || cmd.ID() != id)
            {
                const auto all{ actionMap.AllKeyBindingsForAction(id) };
                keyChord = all.Size() ? all.GetAt(0) : nullptr;
            }
        }
        return keyChord ? KeyChordDisplayText(keyChord) : winrt::hstring{};
    }

    void TerminalPage::ToggleVerticalTabsPane()
    {
        // The bottom strip doesn't collapse.
        if (_verticalTabsEnabled && !_tabsAtBottom && VerticalTabsPane())
        {
            _SetVerticalTabsPaneCollapsed(!_verticalTabsPaneCollapsed);
        }
    }

    // The pane's width as set (it changes before layout catches up), or as laid out.
    double TerminalPage::VerticalTabsPaneWidth()
    {
        const auto pane = VerticalTabsEnabled() ? VerticalTabsPane() : nullptr;
        if (!pane)
        {
            return 0.0;
        }
        const auto width = pane.Width();
        return std::isnan(width) ? pane.ActualWidth() : width;
    }

    void TerminalPage::_HandleToggleVerticalTabsPane(const IInspectable& /*sender*/, const ActionEventArgs& args)
    {
        // Without a sidebar (no vertical tabs, or tabs at the bottom), let the key reach the shell.
        if (!_verticalTabsEnabled || _tabsAtBottom)
        {
            args.Handled(false);
            return;
        }
        ToggleVerticalTabsPane();
        args.Handled(true);
    }

    // Collapses the vertical tabs pane to an icon rail, or opens it again.
    void TerminalPage::_SetVerticalTabsPaneCollapsed(const bool collapsed, const bool animate)
    {
        const auto changed = _verticalTabsPaneCollapsed != collapsed;
        _verticalTabsPaneCollapsed = collapsed;

        if (_fullBleedChrome)
        {
            if (changed)
            {
                // After a click, the toggle's icon goes all the way to its new
                // state instead of stopping at the hover preview under the pointer.
                _railTogglePressed = false;
                _railToggleSuppressHover = _railToggleHovered;
            }
            if (!_tabsAtBottom)
            {
                _SetRailCollapsed(collapsed, animate);
            }
            VerticalTabsPaneChanged.raise(*this, nullptr);
            return;
        }

        VerticalTabsColumn().Width(GridLengthHelper::Auto());
        VerticalTabsPane().Width(collapsed ? 56 : 240);

        const auto resources = Resources();
        const auto templateKey = collapsed ? L"VerticalTabCompactTemplate" : L"VerticalTabTemplate";
        VerticalTabsList().ItemTemplate(resources.Lookup(winrt::box_value(templateKey)).as<DataTemplate>());

        if (collapsed)
        {
            if (_verticalTabsRevealStoryboard)
            {
                // Stop() puts the content back where it belongs.
                _verticalTabsRevealStoryboard.Stop();
            }
        }
        else if (animate)
        {
            _RevealVerticalTabsPane();
        }

        _UpdateVerticalTabsPaneToggle(animate);
        VerticalTabsPaneChanged.raise(*this, nullptr);
    }

    // The pane's own toggle is for windows whose title bar can't show one: tabs
    // aren't in the title bar, or focus mode or fullscreen hides the title bar.
    // Otherwise the title bar's toggle (TitlebarControl) does this job.
    void TerminalPage::_UpdateVerticalTabsPaneToggle(const bool animate)
    {
        const auto toggle = VerticalTabsPaneToggle();
        if (!toggle)
        {
            return;
        }
        // The full-bleed sidebar has its own header, with its own toggle.
        const auto inPane = !_fullBleedChrome && (!_currentWindowSettings().ShowTabsInTitlebar() || _isInFocusMode || (_isFullscreen && !_showTabsFullscreen));
        // The header holds only this toggle.
        VerticalTabsPaneHeader().Visibility(inPane ? Visibility::Visible : Visibility::Collapsed);
        if (!inPane)
        {
            return;
        }

        const auto open = !_verticalTabsPaneCollapsed;
        toggle.IsChecked(open);
        toggle.ApplyTemplate();
        VisualStateManager::GoToState(toggle, open ? L"SidebarOpen" : L"SidebarClosed", animate && winrt::Windows::UI::ViewManagement::UISettings{}.AnimationsEnabled());

        const auto name = Automation::AutomationProperties::GetName(toggle);
        const auto keyChord = BoundKeyChordText(_settings.ActionMap(), L"Terminal.ToggleVerticalTabsPane");
        Controls::ToolTipService::SetToolTip(toggle, winrt::box_value(keyChord.empty() ? name : name + L" (" + keyChord + L")"));
        Automation::AutomationProperties::SetAcceleratorKey(toggle, keyChord);
    }

    // Opening the pane slides its content in from the rail while it fades in,
    // with the GitHub Copilot app's sidebar timing (640 ms, cubic-bezier(0.32, 0.72, 0, 1)).
    // The pane itself snaps to its new width, so the terminals resize only once.
    void TerminalPage::_RevealVerticalTabsPane()
    {
        using namespace winrt::Microsoft::UI::Xaml::Media::Animation;

        if (_currentWindowSettings().DisableAnimations() || !winrt::Windows::UI::ViewManagement::UISettings{}.AnimationsEnabled())
        {
            return;
        }

        if (!_verticalTabsRevealStoryboard)
        {
            DoubleAnimationUsingKeyFrames slide;
            DiscreteDoubleKeyFrame slideFrom;
            slideFrom.KeyTime(KeyTimeHelper::FromTimeSpan(0ms));
            slideFrom.Value(-(240.0 - 56.0));
            SplineDoubleKeyFrame slideTo;
            slideTo.KeyTime(KeyTimeHelper::FromTimeSpan(640ms));
            slideTo.Value(0.0);
            KeySpline spline;
            spline.ControlPoint1({ 0.32f, 0.72f });
            spline.ControlPoint2({ 0.0f, 1.0f });
            slideTo.KeySpline(spline);
            slide.KeyFrames().Append(slideFrom);
            slide.KeyFrames().Append(slideTo);
            Storyboard::SetTarget(slide, VerticalTabsPaneContentTransform());
            Storyboard::SetTargetProperty(slide, L"X");

            // Fully opaque halfway along the eased slide, about 100 ms in.
            DoubleAnimationUsingKeyFrames fade;
            DiscreteDoubleKeyFrame fadeFrom;
            fadeFrom.KeyTime(KeyTimeHelper::FromTimeSpan(0ms));
            fadeFrom.Value(0.0);
            LinearDoubleKeyFrame fadeTo;
            fadeTo.KeyTime(KeyTimeHelper::FromTimeSpan(100ms));
            fadeTo.Value(1.0);
            fade.KeyFrames().Append(fadeFrom);
            fade.KeyFrames().Append(fadeTo);
            Storyboard::SetTarget(fade, VerticalTabsPaneContent());
            Storyboard::SetTargetProperty(fade, L"Opacity");

            _verticalTabsRevealStoryboard = Storyboard{};
            _verticalTabsRevealStoryboard.Children().Append(slide);
            _verticalTabsRevealStoryboard.Children().Append(fade);
        }

        _verticalTabsRevealStoryboard.Stop();
        _verticalTabsRevealStoryboard.Begin();
    }

    // The pill covers the pane's top-right corner, where the terminal keeps its
    // scrollbar and search box. Don't offer it over those, or at all while the
    // search box is open, so a click meant for them can't close the pane.
    static bool _isOverTerminalControl(const IInspectable& source, const UIElement& stop)
    {
        const DependencyObject stopObject{ stop };
        for (auto element = source.try_as<DependencyObject>(); element && element != stopObject; element = Media::VisualTreeHelper::GetParent(element))
        {
            if (element.try_as<Controls::Primitives::ButtonBase>() || element.try_as<Controls::Primitives::ScrollBar>() ||
                element.try_as<TextBox>() || element.try_as<winrt::Microsoft::Terminal::Control::SearchBoxControl>())
            {
                return true;
            }
        }
        return false;
    }

    static bool _hasOpenSearchBox(const DependencyObject& element, const int depth = 0)
    {
        if (const auto searchBox = element.try_as<winrt::Microsoft::Terminal::Control::SearchBoxControl>())
        {
            return searchBox.Visibility() == Visibility::Visible;
        }
        if (depth > 32)
        {
            return false;
        }
        const auto count = Media::VisualTreeHelper::GetChildrenCount(element);
        for (int32_t i = 0; i < count; ++i)
        {
            if (_hasOpenSearchBox(Media::VisualTreeHelper::GetChild(element, i), depth + 1))
            {
                return true;
            }
        }
        return false;
    }

    // Hovering a pane is tracked on the tab content (including events the
    // terminal already handled), so the pill never takes input from the terminal
    // until it's actually shown.
    void TerminalPage::_PaneOverlayPointerMoved(const IInspectable& /*sender*/, const winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e)
    {
        if (e.Pointer().PointerDeviceType() != winrt::Microsoft::UI::Input::PointerDeviceType::Mouse)
        {
            return;
        }
        // Alt's release can happen outside the window; don't leave its pills behind.
        if (_altRevealActive && !_GetPressedModifierKeys().IsAltPressed())
        {
            _SetAltReveal(false);
        }
        const auto point = e.GetCurrentPoint(_tabContent);
        const auto props = point.Properties();
        // Leave selections and other drags alone.
        if (props.IsLeftButtonPressed() || props.IsRightButtonPressed() || props.IsMiddleButtonPressed())
        {
            return;
        }

        if (!PaneOverlayLayer())
        {
            std::ignore = FindName(L"PaneOverlayLayer");
            _InitializePaneCornerPill();
        }

        winrt::Windows::Foundation::Rect bounds{};
        const auto pos = point.Position();
        const auto hint = PaneCornerHint();
        const auto contentWidth = _tabContent.ActualWidth();
        if (_fullBleedChrome)
        {
            // The top center's 112x8 strip reveals the drag capsule. Once it's
            // shown, the capsule belongs to the window's input sink, so a timer
            // watches the cursor to put it away (_topCenterWatchTimer).
            if (!_topCenterHover && pos.Y < 8 && std::abs(pos.X - contentWidth / 2) <= 56)
            {
                _topCenterHover = true;
                _UpdateTopCenterPill();
                _topCenterWatchTimer.Start();
            }
            // The window's top-right 248x44 corner reveals the window's pill
            // (the open right sidebar has its window buttons in its header).
            if (_UsesUnifiedPill() && pos.X >= contentWidth - 248 && pos.Y < 44 && !_isOverTerminalControl(e.OriginalSource(), _tabContent))
            {
                hint.Visibility(Visibility::Collapsed);
                _pointerInPillCorner = true;
                _ShowWindowPill();
                return;
            }
        }

        const auto pane = _PaneUnderPoint(pos, bounds);
        if (!pane)
        {
            hint.Visibility(Visibility::Collapsed);
            _pointerInPillCorner = false;
            _ScheduleHidePaneCornerPill();
            return;
        }

        // The hot corner: 148x46 DIPs at the pane's top-right. With full-bleed
        // chrome, the window's pill owns the top-right pane's corner.
        const auto right = bounds.X + bounds.Width;
        const auto ownedByWindowPill = _UsesUnifiedPill() && right >= contentWidth - 1 && bounds.Y <= 1;
        const auto inCorner = !ownedByWindowPill && pos.X >= right - 148 && pos.Y < bounds.Y + 46;
        if (inCorner && !_isOverTerminalControl(e.OriginalSource(), _tabContent) &&
            (_pillPane.lock() == pane || !_hasOpenSearchBox(pane->GetRootElement())))
        {
            _pointerInPillCorner = true;
            _ShowPaneCornerPill(pane, bounds);
            return;
        }

        _pointerInPillCorner = false;
        const auto pillShownHere = _paneCornerPillShown && !_pillIsWindowPill && _pillPane.lock() == pane;
        // Full-bleed chrome marks every corner all the time (PaneWhisperLayer).
        if (_fullBleedChrome || inCorner || pillShownHere)
        {
            hint.Visibility(Visibility::Collapsed);
        }
        else if (hint.Visibility() == Visibility::Collapsed || _hintPane.lock() != pane)
        {
            // Placed once per pane, not on every move.
            const auto showHint = !_hasOpenSearchBox(pane->GetRootElement());
            if (showHint)
            {
                Canvas::SetLeft(hint, right - 8 - hint.Width());
                Canvas::SetTop(hint, bounds.Y + 8);
            }
            hint.Visibility(showHint ? Visibility::Visible : Visibility::Collapsed);
            _hintPane = pane;
        }
        _ScheduleHidePaneCornerPill();
    }

    void TerminalPage::_PaneOverlayPointerExited(const IInspectable& /*sender*/, const winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& /*e*/)
    {
        if (const auto hint = PaneCornerHint())
        {
            hint.Visibility(Visibility::Collapsed);
        }
        _pointerInPillCorner = false;
        _ScheduleHidePaneCornerPill();
    }

    void TerminalPage::_InitializePaneCornerPill()
    {
        _pillHideTimer = DispatcherQueue().CreateTimer();
        _pillHideTimer.Interval(120ms);
        _pillHideTimer.IsRepeating(false);
        _pillHideTimer.Tick([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get(); page && !page->_pointerInPillCorner && !page->_pointerInPill &&
                                                  !(page->_altRevealActive && page->_pillIsWindowPill))
            {
                page->_HidePaneCornerPill();
            }
        });

        const auto pill = PaneCornerPill();
        // Floats above the terminal like a flyout.
        pill.Shadow(Media::ThemeShadow{});
        pill.Translation({ 0.0f, 0.0f, 32.0f });
        pill.PointerEntered([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get())
            {
                page->_pointerInPill = true;
                page->_pillHideTimer.Stop();
            }
        });
        pill.PointerExited([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get())
            {
                page->_pointerInPill = false;
                page->_ShowPanePreview(nullptr);
                page->_ScheduleHidePaneCornerPill();
            }
        });

        // Each button runs the existing action (and so its key binding's
        // behavior) on the hovered pane, and previews what it will do.
        const auto wire = [this](const Button& button, const winrt::Microsoft::UI::Xaml::UIElement& preview, std::wstring_view actionId) {
            button.Click([weakThis = get_weak(), actionId](auto&&, auto&&) {
                if (const auto page = weakThis.get())
                {
                    page->_PaneCornerPillInvoke(actionId);
                }
            });
            button.PointerEntered([weakThis = get_weak(), preview](const IInspectable& sender, auto&&) {
                const auto page = weakThis.get();
                const auto control = sender.try_as<Controls::Control>();
                if (page && (!control || control.IsEnabled()))
                {
                    page->_ShowPanePreview(preview);
                }
            });
            button.PointerExited([weakThis = get_weak()](auto&&, auto&&) {
                if (const auto page = weakThis.get())
                {
                    page->_ShowPanePreview(nullptr);
                }
            });
        };
        wire(PaneSplitRightButton(), PaneSplitRightPreview(), L"Terminal.DuplicatePaneRight");
        wire(PaneSplitDownButton(), PaneSplitDownPreview(), L"Terminal.DuplicatePaneDown");
        wire(PanePopOutButton(), PanePopOutPreview(), L"Terminal.MovePaneToNewWindow");
        wire(PaneCloseButton(), PaneClosePreview(), L"Terminal.ClosePane");

        // The window's pill (full-bleed chrome) also stands in for the caption buttons.
        PillMinimizeButton().Click([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get())
            {
                page->AltKeyReleased();
                page->_HidePaneCornerPill();
                if (page->_hostingHwnd)
                {
                    PostMessageW(*page->_hostingHwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0);
                }
            }
        });
        PillMaximizeButton().Click([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get())
            {
                page->RequestSetMaximized(!page->_isMaximized);
            }
        });
        PillCloseWindowButton().Click([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get())
            {
                page->CloseWindow();
            }
        });

        _tabContent.SizeChanged([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get())
            {
                page->_HidePaneCornerPill();
                page->PaneCornerHint().Visibility(Visibility::Collapsed);
            }
        });
        _tabView.SelectionChanged([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get())
            {
                page->_HidePaneCornerPill();
            }
        });
    }

    // Finds the terminal pane of the focused tab under the given point (in
    // _tabContent coordinates) and returns its bounds in the same coordinates.
    std::shared_ptr<Pane> TerminalPage::_PaneUnderPoint(const winrt::Windows::Foundation::Point& point, winrt::Windows::Foundation::Rect& bounds)
    {
        const auto tab = _GetFocusedTabImpl();
        const auto rootPane = tab ? tab->GetRootPane() : nullptr;
        if (!rootPane)
        {
            return nullptr;
        }

        std::shared_ptr<Pane> found;
        rootPane->WalkTree([&](const std::shared_ptr<Pane>& pane) {
            if (found || !pane->GetContent().try_as<TerminalApp::TerminalPaneContent>())
            {
                return;
            }
            const auto root = pane->GetRootElement();
            // Panes hidden by a zoomed pane aren't in the tree.
            if (!root.IsLoaded() || root.ActualWidth() <= 0 || root.ActualHeight() <= 0)
            {
                return;
            }
            try
            {
                const auto r = root.TransformToVisual(_tabContent).TransformBounds({ 0, 0, static_cast<float>(root.ActualWidth()), static_cast<float>(root.ActualHeight()) });
                if (point.X >= r.X && point.X < r.X + r.Width && point.Y >= r.Y && point.Y < r.Y + r.Height)
                {
                    found = pane;
                    bounds = r;
                }
            }
            CATCH_LOG();
        });
        return found;
    }

    void TerminalPage::_ShowPaneCornerPill(const std::shared_ptr<Pane>& pane, const winrt::Windows::Foundation::Rect& bounds)
    {
        _pillHideTimer.Stop();
        _pillHideTimer.Interval(120ms);
        PaneCornerHint().Visibility(Visibility::Collapsed);

        const auto pill = PaneCornerPill();
        if (_paneCornerPillShown && !_pillIsWindowPill && _pillPane.lock() == pane)
        {
            return;
        }
        if (_paneCornerPillShown)
        {
            // It was showing somewhere else: start over here.
            _FadePaneWhisper(nullptr, true);
            _SlideFadeChrome(pill, PaneCornerPillTransform(), false, 0, -8, 0, 0);
        }
        _pillIsWindowPill = false;
        _pillPane = pane;
        _ShowPanePreview(nullptr);
        PaneWindowButtons().Visibility(Visibility::Collapsed);
        PaneCornerPillDivider().Visibility(Visibility::Visible);
        for (const auto& button : { PaneSplitRightButton(), PaneSplitDownButton(), PanePopOutButton(), PaneCloseButton() })
        {
            button.Visibility(Visibility::Visible);
        }
        PaneSplitRightButton().IsEnabled(true);
        PaneSplitDownButton().IsEnabled(true);
        PanePopOutButton().IsEnabled(true);
        PaneCloseButton().IsEnabled(true);

        // Tooltips show each action's current key, like the title bar does.
        const auto actionMap = _settings.ActionMap();
        const auto describe = [&](const Button& button, std::wstring_view actionId) {
            const auto name = Automation::AutomationProperties::GetName(button);
            const auto keyChord = BoundKeyChordText(actionMap, actionId);
            Controls::ToolTipService::SetToolTip(button, winrt::box_value(keyChord.empty() ? name : name + L" (" + keyChord + L")"));
            Automation::AutomationProperties::SetAcceleratorKey(button, keyChord);
        };
        describe(PaneSplitRightButton(), L"Terminal.DuplicatePaneRight");
        describe(PaneSplitDownButton(), L"Terminal.DuplicatePaneDown");
        describe(PanePopOutButton(), L"Terminal.MovePaneToNewWindow");
        describe(PaneCloseButton(), L"Terminal.ClosePane");

        // 8 DIPs in from the pane's top-right corner.
        pill.Visibility(Visibility::Visible);
        pill.Measure({ std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity() });
        const auto size = pill.DesiredSize();
        const auto maxLeft = std::max(4.0, _tabContent.ActualWidth() - size.Width - 8);
        const auto maxTop = std::max(4.0, _tabContent.ActualHeight() - size.Height - 8);
        Canvas::SetLeft(pill, std::clamp<double>(bounds.X + bounds.Width - size.Width - 8, 4.0, maxLeft));
        Canvas::SetTop(pill, std::clamp<double>(bounds.Y + 8, 4.0, maxTop));

        const auto previews = PanePreviewLayer();
        previews.Width(bounds.Width);
        previews.Height(bounds.Height);
        Canvas::SetLeft(previews, bounds.X);
        Canvas::SetTop(previews, bounds.Y);

        _SetPaneCornerPillShown(true);
    }

    void TerminalPage::_ScheduleHidePaneCornerPill()
    {
        if (_pillHideTimer && !_pointerInPillCorner && !_pointerInPill)
        {
            _pillHideTimer.Stop();
            _pillHideTimer.Start();
        }
    }

    void TerminalPage::_HidePaneCornerPill()
    {
        if (_pillHideTimer)
        {
            _pillHideTimer.Stop();
        }
        _pointerInPillCorner = false;
        _pointerInPill = false;
        if (PaneCornerPill())
        {
            _ShowPanePreview(nullptr);
            if (_paneCornerPillShown)
            {
                _SetPaneCornerPillShown(false);
            }
        }
        _pillPane.reset();
    }

    // Shows one of the pill's previews over the hovered pane, or none. The
    // split previews fade in and out; the borders just appear.
    void TerminalPage::_ShowPanePreview(const winrt::Microsoft::UI::Xaml::UIElement& preview)
    {
        for (const auto& element : std::array<winrt::Microsoft::UI::Xaml::UIElement, 2>{ PaneSplitRightPreview(), PaneSplitDownPreview() })
        {
            _AnimateChrome(element, { { element, UIElement::OpacityProperty(), L"Opacity", element == preview ? 1.0 : 0.0, 120 } });
        }
        for (const auto& element : std::array<winrt::Microsoft::UI::Xaml::UIElement, 2>{ PanePopOutPreview(), PaneClosePreview() })
        {
            _AnimateChrome(element, { { element, UIElement::OpacityProperty(), L"Opacity", element == preview ? 1.0 : 0.0, 0 } });
        }
    }

    // Focuses the hovered pane, then runs the action with that ID, exactly as
    // its key binding would.
    void TerminalPage::_PaneCornerPillInvoke(const std::wstring_view actionId)
    {
        const auto pane = _pillPane.lock();
        _HidePaneCornerPill();

        const auto tab = _GetFocusedTabImpl();
        const auto rootPane = tab ? tab->GetRootPane() : nullptr;
        const auto id = pane ? pane->Id() : std::nullopt;
        // The pill may be stale: its pane must still be in the focused tab.
        if (!rootPane || !id || rootPane->FindPane(*id) != pane || !tab->FocusPane(*id))
        {
            return;
        }
        if (const auto command = _settings.ActionMap().GetActionByID(winrt::hstring{ actionId }))
        {
            _actionDispatch->DoAction(command.ActionAndArgs());
        }
    }

    winrt::Windows::Foundation::Collections::IVectorView<winrt::Windows::Foundation::Rect> TerminalPage::ChromeDragRects() const
    {
        return winrt::single_threaded_vector<winrt::Windows::Foundation::Rect>(std::vector<winrt::Windows::Foundation::Rect>(_chromeDragRects)).GetView();
    }

    // XAML never sees Alt's key-up (WindowEmperor routes it through
    // OnDirectKeyEvent), so the window tells us here.
    void TerminalPage::AltKeyReleased()
    {
        _altRevealArmed = false;
        if (_altRevealTimer)
        {
            _altRevealTimer.Stop();
        }
        _SetAltReveal(false);
    }

    // Full-bleed chrome moves with cubic-bezier(0.2, 0.8, 0.2, 1), and snaps
    // when Windows animations or "disableAnimations" are off.
    bool TerminalPage::_ChromeAnimationsEnabled()
    {
        if (_currentWindowSettings().DisableAnimations())
        {
            return false;
        }
        if (!_uiSettings)
        {
            _uiSettings = winrt::Windows::UI::ViewManagement::UISettings{};
        }
        return _uiSettings.AnimationsEnabled();
    }

    // Animates each property from its current (maybe mid-animation) value to
    // its target. The target becomes the property's own value right away, so
    // a newer animation, or none at all, can take over at any point.
    void TerminalPage::_AnimateChrome(const IInspectable& key, std::initializer_list<ChromeAnimation> animations, std::function<void()> completed)
    {
        using namespace winrt::Microsoft::UI::Xaml::Media::Animation;

        std::vector<double> from;
        from.reserve(animations.size());
        for (const auto& a : animations)
        {
            from.push_back(winrt::unbox_value_or<double>(a.target.GetValue(a.property), a.to));
        }

        const auto id = winrt::get_abi(key.as<winrt::Windows::Foundation::IUnknown>());
        if (const auto it = _chromeStoryboards.find(id); it != _chromeStoryboards.end())
        {
            it->second.Stop();
            _chromeStoryboards.erase(it);
        }

        for (const auto& a : animations)
        {
            a.target.SetValue(a.property, winrt::box_value(a.to));
        }

        Storyboard storyboard{ nullptr };
        if (_ChromeAnimationsEnabled())
        {
            auto i = 0u;
            for (const auto& a : animations)
            {
                const auto start = from[i++];
                if (a.durationMs <= 0 || std::abs(start - a.to) < 0.001)
                {
                    continue;
                }
                DoubleAnimationUsingKeyFrames animation;
                animation.EnableDependentAnimation(true);
                animation.FillBehavior(FillBehavior::Stop);
                DiscreteDoubleKeyFrame first;
                first.KeyTime(KeyTimeHelper::FromTimeSpan(0ms));
                first.Value(start);
                animation.KeyFrames().Append(first);
                const auto keyTime = KeyTimeHelper::FromTimeSpan(std::chrono::milliseconds{ a.durationMs });
                if (a.cubicEaseOut)
                {
                    EasingDoubleKeyFrame last;
                    last.KeyTime(keyTime);
                    last.Value(a.to);
                    CubicEase ease;
                    ease.EasingMode(EasingMode::EaseOut);
                    last.EasingFunction(ease);
                    animation.KeyFrames().Append(last);
                }
                else
                {
                    SplineDoubleKeyFrame last;
                    last.KeyTime(keyTime);
                    last.Value(a.to);
                    KeySpline spline;
                    spline.ControlPoint1({ 0.2f, 0.8f });
                    spline.ControlPoint2({ 0.2f, 1.0f });
                    last.KeySpline(spline);
                    animation.KeyFrames().Append(last);
                }
                Storyboard::SetTarget(animation, a.target);
                Storyboard::SetTargetProperty(animation, winrt::hstring{ a.path });
                if (!storyboard)
                {
                    storyboard = Storyboard{};
                }
                storyboard.Children().Append(animation);
            }
        }

        if (!storyboard)
        {
            if (completed)
            {
                completed();
            }
            return;
        }

        storyboard.Completed([weakThis = get_weak(), id, completed](const IInspectable& sender, auto&&) {
            const auto page = weakThis.get();
            if (!page)
            {
                return;
            }
            const auto it = page->_chromeStoryboards.find(id);
            if (it != page->_chromeStoryboards.end() &&
                it->second.as<winrt::Windows::Foundation::IUnknown>() == sender.as<winrt::Windows::Foundation::IUnknown>())
            {
                page->_chromeStoryboards.erase(it);
                if (completed)
                {
                    completed();
                }
            }
        });
        _chromeStoryboards.emplace(id, storyboard);
        storyboard.Begin();
    }

    // Slides an element in from (or out to) an offset while it fades. Like the
    // prototype, an element that's (nearly) hidden always enters from its offset.
    void TerminalPage::_SlideFadeChrome(const UIElement& element, const TranslateTransform& transform, const bool show, const double offsetX, const double offsetY, const int slideMs, const int fadeMs, std::function<void()> completed)
    {
        if (show && element.Opacity() <= 0.02)
        {
            const auto id = winrt::get_abi(element.as<winrt::Windows::Foundation::IUnknown>());
            if (const auto it = _chromeStoryboards.find(id); it != _chromeStoryboards.end())
            {
                it->second.Stop();
                _chromeStoryboards.erase(it);
            }
            element.Opacity(0.0);
            transform.X(offsetX);
            transform.Y(offsetY);
        }
        _AnimateChrome(element,
                       {
                           { element, UIElement::OpacityProperty(), L"Opacity", show ? 1.0 : 0.0, fadeMs },
                           { transform, TranslateTransform::XProperty(), L"X", show ? 0.0 : offsetX, slideMs },
                           { transform, TranslateTransform::YProperty(), L"Y", show ? 0.0 : offsetY, slideMs },
                       },
                       std::move(completed));
    }

    // Full-bleed chrome ("tabsPosition" left, right or bottom): the tabs run
    // along one edge of the window and the host hides the title bar. The
    // sidebars are the vertical tabs pane, with their own header and a tray
    // of buttons while collapsed; the bottom is BottomTabsStrip. Top turns it off.
    void TerminalPage::_ApplyFullBleedChrome(const TabsPosition side)
    {
        const auto enabled = side != TabsPosition::Top;
        const auto changed = _fullBleedChrome != enabled || _fullBleedSide != side;
        const auto restyle = _fullBleedChrome != enabled || !_fullBleedInitialized;
        _fullBleedChrome = enabled;
        _fullBleedSide = side;

        if (changed)
        {
            // Leave every moving part where it's headed.
            for (auto& entry : _chromeStoryboards)
            {
                entry.second.Stop();
            }
            _chromeStoryboards.clear();
            _railAnimating = false;
            _HidePaneCornerPill();
            _altRevealArmed = false;
            _altRevealActive = false;
            _topCenterHover = false;
            if (_topCenterWatchTimer)
            {
                _topCenterWatchTimer.Stop();
            }
        }

        const auto right = side == TabsPosition::Right;
        const auto sidebar = side == TabsPosition::Left || right;
        if (const auto pane = VerticalTabsPane())
        {
            const auto list = VerticalTabsList();
            RailHeader().Visibility(side == TabsPosition::Left ? Visibility::Visible : Visibility::Collapsed);
            RailRightHeader().Visibility(right ? Visibility::Visible : Visibility::Collapsed);
            RailTrayHost().Visibility(sidebar ? Visibility::Visible : Visibility::Collapsed);
            RailFooterWorkspacesButton().Visibility(sidebar && _ShowWorkspacesButton() ? Visibility::Visible : Visibility::Collapsed);
            // While its width animates, the sidebar overlaps the terminals (see _SetRailCollapsed).
            Grid::SetColumn(pane, right ? 1 : 0);
            Grid::SetColumnSpan(pane, sidebar ? 2 : 1);
            pane.HorizontalAlignment(right ? winrt::Microsoft::UI::Xaml::HorizontalAlignment::Right : winrt::Microsoft::UI::Xaml::HorizontalAlignment::Left);
            pane.BorderThickness(right ? ThicknessHelper::FromLengths(1, 0, 0, 0) : ThicknessHelper::FromLengths(0, 0, 1, 0));
            Canvas::SetZIndex(pane, sidebar ? 1 : 0);
            const auto visual = winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(pane);
            visual.Clip(sidebar ? visual.Compositor().CreateInsetClip() : nullptr);

            if (restyle)
            {
                const auto resources = Resources();
                list.ItemContainerStyle(resources.Lookup(winrt::box_value(enabled ? L"RailTabItemStyle" : L"VerticalTabItemStyle")).as<winrt::Microsoft::UI::Xaml::Style>());
                if (enabled)
                {
                    list.ItemTemplate(resources.Lookup(winrt::box_value(L"RailTabTemplate")).as<DataTemplate>());
                }
                list.Padding(enabled ? ThicknessHelper::FromLengths(0, 2, 0, 4) : ThicknessHelper::FromLengths(0, 2, 0, 8));
                // The sidebar marks its selected tab itself (RailTabSelectedMark).
                const auto listResources = list.Resources();
                for (const auto key : { L"ListViewItemSelectionIndicatorBrush", L"ListViewItemSelectionIndicatorPointerOverBrush", L"ListViewItemSelectionIndicatorPressedBrush", L"ListViewItemSelectionIndicatorDisabledBrush" })
                {
                    const auto boxedKey = winrt::box_value(key);
                    if (enabled)
                    {
                        listResources.Insert(boxedKey, Media::SolidColorBrush{ StaticColors::Transparent });
                    }
                    else if (listResources.HasKey(boxedKey))
                    {
                        listResources.Remove(boxedKey);
                    }
                }
                // New item containers pick up the new style and resources.
                if (const auto source = list.ItemsSource())
                {
                    _syncingVerticalTabs = true;
                    list.ItemsSource(nullptr);
                    list.ItemsSource(source);
                    _syncingVerticalTabs = false;
                }
                _fullBleedInitialized = true;
            }
        }
        // A sidebar sizes its own column (_SetRailCollapsed); today's layout sizes to the pane.
        VerticalTabsColumn().Width(enabled ? GridLengthHelper::FromPixels(0) : GridLengthHelper::Auto());
        RightTabsColumn().Width(GridLengthHelper::FromPixels(0));
        _UpdateRailOverlapClip(sidebar);

        if (enabled)
        {
            _InitializeFullBleedChrome();
            FullBleedOverlay().Visibility(Visibility::Visible);
            _UpdateRailTooltips();
        }
        else if (const auto overlay = FullBleedOverlay())
        {
            overlay.Visibility(Visibility::Collapsed);
        }

        _UpdateTabView();
        if (VerticalTabsPane())
        {
            _SetVerticalTabsPaneCollapsed(_verticalTabsPaneCollapsed, false);
        }
        _UpdateWhisperBars();
        _UpdateBottomStripLayout();
        _UpdateTopCenterPill();
        _QueuePaneWhisperRefresh();
        _UpdateChromeDragRects();
    }

    void TerminalPage::_InitializeFullBleedChrome()
    {
        if (_topCenterWatchTimer)
        {
            return;
        }

        std::ignore = FindName(L"FullBleedOverlay");
        if (!PaneOverlayLayer())
        {
            std::ignore = FindName(L"PaneOverlayLayer");
            _InitializePaneCornerPill();
        }

        const auto capsule = TopCenterDragPill();
        capsule.Shadow(Media::ThemeShadow{});
        capsule.Translation({ 0.0f, 0.0f, 32.0f });

        _topCenterWatchTimer = DispatcherQueue().CreateTimer();
        _topCenterWatchTimer.Interval(60ms);
        _topCenterWatchTimer.IsRepeating(true);
        _topCenterWatchTimer.Tick([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get(); page && !page->_IsCursorInTopCenterZone())
            {
                page->_topCenterHover = false;
                page->_topCenterWatchTimer.Stop();
                page->_UpdateTopCenterPill();
            }
        });

        // A lone Alt held for a moment shows the pills; Alt+anything is a chord
        // for the shell or a key binding, and shows nothing.
        _altRevealTimer = DispatcherQueue().CreateTimer();
        _altRevealTimer.Interval(150ms);
        _altRevealTimer.IsRepeating(false);
        _altRevealTimer.Tick([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get(); page && page->_altRevealArmed)
            {
                page->_altRevealArmed = false;
                const auto modifiers = page->_GetPressedModifierKeys();
                if (modifiers.IsAltPressed() && !modifiers.IsCtrlPressed() && !modifiers.IsShiftPressed() && !modifiers.IsWinPressed())
                {
                    page->_SetAltReveal(true);
                }
            }
        });
        Root().AddHandler(UIElement::PreviewKeyDownEvent(),
                          winrt::box_value(winrt::Microsoft::UI::Xaml::Input::KeyEventHandler{ get_weak(), &TerminalPage::_ChromePreviewKeyDown }),
                          true);

        // The toggles' icons preview the next state on hover and give on press.
        const auto release = winrt::box_value(winrt::Microsoft::UI::Xaml::Input::PointerEventHandler{ [weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get(); page && page->_railTogglePressed)
            {
                page->_railTogglePressed = false;
                page->_UpdateRailToggleIcon(true);
            }
        } });
        for (const auto& toggle : { RailToggleButton(), RailRightToggleButton() })
        {
            toggle.PointerEntered([weakThis = get_weak()](auto&&, auto&&) {
                if (const auto page = weakThis.get())
                {
                    page->_railToggleHovered = true;
                    page->_railToggleSuppressHover = false;
                    page->_UpdateRailToggleIcon(true);
                }
            });
            toggle.PointerExited([weakThis = get_weak()](auto&&, auto&&) {
                if (const auto page = weakThis.get())
                {
                    page->_railToggleHovered = false;
                    page->_railTogglePressed = false;
                    page->_railToggleSuppressHover = false;
                    page->_UpdateRailToggleIcon(true);
                }
            });
            toggle.AddHandler(UIElement::PointerPressedEvent(),
                              winrt::box_value(winrt::Microsoft::UI::Xaml::Input::PointerEventHandler{ [weakThis = get_weak()](const IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e) {
                                  const auto page = weakThis.get();
                                  if (!page)
                                  {
                                      return;
                                  }
                                  if (e.Pointer().PointerDeviceType() == winrt::Microsoft::UI::Input::PointerDeviceType::Mouse &&
                                      !e.GetCurrentPoint(sender.try_as<UIElement>()).Properties().IsLeftButtonPressed())
                                  {
                                      return;
                                  }
                                  page->_railToggleHovered = true;
                                  page->_railTogglePressed = true;
                                  page->_railToggleSuppressHover = false;
                                  page->_UpdateRailToggleIcon(true);
                              } }),
                              true);
            toggle.AddHandler(UIElement::PointerReleasedEvent(), release, true);
            toggle.AddHandler(UIElement::PointerCanceledEvent(), release, true);
            toggle.AddHandler(UIElement::PointerCaptureLostEvent(), release, true);
        }

        // The open right sidebar's top-right 120x44 corner shows the window's buttons.
        const auto rightHeader = RailRightHeader();
        rightHeader.PointerMoved({ get_weak(), &TerminalPage::_RailRightHeaderPointerMoved });
        rightHeader.PointerExited([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get(); page && page->_UsesCaptionPill())
            {
                page->_pointerInPillCorner = false;
                page->_ScheduleHidePaneCornerPill();
            }
        });
        // The window's drag areas follow the tabs and the window's size.
        _verticalTabItems.VectorChanged([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get(); page && page->_fullBleedChrome)
            {
                page->DispatcherQueue().TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weakThis]() {
                    if (const auto self = weakThis.get())
                    {
                        self->_UpdateChromeDragRects();
                    }
                });
            }
        });
        _tabContent.SizeChanged([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get(); page && page->_fullBleedChrome)
            {
                page->_UpdateRailOverlapClip(true);
                page->_QueuePaneWhisperRefresh();
                page->_UpdateChromeDragRects();
            }
        });
        // The corner marks follow the focused tab's panes, and step aside for a search box.
        _tabView.SelectionChanged([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get(); page && page->_fullBleedChrome)
            {
                page->_QueuePaneWhisperRefresh();
            }
        });
        _tabContent.GotFocus([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto page = weakThis.get(); page && page->_fullBleedChrome)
            {
                page->_QueuePaneWhisperRefresh();
            }
        });
    }

    // The sidebar's background is the title bar's material, which is usually
    // see-through (Mica). While it animates over the terminals, clip them to
    // its edge instead, so they don't show through it. The expressions follow
    // both elements' layout every frame, and only the sidebar's side applies.
    void TerminalPage::_UpdateRailOverlapClip(const bool enabled)
    {
        using namespace winrt::Microsoft::UI::Composition;
        const auto pane = VerticalTabsPane();
        const auto contentVisual = winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(_tabContent);
        // The bottom strip never overlaps; the hidden sidebar keeps its last size.
        if (!enabled || !pane || _tabsAtBottom)
        {
            contentVisual.Clip(nullptr);
            return;
        }
        if (!_railOverlapClip)
        {
            const auto compositor = contentVisual.Compositor();
            const auto props = compositor.CreatePropertySet();
            props.InsertScalar(L"Left", 1.0f);
            props.InsertScalar(L"Right", 0.0f);
            const auto clip = compositor.CreateInsetClip();
            const auto paneVisual = winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(pane);
            const auto start = [&](const wchar_t* property, const wchar_t* expressionText) {
                const auto expression = compositor.CreateExpressionAnimation(expressionText);
                expression.SetReferenceParameter(L"pane", paneVisual);
                expression.SetReferenceParameter(L"content", contentVisual);
                expression.SetReferenceParameter(L"props", props);
                clip.StartAnimation(property, expression);
            };
            start(L"LeftInset", L"props.Left * Max(0, pane.Offset.X + pane.Size.X - content.Offset.X)");
            start(L"RightInset", L"props.Right * Max(0, content.Offset.X + content.Size.X - pane.Offset.X)");
            _railOverlapClip = clip;
            _railOverlapProps = props;
        }
        const auto right = _fullBleedSide == TabsPosition::Right;
        const auto props = _railOverlapProps.as<CompositionPropertySet>();
        props.InsertScalar(L"Left", right ? 0.0f : 1.0f);
        props.InsertScalar(L"Right", right ? 1.0f : 0.0f);
        contentVisual.Clip(_railOverlapClip.as<CompositionClip>());
    }

    // Collapses a full-bleed sidebar to its 50 DIP rail, or opens it to 264.
    // The sidebar animates its width over the terminals, which resize only
    // once: right away when it collapses, at the end when it expands.
    void TerminalPage::_SetRailCollapsed(const bool collapsed, const bool animate)
    {
        static constexpr auto expandedWidth = 264.0;
        static constexpr auto collapsedWidth = 50.0;
        static constexpr auto trayHeight = 68.0;
        // The right sidebar's toggle sits under its actions while collapsed, and right of them while open.
        static constexpr auto rightToggleOffset = 84.0;

        const auto pane = VerticalTabsPane();
        const auto right = _fullBleedSide == TabsPosition::Right;
        const auto column = right ? RightTabsColumn() : VerticalTabsColumn();
        const auto width = collapsed ? collapsedWidth : expandedWidth;
        const auto canAnimate = animate && pane.IsLoaded() && _ChromeAnimationsEnabled();

        // Hit testing flips right away, so outgoing buttons can't take stray clicks.
        RailExpandedActions().IsHitTestVisible(!collapsed && !right);
        RailRightExpandedActions().IsHitTestVisible(!collapsed && right);
        RailTrayHost().IsHitTestVisible(collapsed);
        // The footer keeps its icon in the collapsed rail; its label fades like the tabs' titles.
        RailFooterLabel().Opacity(collapsed ? 0.0 : 1.0);
        if (right)
        {
            // The right sidebar's window buttons move between its header (open)
            // and the window's pill (collapsed).
            if (_pillIsWindowPill)
            {
                _HidePaneCornerPill();
            }
            _UpdateWhisperBars();
            _QueuePaneWhisperRefresh();
        }
        _UpdateRailTabs(canAnimate);
        _UpdateRailToggleIcon(canAnimate);

        const auto actions = right ? RailRightExpandedActions() : RailExpandedActions();
        const auto actionsTransform = right ? RailRightExpandedActionsTransform() : RailExpandedActionsTransform();
        const auto otherActions = right ? RailExpandedActions() : RailRightExpandedActions();
        const auto otherActionsTransform = right ? RailExpandedActionsTransform() : RailRightExpandedActionsTransform();
        const auto toggleTransform = RailRightToggleTransform();
        const auto toggleX = right && !collapsed ? rightToggleOffset : 0.0;
        const auto tray = RailTray();
        _SlideFadeChrome(otherActions, otherActionsTransform, false, -10, 0, 0, 0);
        if (!canAnimate)
        {
            _railAnimating = false;
            _AnimateChrome(pane, {
                                     { pane, FrameworkElement::WidthProperty(), L"Width", width, 0 },
                                     { RailTrayHost(), FrameworkElement::HeightProperty(), L"Height", collapsed ? trayHeight : 0.0, 0 },
                                 });
            _AnimateChrome(toggleTransform, { { toggleTransform, TranslateTransform::XProperty(), L"X", toggleX, 0 } });
            column.Width(GridLengthHelper::FromPixels(width));
            _SlideFadeChrome(actions, actionsTransform, !collapsed, -10, 0, 0, 0);
            _SlideFadeChrome(tray, RailTrayTransform(), collapsed, 0, -8, 0, 0);
            _UpdateChromeDragRects();
            return;
        }

        if (collapsed)
        {
            column.Width(GridLengthHelper::FromPixels(collapsedWidth));
        }
        _railAnimating = true;
        _AnimateChrome(pane,
                       {
                           { pane, FrameworkElement::WidthProperty(), L"Width", width, 210, true },
                           { RailTrayHost(), FrameworkElement::HeightProperty(), L"Height", collapsed ? trayHeight : 0.0, 210, true },
                       },
                       [weakThis = get_weak(), collapsed, width, right]() {
                           if (const auto page = weakThis.get(); page && page->_fullBleedChrome && page->_verticalTabsPaneCollapsed == collapsed)
                           {
                               page->_railAnimating = false;
                               (right ? page->RightTabsColumn() : page->VerticalTabsColumn()).Width(GridLengthHelper::FromPixels(width));
                               page->_UpdateChromeDragRects();
                           }
                       });
        if (right)
        {
            _AnimateChrome(toggleTransform, { { toggleTransform, TranslateTransform::XProperty(), L"X", toggleX, 210 } });
        }

        // The header's actions slide away to the left as the tray drops in under the toggle, and back.
        if (collapsed)
        {
            _SlideFadeChrome(actions, actionsTransform, false, -10, 0, right ? 120 : 130, right ? 100 : 110);
            _SlideFadeChrome(tray, RailTrayTransform(), true, 0, -8, 190, 165);
        }
        else
        {
            _SlideFadeChrome(tray, RailTrayTransform(), false, 0, -8, 130, 110);
            _SlideFadeChrome(actions, actionsTransform, true, -10, 0, 190, 165);
        }
        _UpdateChromeDragRects();
    }

    // A sidebar tab keeps its badge in place; its title and close button fade
    // while the sidebar collapses (the template's OpacityTransition). Bottom
    // tabs show their close button only while selected or hovered. Both mark
    // the selected tab themselves.
    void TerminalPage::_SetRailTabContent(const ListViewItem& container, const bool animate)
    {
        const auto root = container.ContentTemplateRoot().try_as<FrameworkElement>();
        if (!root)
        {
            return;
        }
        const auto find = [&](const std::wstring_view name) -> UIElement {
            if (const auto found = root.FindName(name).try_as<UIElement>())
            {
                return found;
            }
            return _findDescendantByName(root, name);
        };
        const auto tab = container.Content().try_as<TerminalApp::Tab>();
        const auto selected = tab && tab == _GetFocusedTab();
        if (const auto content = find(L"RailTabExpandedContent"))
        {
            const auto open = !_verticalTabsPaneCollapsed;
            const auto opacity = open ? 1.0 : 0.0;
            if (content.Opacity() != opacity)
            {
                if (animate)
                {
                    content.Opacity(opacity);
                }
                else
                {
                    const auto transition = content.OpacityTransition();
                    content.OpacityTransition(nullptr);
                    content.Opacity(opacity);
                    content.OpacityTransition(transition);
                }
            }
            content.IsHitTestVisible(open);
        }
        for (const auto name : { L"RailTabSelectedMark", L"BottomTabSelectedMark" })
        {
            if (const auto mark = find(name))
            {
                mark.Visibility(selected ? Visibility::Visible : Visibility::Collapsed);
            }
        }
        if (const auto close = find(L"BottomTabCloseButton"))
        {
            const auto hovered = _hoveredBottomTab.get() == root;
            close.Visibility(selected || hovered ? Visibility::Visible : Visibility::Collapsed);
        }
    }

    void TerminalPage::_UpdateRailTabs(const bool animate)
    {
        const auto list = _TabsList();
        if (!list)
        {
            return;
        }
        const auto count = list.Items().Size();
        for (uint32_t i = 0; i < count; ++i)
        {
            if (const auto container = list.ContainerFromIndex(i).try_as<ListViewItem>())
            {
                _SetRailTabContent(container, animate);
            }
        }
    }

    void TerminalPage::_BottomTabPointerEntered(const IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& /*e*/)
    {
        if (const auto root = sender.try_as<FrameworkElement>())
        {
            _hoveredBottomTab = winrt::make_weak(root);
            if (const auto close = root.FindName(L"BottomTabCloseButton").try_as<UIElement>())
            {
                close.Visibility(Visibility::Visible);
            }
        }
    }

    void TerminalPage::_BottomTabPointerExited(const IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& /*e*/)
    {
        if (const auto root = sender.try_as<FrameworkElement>())
        {
            if (_hoveredBottomTab.get() == root)
            {
                _hoveredBottomTab = {};
            }
            if (const auto close = root.FindName(L"BottomTabCloseButton").try_as<UIElement>())
            {
                const auto tab = root.DataContext().try_as<TerminalApp::Tab>();
                close.Visibility(tab && tab == _GetFocusedTab() ? Visibility::Visible : Visibility::Collapsed);
            }
        }
    }

    // The bottom strip's tabs get the room its buttons and the drag space
    // (at least 36 DIPs) leave, and scroll past that.
    void TerminalPage::_UpdateBottomStripLayout()
    {
        const auto strip = _tabsAtBottom ? BottomTabsStrip() : nullptr;
        if (!strip)
        {
            return;
        }
        const auto actions = BottomTabsActions();
        const auto end = BottomTabsEndActions();
        const auto used = 12.0 + actions.ActualWidth() + 12.0 + 36.0 + end.ActualWidth() + 12.0;
        BottomTabsList().MaxWidth(std::max(0.0, strip.ActualWidth() - used));
    }

    bool TerminalPage::_ShowWorkspacesButton()
    {
        if (const auto theme = _settings.GlobalSettings().CurrentTheme(_currentWindowSettings()))
        {
            return theme.Window() ? theme.Window().ShowWorkspacesButton() : true;
        }
        return true;
    }

    // The [| ] icon: its divider shrinks to a floating bar while the sidebar
    // is collapsed. Hovering previews the other state; pressing gives a little.
    // The right sidebar's icon is the mirror image, [ |].
    void TerminalPage::_UpdateRailToggleIcon(const bool animate)
    {
        const auto right = _fullBleedSide == TabsPosition::Right;
        const auto icon = right ? RailRightToggleIcon() : RailToggleIcon();
        if (!icon)
        {
            return;
        }
        // The divider moves toward its own edge as it shrinks.
        const auto direction = right ? 1.0 : -1.0;
        const auto collapsed = _verticalTabsPaneCollapsed;
        const auto hover = _railToggleHovered && !_railToggleSuppressHover;
        double barScaleY;
        double barX;
        double scale;
        double opacity;
        int durationMs;
        if (_railTogglePressed)
        {
            scale = 0.92;
            opacity = 1.0;
            durationMs = 90;
            barScaleY = collapsed ? 0.74 : 0.80;
            barX = direction * (collapsed ? 0.5 : 1.0);
        }
        else if (hover)
        {
            scale = 1.0;
            opacity = 1.0;
            durationMs = 140;
            barScaleY = collapsed ? 0.62 : 0.94;
            barX = direction * (collapsed ? 1.0 : 0.5);
        }
        else
        {
            scale = 1.0;
            opacity = _railToggleHovered ? 1.0 : 0.84;
            durationMs = 190;
            barScaleY = collapsed ? 0.5 : 1.0;
            barX = collapsed ? direction * 1.4 : 0.0;
        }
        if (!animate)
        {
            durationMs = 0;
        }
        const auto iconScale = right ? RailRightToggleIconScale() : RailToggleIconScale();
        const auto divider = right ? RailRightToggleIconDividerTransform() : RailToggleIconDividerTransform();
        _AnimateChrome(icon, {
                                 { iconScale, ScaleTransform::ScaleXProperty(), L"ScaleX", scale, durationMs },
                                 { iconScale, ScaleTransform::ScaleYProperty(), L"ScaleY", scale, durationMs },
                                 { icon, UIElement::OpacityProperty(), L"Opacity", opacity, durationMs },
                                 { divider, CompositeTransform::ScaleYProperty(), L"ScaleY", barScaleY, durationMs },
                                 { divider, CompositeTransform::TranslateXProperty(), L"TranslateX", barX, durationMs },
                             });
    }

    // Tooltips show each button's current key, like the title bar does.
    void TerminalPage::_UpdateRailTooltips()
    {
        const auto actionMap = _settings.ActionMap();
        const auto describe = [&](const Button& button, std::wstring_view actionId) {
            if (!button)
            {
                return;
            }
            const auto name = Automation::AutomationProperties::GetName(button);
            const auto keyChord = BoundKeyChordText(actionMap, actionId);
            Controls::ToolTipService::SetToolTip(button, winrt::box_value(keyChord.empty() ? name : name + L" (" + keyChord + L")"));
            Automation::AutomationProperties::SetAcceleratorKey(button, keyChord);
        };
        const auto workspaces = _ShowWorkspacesButton() ? Visibility::Visible : Visibility::Collapsed;
        if (RailHeader())
        {
            describe(RailToggleButton(), L"Terminal.ToggleVerticalTabsPane");
            describe(RailRightToggleButton(), L"Terminal.ToggleVerticalTabsPane");
            describe(RailCommandPaletteButton(), L"Terminal.ToggleCommandPalette");
            describe(RailRightCommandPaletteButton(), L"Terminal.ToggleCommandPalette");
            describe(RailTrayCommandPaletteButton(), L"Terminal.ToggleCommandPalette");
            describe(RailNewTabButton(), L"Terminal.OpenNewTab");
            describe(RailRightNewTabButton(), L"Terminal.OpenNewTab");
            describe(RailTrayNewTabButton(), L"Terminal.OpenNewTab");
            describe(RailFooterWorkspacesButton(), L"Terminal.Workspaces");
            RailFooterWorkspacesButton().Visibility(_fullBleedChrome && !_tabsAtBottom ? workspaces : Visibility::Collapsed);
        }
        if (BottomTabsStrip())
        {
            describe(BottomNewTabButton(), L"Terminal.OpenNewTab");
            describe(BottomCommandPaletteButton(), L"Terminal.ToggleCommandPalette");
            BottomWorkspacesButton().Visibility(workspaces);
        }
    }

    // Without a title bar, these areas drag the window (the host's input sink
    // covers them): a sidebar header's empty space, the space under the
    // sidebar's tabs, the bottom strip's space after its buttons, and the top
    // center capsule while it's shown. In DIPs, relative to the page.
    void TerminalPage::_UpdateChromeDragRects()
    {
        std::vector<winrt::Windows::Foundation::Rect> rects;
        if (_fullBleedChrome && !_isFullscreen)
        {
            const auto root = Root();
            const auto bounds = [&](const FrameworkElement& element) -> std::optional<winrt::Windows::Foundation::Rect> {
                if (!element || element.Visibility() != Visibility::Visible || element.ActualWidth() <= 1 || element.ActualHeight() <= 1)
                {
                    return std::nullopt;
                }
                try
                {
                    return element.TransformToVisual(root).TransformBounds({ 0, 0, static_cast<float>(element.ActualWidth()), static_cast<float>(element.ActualHeight()) });
                }
                catch (...)
                {
                    return std::nullopt;
                }
            };

            const auto pane = VerticalTabsPane();
            if (_tabsAtBottom)
            {
                if (const auto strip = BottomTabsStrip())
                {
                    if (const auto gap = bounds(BottomTabsDragGap()))
                    {
                        rects.push_back(*gap);
                    }
                }
            }
            else if (pane && pane.Visibility() == Visibility::Visible && !_railAnimating)
            {
                if (!_verticalTabsPaneCollapsed)
                {
                    if (_fullBleedSide == TabsPosition::Right)
                    {
                        // Stop short of the corner where the window's buttons appear.
                        if (const auto gap = bounds(RailRightHeaderDragGap()))
                        {
                            auto reserved = 120.0f;
                            if (_paneCornerPillShown && _pillIsWindowPill)
                            {
                                reserved = std::max(reserved, static_cast<float>(PaneCornerPill().ActualWidth()) + 10.0f);
                            }
                            const auto gapRight = std::min(gap->X + gap->Width, static_cast<float>(root.ActualWidth()) - reserved);
                            if (gapRight - gap->X > 8.0f)
                            {
                                rects.push_back({ gap->X, gap->Y, gapRight - gap->X, gap->Height });
                            }
                        }
                    }
                    else if (const auto gap = bounds(RailHeaderDragGap()))
                    {
                        rects.push_back(*gap);
                    }
                }
                const auto list = VerticalTabsList();
                if (const auto listBounds = bounds(list))
                {
                    auto occupied = listBounds->Y + 4.0f;
                    if (const auto count = _verticalTabItems.Size())
                    {
                        if (const auto last = bounds(list.ContainerFromIndex(static_cast<int32_t>(count - 1)).try_as<FrameworkElement>()))
                        {
                            occupied = std::max(occupied, last->Y + last->Height + 6.0f);
                        }
                        else
                        {
                            occupied = listBounds->Y + 6.0f + count * 38.0f;
                        }
                    }
                    const auto remaining = listBounds->Y + listBounds->Height - occupied;
                    if (remaining >= 12.0f)
                    {
                        rects.push_back({ listBounds->X, occupied, listBounds->Width, remaining });
                    }
                }
            }

            // The capsule (88x20, 5 DIPs down) and the strip above it, from the
            // overlay's layout rather than the capsule's sliding transform.
            if (_topCenterPillShown)
            {
                if (const auto overlay = bounds(FullBleedOverlay()))
                {
                    rects.push_back({ overlay->X + (overlay->Width - 88.0f) / 2.0f, overlay->Y, 88.0f, 27.0f });
                }
            }
        }

        const auto same = rects.size() == _chromeDragRects.size() &&
                          std::equal(rects.begin(), rects.end(), _chromeDragRects.begin(), [](const auto& a, const auto& b) {
                              return a.X == b.X && a.Y == b.Y && a.Width == b.Width && a.Height == b.Height;
                          });
        if (!same)
        {
            _chromeDragRects = std::move(rects);
            VerticalTabsPaneChanged.raise(*this, nullptr);
        }
    }

    void TerminalPage::_QueuePaneWhisperRefresh()
    {
        if (_paneWhisperRefreshQueued)
        {
            return;
        }
        _paneWhisperRefreshQueued = true;
        DispatcherQueue().TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weakThis = get_weak()]() {
            if (const auto page = weakThis.get())
            {
                page->_paneWhisperRefreshQueued = false;
                page->_RefreshPaneWhispers();
            }
        });
    }

    // With full-bleed chrome, each pane's corner has a faint mark where its
    // pill appears, except the top-right pane's, which the window's pill owns.
    void TerminalPage::_RefreshPaneWhispers()
    {
        _paneWhisperRevokers.clear();
        _paneWhispers.clear();
        const auto layer = PaneWhisperLayer();
        if (!layer)
        {
            return;
        }
        layer.Children().Clear();
        const auto tab = _fullBleedChrome ? _GetFocusedTabImpl() : nullptr;
        const auto rootPane = tab ? tab->GetRootPane() : nullptr;
        const auto hint = PaneCornerHint();
        if (!rootPane || !hint)
        {
            return;
        }

        const auto width = _tabContent.ActualWidth();
        const auto brush = hint.Background();
        rootPane->WalkTree([&](const std::shared_ptr<Pane>& pane) {
            if (!pane->GetContent().try_as<TerminalApp::TerminalPaneContent>())
            {
                return;
            }
            const auto root = pane->GetRootElement();
            _paneWhisperRevokers.emplace_back(root.SizeChanged(winrt::auto_revoke, [weakThis = get_weak()](auto&&, auto&&) {
                if (const auto page = weakThis.get())
                {
                    page->_QueuePaneWhisperRefresh();
                }
            }));
            if (!root.IsLoaded() || root.ActualWidth() <= 0 || root.ActualHeight() <= 0 || _hasOpenSearchBox(root))
            {
                return;
            }
            try
            {
                const auto r = root.TransformToVisual(_tabContent).TransformBounds({ 0, 0, static_cast<float>(root.ActualWidth()), static_cast<float>(root.ActualHeight()) });
                if (_UsesUnifiedPill() && r.X + r.Width >= width - 1 && r.Y <= 1)
                {
                    return;
                }
                Controls::Border bar;
                bar.Width(20);
                bar.Height(3);
                bar.CornerRadius(CornerRadiusHelper::FromUniformRadius(1.5));
                bar.Background(brush);
                Canvas::SetLeft(bar, r.X + r.Width - 8 - 20);
                Canvas::SetTop(bar, r.Y + 8);
                if (_paneCornerPillShown && !_pillIsWindowPill && _pillPane.lock() == pane)
                {
                    bar.Opacity(0.0);
                }
                layer.Children().Append(bar);
                _paneWhispers.emplace_back(pane, bar);
            }
            CATCH_LOG();
        });
    }

    // A pane's corner mark fades out while its pill is showing.
    void TerminalPage::_FadePaneWhisper(const std::shared_ptr<Pane>& pane, const bool visible)
    {
        for (const auto& [whisperPane, bar] : _paneWhispers)
        {
            const auto target = (!visible && pane && whisperPane.lock() == pane) ? 0.0 : 1.0;
            if (bar.Opacity() != target)
            {
                _AnimateChrome(bar, { { bar, UIElement::OpacityProperty(), L"Opacity", target, target == 0.0 ? 120 : 140 } });
            }
        }
    }

    // The window's pill: the pane buttons act on the top-right pane, followed
    // by the window's own buttons. 6 DIPs in from the window's corner. With
    // the right sidebar open, the window's buttons alone slide into the
    // sidebar's header instead (the caption pill), 5 DIPs in.
    void TerminalPage::_ShowWindowPill()
    {
        if (!PaneOverlayLayer())
        {
            std::ignore = FindName(L"PaneOverlayLayer");
            _InitializePaneCornerPill();
        }
        _pillHideTimer.Stop();
        _pillHideTimer.Interval(130ms);

        const auto caption = _UsesCaptionPill();
        const auto width = _tabContent.ActualWidth();
        winrt::Windows::Foundation::Rect bounds{};
        const auto pane = caption ? nullptr : _PaneUnderPoint({ static_cast<float>(width - 2), 2.0f }, bounds);
        const auto pill = PaneCornerPill();
        if (_paneCornerPillShown && _pillIsWindowPill && _pillPane.lock() == pane)
        {
            return;
        }
        if (_paneCornerPillShown && !_pillIsWindowPill)
        {
            // It was on another pane: start over in the corner.
            _FadePaneWhisper(nullptr, true);
            _SlideFadeChrome(pill, PaneCornerPillTransform(), false, 0, -8, 0, 0);
        }
        _pillIsWindowPill = true;
        _pillPane = pane;
        _ShowPanePreview(nullptr);
        PaneCornerHint().Visibility(Visibility::Collapsed);
        PaneCornerPillDivider().Visibility(Visibility::Collapsed);
        const auto paneButtons = caption ? Visibility::Collapsed : Visibility::Visible;
        for (const auto& button : { PaneSplitRightButton(), PaneSplitDownButton(), PanePopOutButton(), PaneCloseButton() })
        {
            button.Visibility(paneButtons);
        }
        PaneWindowButtonsDivider().Visibility(paneButtons);
        PaneWindowButtons().Visibility(Visibility::Visible);
        _UpdateWindowPillButtons();

        const auto actionMap = _settings.ActionMap();
        const auto describe = [&](const Button& button, std::wstring_view actionId) {
            const auto name = Automation::AutomationProperties::GetName(button);
            const auto keyChord = BoundKeyChordText(actionMap, actionId);
            Controls::ToolTipService::SetToolTip(button, winrt::box_value(keyChord.empty() ? name : name + L" (" + keyChord + L")"));
            Automation::AutomationProperties::SetAcceleratorKey(button, keyChord);
        };
        describe(PaneSplitRightButton(), L"Terminal.DuplicatePaneRight");
        describe(PaneSplitDownButton(), L"Terminal.DuplicatePaneDown");
        describe(PanePopOutButton(), L"Terminal.MovePaneToNewWindow");
        describe(PaneCloseButton(), L"Terminal.ClosePane");

        pill.Visibility(Visibility::Visible);
        pill.Measure({ std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity() });
        const auto size = pill.DesiredSize();
        if (caption)
        {
            // The canvas covers the terminals; the window's corner is past the sidebar.
            const auto origin = PaneOverlayLayer().TransformToVisual(Root()).TransformPoint({ 0, 0 });
            Canvas::SetLeft(pill, Root().ActualWidth() - origin.X - size.Width - 5);
            Canvas::SetTop(pill, 5.0);
        }
        else
        {
            Canvas::SetLeft(pill, std::max(4.0, width - size.Width - 6));
            Canvas::SetTop(pill, 6.0);
        }

        if (pane)
        {
            const auto previews = PanePreviewLayer();
            previews.Width(bounds.Width);
            previews.Height(bounds.Height);
            Canvas::SetLeft(previews, bounds.X);
            Canvas::SetTop(previews, bounds.Y);
        }

        _SetPaneCornerPillShown(true);
    }

    // The pill slides down 8 DIPs as it fades in, and back up as it fades out.
    void TerminalPage::_SetPaneCornerPillShown(const bool shown)
    {
        const auto pill = PaneCornerPill();
        if (!pill)
        {
            return;
        }
        _paneCornerPillShown = shown;
        pill.IsHitTestVisible(shown);
        if (shown)
        {
            pill.Visibility(Visibility::Visible);
            _SlideFadeChrome(pill, PaneCornerPillTransform(), true, 0, -8, 165, 140);
        }
        else
        {
            _SlideFadeChrome(pill, PaneCornerPillTransform(), false, 0, -8, 135, 120, [weakThis = get_weak()]() {
                if (const auto page = weakThis.get(); page && !page->_paneCornerPillShown)
                {
                    page->PaneCornerPill().Visibility(Visibility::Collapsed);
                }
            });
        }
        _UpdateChromeBandHoles();

        // The resting mark where the window's buttons appear fades while they show.
        const auto windowShown = shown && _pillIsWindowPill;
        const auto captionWhisper = VerticalTabsPane() ? CaptionWhisperBar() : nullptr;
        for (const auto& whisper : { UnifiedWhisperBar(), captionWhisper })
        {
            if (whisper)
            {
                _AnimateChrome(whisper, { { whisper, UIElement::OpacityProperty(), L"Opacity", windowShown ? 0.0 : 1.0, windowShown ? 120 : 140 } });
            }
        }
        _FadePaneWhisper(_pillPane.lock(), !(shown && !_pillIsWindowPill));
        if (_UsesCaptionPill())
        {
            // The header's drag space makes room for the caption pill.
            _UpdateChromeDragRects();
        }
    }

    // The window's pill with pane buttons: everywhere but the open right
    // sidebar, which has the caption pill (window buttons only) instead.
    bool TerminalPage::_UsesUnifiedPill() const noexcept
    {
        return _fullBleedChrome && !_UsesCaptionPill();
    }

    bool TerminalPage::_UsesCaptionPill() const noexcept
    {
        return _fullBleedChrome && _fullBleedSide == TabsPosition::Right && !_verticalTabsPaneCollapsed;
    }

    // Each pill's resting mark shows only where that pill can appear.
    void TerminalPage::_UpdateWhisperBars()
    {
        if (const auto whisper = UnifiedWhisperBar())
        {
            whisper.Visibility(_UsesUnifiedPill() ? Visibility::Visible : Visibility::Collapsed);
        }
        if (VerticalTabsPane())
        {
            CaptionWhisperBar().Visibility(_UsesCaptionPill() ? Visibility::Visible : Visibility::Collapsed);
        }
    }

    void TerminalPage::_RailRightHeaderPointerMoved(const IInspectable& /*sender*/, const winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e)
    {
        if (!_UsesCaptionPill() || e.Pointer().PointerDeviceType() != winrt::Microsoft::UI::Input::PointerDeviceType::Mouse)
        {
            return;
        }
        const auto header = RailRightHeader();
        const auto inCorner = e.GetCurrentPoint(header).Position().X >= header.ActualWidth() - 120;
        if (inCorner)
        {
            _pointerInPillCorner = true;
            _ShowWindowPill();
        }
        else if (_pointerInPillCorner)
        {
            _pointerInPillCorner = false;
            _ScheduleHidePaneCornerPill();
        }
    }

    // Like the prototype, the window's pill can't close a lone pane (that would
    // close the tab); it has nothing to split when the tab isn't a terminal.
    void TerminalPage::_UpdateWindowPillButtons()
    {
        const auto maximize = PillMaximizeButton();
        if (!maximize)
        {
            return;
        }
        PillMaximizeGlyph().Glyph(_isMaximized ? L"\uE923" : L"\uE922");
        const auto name = _isMaximized ? RS_(L"PillRestoreButtonName") : RS_(L"PillMaximizeButtonName");
        Automation::AutomationProperties::SetName(maximize, name);
        Controls::ToolTipService::SetToolTip(maximize, winrt::box_value(name));

        if (_pillIsWindowPill)
        {
            const auto pane = _pillPane.lock();
            const auto tab = _GetFocusedTabImpl();
            PaneSplitRightButton().IsEnabled(pane != nullptr);
            PaneSplitDownButton().IsEnabled(pane != nullptr);
            PanePopOutButton().IsEnabled(pane != nullptr);
            PaneCloseButton().IsEnabled(pane != nullptr && tab && tab->GetLeafPaneCount() > 1);
        }
    }

    void TerminalPage::_SetAltReveal(const bool active)
    {
        const auto reveal = active && _fullBleedChrome;
        if (_altRevealActive == reveal)
        {
            return;
        }
        _altRevealActive = reveal;
        if (reveal)
        {
            _ShowWindowPill();
        }
        else if (_pillIsWindowPill && !_pointerInPillCorner && !_pointerInPill)
        {
            _HidePaneCornerPill();
        }
        _UpdateTopCenterPill();
    }

    // The capsule slides down into view, and while it shows, it (not the
    // terminal) gets the pointer: the host's input sink drags the window.
    void TerminalPage::_UpdateTopCenterPill()
    {
        const auto capsule = TopCenterDragPill();
        const auto show = _fullBleedChrome && capsule && !_isFullscreen && (_topCenterHover || _altRevealActive);
        if (show == _topCenterPillShown)
        {
            return;
        }
        _topCenterPillShown = show;
        if (capsule)
        {
            _SlideFadeChrome(capsule, TopCenterDragPillTransform(), show, 0, -8, show ? 165 : 135, show ? 140 : 120);
            const auto whisper = TopCenterWhisperBar();
            _AnimateChrome(whisper, { { whisper, UIElement::OpacityProperty(), L"Opacity", show ? 0.0 : 1.0, show ? 120 : 140 } });
        }
        _UpdateChromeDragRects();
    }

    // While the capsule shows, the input sink takes the pointer from XAML, so
    // check the cursor itself: within 8 DIPs of the 112x8 strip, down to 30.
    bool TerminalPage::_IsCursorInTopCenterZone()
    {
        const auto xamlRoot = XamlRoot();
        if (!_fullBleedChrome || !xamlRoot)
        {
            return false;
        }
        POINT cursor{};
        if (!GetCursorPos(&cursor))
        {
            return false;
        }
        try
        {
            const auto local = xamlRoot.CoordinateConverter().ConvertScreenToLocal(winrt::Windows::Graphics::PointInt32{ static_cast<int32_t>(cursor.x), static_cast<int32_t>(cursor.y) });
            const auto x = local.X;
            const auto y = local.Y;
            const auto origin = _tabContent.TransformToVisual(nullptr).TransformPoint({ 0, 0 });
            const auto center = origin.X + _tabContent.ActualWidth() / 2;
            return x >= center - 64 && x <= center + 64 && y >= -4 && y <= 30;
        }
        catch (...)
        {
            return false;
        }
    }

    void TerminalPage::_ChromePreviewKeyDown(const IInspectable& /*sender*/, const winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e)
    {
        if (!_fullBleedChrome)
        {
            return;
        }
        const auto key = e.OriginalKey();
        if (key == VirtualKey::Menu || key == VirtualKey::LeftMenu || key == VirtualKey::RightMenu)
        {
            if (!_altRevealArmed && !_altRevealActive && !e.KeyStatus().WasKeyDown && !_commandPaletteIs(Visibility::Visible))
            {
                const auto modifiers = _GetPressedModifierKeys();
                if (!modifiers.IsCtrlPressed() && !modifiers.IsShiftPressed() && !modifiers.IsWinPressed())
                {
                    _altRevealArmed = true;
                    _altRevealTimer.Stop();
                    _altRevealTimer.Start();
                }
            }
            return;
        }
        _altRevealArmed = false;
        _SetAltReveal(false);
    }

    void TerminalPage::_RailToggleClick(const IInspectable& /*sender*/, const RoutedEventArgs& /*e*/)
    {
        ToggleVerticalTabsPane();
    }

    // Menus open toward the window: up from the bottom strip, down from a sidebar.
    static Controls::Primitives::FlyoutShowOptions _chromeFlyoutOptions(const bool fromBottom)
    {
        Controls::Primitives::FlyoutShowOptions options;
        options.Placement(fromBottom ? Controls::Primitives::FlyoutPlacementMode::TopEdgeAlignedLeft : Controls::Primitives::FlyoutPlacementMode::BottomEdgeAlignedLeft);
        return options;
    }

    void TerminalPage::_RailWorkspacesClick(const IInspectable& sender, const RoutedEventArgs& /*e*/)
    {
        if (const auto target = sender.try_as<FrameworkElement>(); target && _workspaceFlyout)
        {
            // Both of its buttons (the sidebar's footer, the bottom strip) are at the window's bottom.
            auto options = _chromeFlyoutOptions(true);
            if (_fullBleedSide == TabsPosition::Right && !_tabsAtBottom)
            {
                options.Placement(Controls::Primitives::FlyoutPlacementMode::TopEdgeAlignedRight);
            }
            _workspaceFlyout.ShowAt(target, options);
        }
    }

    void TerminalPage::_RailCommandPaletteClick(const IInspectable& /*sender*/, const RoutedEventArgs& /*e*/)
    {
        OpenCommandPalette();
    }

    // The same as the title bar's new tab button: Alt opens a pane, Shift a window.
    void TerminalPage::_RailNewTabClick(const IInspectable& /*sender*/, const RoutedEventArgs& /*e*/)
    {
        _OpenNewTerminalViaDropdown(NewTerminalArgs());
    }

    void TerminalPage::_RailNewTabMenuClick(const IInspectable& sender, const RoutedEventArgs& /*e*/)
    {
        if (const auto target = sender.try_as<FrameworkElement>(); target && _newTabButton.Flyout())
        {
            _newTabButton.Flyout().ShowAt(target, _chromeFlyoutOptions(_tabsAtBottom));
        }
    }
    winrt::Windows::Foundation::Collections::IVectorView<winrt::Windows::Foundation::Rect> TerminalPage::ChromeBandHoles() const
    {
        return winrt::single_threaded_vector<winrt::Windows::Foundation::Rect>(std::vector<winrt::Windows::Foundation::Rect>(_chromeBandHoles)).GetView();
    }

    // The host's top resize band (and its drag areas) take the pointer from
    // XAML, so the host forwards its moves there (screen pixels). They get the
    // same test as _PaneOverlayPointerMoved: the top center's 112x8 DIP strip
    // reveals the drag capsule, and the watch timer puts it away.
    void TerminalPage::ChromeSinkPointerMoved(const winrt::Windows::Foundation::Point& screenPoint)
    {
        const auto xamlRoot = XamlRoot();
        if (!_fullBleedChrome || _topCenterHover || _isFullscreen || !xamlRoot || !_topCenterWatchTimer)
        {
            return;
        }
        try
        {
            // Screen to the island's own DIPs: the host window's client area starts a
            // frame line above the island, so its client coordinates were 1 px off (#30).
            const auto local = xamlRoot.CoordinateConverter().ConvertScreenToLocal(winrt::Windows::Graphics::PointInt32{ static_cast<int32_t>(std::lround(screenPoint.X)), static_cast<int32_t>(std::lround(screenPoint.Y)) });
            const auto origin = _tabContent.TransformToVisual(nullptr).TransformPoint({ 0, 0 });
            const auto x = local.X - origin.X;
            const auto y = local.Y - origin.Y;
            if (y < 8 && std::abs(x - _tabContent.ActualWidth() / 2) <= 56)
            {
                _topCenterHover = true;
                _UpdateTopCenterPill();
                _topCenterWatchTimer.Start();
            }
        }
        CATCH_LOG();
    }

    // While a pill shows (the window's, or a pane's), the host keeps its top
    // resize band off its buttons, so they all take clicks. Only the buttons:
    // the band still resizes above them, over the pill's border (#29).
    void TerminalPage::_UpdateChromeBandHoles()
    {
        std::vector<winrt::Windows::Foundation::Rect> holes;
        const auto pill = _paneCornerPillShown && _fullBleedChrome ? PaneCornerPill() : nullptr;
        if (const auto layer = pill ? PaneOverlayLayer() : nullptr)
        {
            try
            {
                const auto origin = layer.TransformToVisual(Root()).TransformPoint({ static_cast<float>(Canvas::GetLeft(pill)), static_cast<float>(Canvas::GetTop(pill)) });
                const auto size = pill.DesiredSize();
                const auto width = std::max(size.Width, static_cast<float>(pill.ActualWidth()));
                const auto height = std::max(size.Height, static_cast<float>(pill.ActualHeight()));
                const auto border = pill.BorderThickness();
                const auto padding = pill.Padding();
                const auto left = static_cast<float>(border.Left + padding.Left);
                const auto top = static_cast<float>(border.Top + padding.Top);
                const auto right = static_cast<float>(border.Right + padding.Right);
                const auto bottom = static_cast<float>(border.Bottom + padding.Bottom);
                holes.push_back({ origin.X + left, origin.Y + top, std::max(0.0f, width - left - right), std::max(0.0f, height - top - bottom) });
            }
            CATCH_LOG();
        }
        if (holes != _chromeBandHoles)
        {
            _chromeBandHoles = std::move(holes);
            VerticalTabsPaneChanged.raise(*this, nullptr);
        }
    }

    // Closing the settings sheet takes its focused element out of the tree,
    // and XAML then hands focus to the first tab stop (the workspace button,
    // with a focus rectangle). While focus is still in the sheet, give it to
    // the active pane instead (#27). Focus stays inside this window either way.
    void TerminalPage::_FocusPaneBeforeSheetCloses()
    {
        const auto root = _settingsSheet ? _settingsSheet.XamlRoot() : nullptr;
        if (!root)
        {
            return;
        }
        const winrt::Microsoft::UI::Xaml::DependencyObject sheet{ _settingsSheet };
        for (auto node = winrt::Microsoft::UI::Xaml::Input::FocusManager::GetFocusedElement(root).try_as<winrt::Microsoft::UI::Xaml::DependencyObject>(); node;
             node = winrt::Microsoft::UI::Xaml::Media::VisualTreeHelper::GetParent(node))
        {
            if (node == sheet)
            {
                if (const auto tab = _GetFocusedTab())
                {
                    tab.Focus(FocusState::Programmatic);
                }
                return;
            }
        }
    }

    // A list that scrolls (the bottom strip once its tabs don't fit, a sidebar taller
    // than the window) doesn't follow a selection set in code, so a tab switched to with
    // the keyboard or a command could stay out of view. Bring the focused tab into view.
    void TerminalPage::_SelectAndRevealTab(const ListView& list, const TerminalApp::Tab& tab)
    {
        list.SelectedItem(tab);
        list.ScrollIntoView(tab);
    }

}

namespace winrt::TerminalApp::implementation
{
    // Method Description:
    // - With tab tear-out on, the WinUI TabView makes its tab list a caption
    //   region, so right and middle clicks on a tab never reach XAML: the window
    //   receives them as non-client messages and hands them to us here.
    // - kind 0, right release: shows the tab's menu, or the rename box's text menu
    //   while renaming. Only those two own it: the title is a TextBlock, whose
    //   default text menu would win over the tab's and fails to open (#18).
    // - kind 1, middle press: remembers the tab under the point (the window then
    //   captures the mouse until the release).
    // - kind 2, middle release: closes the remembered tab only when released over
    //   that same tab, under the same rule as the XAML paths (TabViewItem closes
    //   when IsClosable; our own hook when close buttons are hidden). A release
    //   over another tab, or without a press on a tab, closes nothing.
    // - kind 3, middle gesture lost (capture taken away): forgets the press. Kind 4, a hit test only: true where kind 0 would show a menu (#18).
    // - kind 5, left double-click: renames the tab under the point, as TabViewItem.DoubleTapped
    //   does without tear-out (microsoft/terminal#6628). Inside the open rename box it's only
    //   taken, so the box keeps what's typed. Off a tab it's left to the window (maximize).
    // Arguments:
    // - position: the point in XAML host coordinates
    // - kind: see above
    // Return Value:
    // - true if a tab took it; false leaves the window's own handling (system menu).
    bool TerminalPage::TabRowNonClientClick(const winrt::Windows::Foundation::Point position, const uint32_t kind)
    {
        // Owned by this page: WindowEmperor runs every window on one thread, so no thread_local here.
        auto& middlePressed = _tabRowMiddlePressed;
        const auto pressed = middlePressed.get();
        if (kind >= 1 && kind <= 3)
        {
            middlePressed = nullptr;
        }
        if (kind == 3 || !_tabView)
        {
            return kind == 3;
        }
        UIElement flyoutOwner{ nullptr };
        MUX::Controls::TabViewItem item{ nullptr };
        for (const auto& element : Media::VisualTreeHelper::FindElementsInHostCoordinates(position, _tabView))
        {
            if (!flyoutOwner && element.ContextFlyout() && (element.try_as<MUX::Controls::TabViewItem>() || element.try_as<WUX::Controls::TextBox>()))
            {
                flyoutOwner = element;
            }
            item = element.try_as<MUX::Controls::TabViewItem>();
            if (item)
            {
                break;
            }
        }
        const auto tab = item ? _GetTabByTabViewItem(item) : nullptr;
        if (!tab)
        {
            return false;
        }
        if (kind == 4) { return static_cast<bool>(flyoutOwner); } if (kind == 5)
        {
            if (!(flyoutOwner && flyoutOwner.try_as<WUX::Controls::TextBox>()))
            {
                if (const auto tabImpl{ _GetTabImpl(tab) })
                {
                    tabImpl->ActivateTabRenamer();
                }
            }
            return true;
        }
        if (kind == 1)
        {
            middlePressed = winrt::make_weak(item);
            return true;
        }
        if (kind == 2)
        {
            if (pressed == item && (item.IsClosable() || _tabItemMiddleClickHookEnabled) && tab.Content())
            {
                _HandleCloseTabRequested(tab);
            }
            return true;
        }
        if (kind != 0 || !flyoutOwner)
        {
            return false;
        }
        const auto origin = flyoutOwner.TransformToVisual(nullptr).TransformPoint({});
        Controls::Primitives::FlyoutShowOptions options;
        options.Position(winrt::Windows::Foundation::Point{ position.X - origin.X, position.Y - origin.Y });
        flyoutOwner.ContextFlyout().ShowAt(flyoutOwner, options);
        return true;
    }
}
