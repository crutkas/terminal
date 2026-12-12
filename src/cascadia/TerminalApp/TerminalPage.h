// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <ThrottledFunc.h>

#include "TerminalPage.g.h"
#include "Tab.h"
#include "AppKeyBindings.h"
#include "AppCommandlineArgs.h"
#include "RenameWindowRequestedArgs.g.h"
#include "OpenWindowRequestedArgs.g.h"
#include "SummonWindowByIdRequestedArgs.g.h"
#include "RequestMoveContentArgs.g.h"
#include "LaunchPositionRequest.g.h"
#include "WindowListEntry.g.h"
#include "WindowListRequest.g.h"
#include "Toast.h"

#include "WindowsPackageManagerFactory.h"

#define DECLARE_ACTION_HANDLER(action) void _Handle##action(const IInspectable& sender, const Microsoft::Terminal::Settings::Model::ActionEventArgs& args);

namespace TerminalAppLocalTests
{
    class TabTests;
    class SettingsTests;
}

namespace Microsoft::Terminal::Core
{
    class ControlKeyStates;
}

namespace winrt::Microsoft::Terminal::Settings
{
    struct TerminalSettingsCreateResult;
}

namespace winrt::TerminalApp::implementation
{
    struct TerminalSettingsCache;

    inline constexpr uint32_t DefaultRowsToScroll{ 3 };

    enum StartupState : int
    {
        NotInitialized = 0,
        InStartup = 1,
        Initialized = 2
    };

    enum ScrollDirection : int
    {
        ScrollUp = 0,
        ScrollDown = 1
    };

    enum class ConfirmCloseDialogKind
    {
        Pane,
        Tab,
        MultiplePanes,
        MultipleTabs,
        Window,
        CloseAll
    };

    // A ConPTY connection for the first tab, launched while the window is still
    // being built. Only consumed by the pane created for `args`, and only if the
    // settings it was created from still produce the same process.
    struct PrespawnedConnection
    {
        winrt::Microsoft::Terminal::Settings::Model::CascadiaSettings settings{ nullptr };
        winrt::Microsoft::Terminal::Settings::Model::NewTerminalArgs args{ nullptr };
        winrt::guid profile{};
        winrt::hstring commandline;
        winrt::hstring startingDirectory;
        winrt::Microsoft::Terminal::TerminalConnection::ConptyConnection connection{ nullptr };
    };

    struct RenameWindowRequestedArgs : RenameWindowRequestedArgsT<RenameWindowRequestedArgs>
    {
        WINRT_PROPERTY(winrt::hstring, ProposedName);

    public:
        RenameWindowRequestedArgs(const winrt::hstring& name) :
            _ProposedName{ name } {};
    };

    struct OpenWindowRequestedArgs : OpenWindowRequestedArgsT<OpenWindowRequestedArgs>
    {
        WINRT_PROPERTY(winrt::hstring, Name);

    public:
        OpenWindowRequestedArgs(const winrt::hstring& name) :
            _Name{ name } {};
    };

    struct SummonWindowByIdRequestedArgs : SummonWindowByIdRequestedArgsT<SummonWindowByIdRequestedArgs>
    {
        WINRT_PROPERTY(uint64_t, WindowId);

    public:
        SummonWindowByIdRequestedArgs(uint64_t id) :
            _WindowId{ id } {};
    };

    struct RequestMoveContentArgs : RequestMoveContentArgsT<RequestMoveContentArgs>
    {
        WINRT_PROPERTY(winrt::hstring, Window);
        WINRT_PROPERTY(winrt::hstring, Content);
        WINRT_PROPERTY(uint32_t, TabIndex);
        WINRT_PROPERTY(winrt::Windows::Foundation::IReference<winrt::Windows::Foundation::Point>, WindowPosition);

    public:
        RequestMoveContentArgs(const winrt::hstring window, const winrt::hstring content, uint32_t tabIndex) :
            _Window{ window },
            _Content{ content },
            _TabIndex{ tabIndex } {};
    };

    struct LaunchPositionRequest : LaunchPositionRequestT<LaunchPositionRequest>
    {
        LaunchPositionRequest() = default;

        til::property<winrt::Microsoft::Terminal::Settings::Model::LaunchPosition> Position;
    };

    struct WindowListEntry : WindowListEntryT<WindowListEntry>
    {
        WindowListEntry() = default;

        til::property<uint64_t> Id;
        til::property<winrt::hstring> Name;
    };

    struct WindowListRequest : WindowListRequestT<WindowListRequest>
    {
        WindowListRequest() :
            _Entries{ winrt::single_threaded_vector<winrt::TerminalApp::WindowListEntry>() } {}

        winrt::Windows::Foundation::Collections::IVector<winrt::TerminalApp::WindowListEntry> Entries() const { return _Entries; }

    private:
        winrt::Windows::Foundation::Collections::IVector<winrt::TerminalApp::WindowListEntry> _Entries;
    };

    struct WinGetSearchParams
    {
        winrt::Microsoft::Management::Deployment::PackageMatchField Field;
        winrt::Microsoft::Management::Deployment::PackageFieldMatchOption MatchOption;
    };

    struct TerminalPage : TerminalPageT<TerminalPage>
    {
    public:
        TerminalPage(TerminalApp::WindowProperties properties, const TerminalApp::ContentManager& manager);

        // This implements shobjidl's IInitializeWithWindow, but due to a XAML Compiler bug we cannot
        // put it in our inheritance graph. https://github.com/microsoft/microsoft-ui-xaml/issues/3331
        STDMETHODIMP Initialize(HWND hwnd);

        void SetSettings(Microsoft::Terminal::Settings::Model::CascadiaSettings settings, bool needRefreshUI);

        void Create();
        Microsoft::UI::Xaml::Automation::Peers::AutomationPeer OnCreateAutomationPeer();

        bool ShouldImmediatelyHandoffToElevated(const Microsoft::Terminal::Settings::Model::CascadiaSettings& settings) const;
        void HandoffToElevated(const Microsoft::Terminal::Settings::Model::CascadiaSettings& settings);

        hstring Title();

        void TitlebarClicked(); bool TabRowNonClientClick(const winrt::Windows::Foundation::Point position, const uint32_t kind);
        void WindowVisibilityChanged(const bool showOrHide);

        float CalcSnappedDimension(const bool widthOrHeight, const float dimension) const;

        winrt::hstring ApplicationDisplayName();
        winrt::hstring ApplicationVersion();

        CommandPalette LoadCommandPalette();
        SuggestionsControl LoadSuggestionsUI();

        safe_void_coroutine RequestQuit();
        safe_void_coroutine CloseWindow();
        winrt::Microsoft::Terminal::Settings::Model::WindowLayout GetWindowLayout();
        void PersistState();
        std::vector<IPaneContent> Panes() const;

        void ToggleFocusMode();
        void ToggleFullscreen();
        void ToggleAlwaysOnTop();
        bool FocusMode() const;
        bool Fullscreen() const;
        bool AlwaysOnTop() const;
        bool ShowTabsFullscreen() const;
        void SetShowTabsFullscreen(bool newShowTabsFullscreen);
        void SetFullscreen(bool);
        void SetFocusMode(const bool inFocusMode);
        void Maximized(bool newMaximized);
        void RequestSetMaximized(bool newMaximized);

        void SetStartupActions(std::vector<Microsoft::Terminal::Settings::Model::ActionAndArgs> actions);
        void SetStartupConnection(winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection connection);
        void SetStartupShowWindowCommand(uint32_t command) noexcept;
        void SetPrespawnedConnection(PrespawnedConnection prespawn);
        static std::optional<PrespawnedConnection> PrespawnConnection(const Microsoft::Terminal::Settings::Model::CascadiaSettings& settings,
                                                                      const TerminalApp::WindowProperties& windowProperties,
                                                                      const std::vector<Microsoft::Terminal::Settings::Model::ActionAndArgs>& startupActions,
                                                                      const til::size launchSize,
                                                                      const bool isElevated);

        static std::vector<Microsoft::Terminal::Settings::Model::ActionAndArgs> ConvertExecuteCommandlineToActions(const Microsoft::Terminal::Settings::Model::ExecuteCommandlineArgs& args);

        winrt::TerminalApp::IDialogPresenter DialogPresenter() const;
        void DialogPresenter(winrt::TerminalApp::IDialogPresenter dialogPresenter);

        winrt::TerminalApp::TaskbarState TaskbarState() const;

        void IdentifyWindow();
        void OpenCommandPalette();
        static winrt::hstring KeyChordDisplayText(const winrt::Microsoft::Terminal::Control::KeyChord& keyChord);
        static winrt::hstring BoundKeyChordText(const winrt::Microsoft::Terminal::Settings::Model::ActionMap& actionMap, std::wstring_view actionId);
        void ToggleVerticalTabsPane();
        bool VerticalTabsEnabled() const noexcept { return _verticalTabsEnabled && !_tabsAtBottom; }
        bool VerticalTabsPaneOpen() const noexcept { return VerticalTabsEnabled() && !_verticalTabsPaneCollapsed; }
        double VerticalTabsPaneWidth();
        bool FullBleedChrome() const noexcept { return _fullBleedChrome; }
        winrt::Windows::Foundation::Collections::IVectorView<winrt::Windows::Foundation::Rect> ChromeDragRects() const;
        void AltKeyReleased();
        void ActionSaved(winrt::hstring input, winrt::hstring name, winrt::hstring keyChord);
        void ActionSaveFailed(winrt::hstring message);
        void ShowTerminalWorkingDirectory();
        void ChromeSinkPointerMoved(const winrt::Windows::Foundation::Point& screenPoint);
        safe_void_coroutine ProcessStartupActions(std::vector<Microsoft::Terminal::Settings::Model::ActionAndArgs> actions,
                                                  const winrt::hstring cwd = winrt::hstring{},
                                                  const winrt::hstring env = winrt::hstring{});
        safe_void_coroutine CreateTabFromConnection(winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection connection);
        winrt::Windows::Foundation::Collections::IVectorView<winrt::Windows::Foundation::Rect> ChromeBandHoles() const;
        TerminalApp::WindowProperties WindowProperties() const noexcept { return _WindowProperties; };

        bool CanDragDrop() const noexcept;
        bool IsRunningElevated() const noexcept;

        void OpenSettingsUI();
        void WindowActivated(const bool activated);
        bool FocusTab(const winrt::TerminalApp::Tab& tab);

        bool OnDirectKeyEvent(const uint32_t vkey, const uint8_t scanCode, const bool extended, const bool down);

        void AttachContent(winrt::Windows::Foundation::Collections::IVector<Microsoft::Terminal::Settings::Model::ActionAndArgs> args, uint32_t tabIndex);
        void SendContentToOther(winrt::TerminalApp::RequestReceiveContentArgs args);
        void SetTearOutStandby(bool standby) noexcept
        {
            if (_tearOutStandby && !standby)
            {
                _tearOutAdoptedTick = GetTickCount64();
            }
            _tearOutStandby = standby;
            _createdAsTearOutStandby |= standby;
        }

        uint32_t NumberOfTabs() const;

        til::property_changed_event PropertyChanged;

        // -------------------------------- WinRT Events ---------------------------------
        til::typed_event<IInspectable, IInspectable> TitleChanged;
        til::typed_event<IInspectable, IInspectable> CloseWindowRequested;
        til::typed_event<IInspectable, winrt::Microsoft::UI::Xaml::UIElement> SetTitleBarContent;
        til::typed_event<IInspectable, IInspectable> FocusModeChanged;
        til::typed_event<IInspectable, IInspectable> VerticalTabsPaneChanged;
        til::typed_event<IInspectable, IInspectable> FullscreenChanged;
        til::typed_event<IInspectable, IInspectable> ChangeMaximizeRequested;
        til::typed_event<IInspectable, IInspectable> AlwaysOnTopChanged;
        til::typed_event<IInspectable, IInspectable> RaiseVisualBell;
        til::typed_event<IInspectable, IInspectable> SetTaskbarProgress;
        til::typed_event<IInspectable, IInspectable> Initialized;
        til::typed_event<IInspectable, IInspectable> IdentifyWindowsRequested;
        til::typed_event<IInspectable, winrt::TerminalApp::RenameWindowRequestedArgs> RenameWindowRequested;
        til::typed_event<IInspectable, IInspectable> SummonWindowRequested;
        til::typed_event<IInspectable, winrt::TerminalApp::SummonWindowByIdRequestedArgs> SummonWindowByIdRequested;
        til::typed_event<IInspectable, winrt::TerminalApp::Tab> FocusTabRequested;
        til::typed_event<IInspectable, winrt::Microsoft::Terminal::Control::WindowSizeChangedEventArgs> WindowSizeChanged;

        til::typed_event<IInspectable, IInspectable> OpenSystemMenu;
        til::typed_event<IInspectable, IInspectable> QuitRequested;
        til::typed_event<IInspectable, winrt::Microsoft::Terminal::Control::ShowWindowArgs> ShowWindowChanged;
        til::typed_event<winrt::Windows::Foundation::IInspectable, winrt::Windows::Foundation::Collections::IVectorView<winrt::Microsoft::Terminal::Settings::Model::SettingsLoadWarnings>> ShowLoadWarningsDialog;

        til::typed_event<winrt::Windows::Foundation::IInspectable, winrt::TerminalApp::RequestMoveContentArgs> RequestMoveContent;
        til::typed_event<winrt::Windows::Foundation::IInspectable, winrt::TerminalApp::RequestReceiveContentArgs> RequestReceiveContent;
        til::typed_event<winrt::Windows::Foundation::IInspectable, winrt::TerminalApp::TearOutWindowRequestArgs> RequestTearOutWindow;

        til::typed_event<IInspectable, winrt::TerminalApp::LaunchPositionRequest> RequestLaunchPosition;
        til::typed_event<IInspectable, winrt::TerminalApp::WindowListRequest> RequestWindowList;
        til::typed_event<IInspectable, winrt::TerminalApp::OpenWindowRequestedArgs> RequestOpenWindow;
        til::typed_event<IInspectable, winrt::TerminalApp::WindowRequestedArgs> RequestNewWindow;

        WINRT_OBSERVABLE_PROPERTY(winrt::Microsoft::UI::Xaml::Media::Brush, TitlebarBrush, PropertyChanged.raise, nullptr); WINRT_OBSERVABLE_PROPERTY(bool, WindowAcrylic, PropertyChanged.raise, false);
        WINRT_OBSERVABLE_PROPERTY(winrt::Microsoft::UI::Xaml::Media::Brush, FrameBrush, PropertyChanged.raise, nullptr);

        WINRT_OBSERVABLE_PROPERTY(winrt::hstring, SavedActionName, PropertyChanged.raise, L"");
        WINRT_OBSERVABLE_PROPERTY(winrt::hstring, SavedActionKeyChord, PropertyChanged.raise, L"");
        WINRT_OBSERVABLE_PROPERTY(winrt::hstring, SavedActionCommandLine, PropertyChanged.raise, L"");

    private:
        friend struct TerminalPageT<TerminalPage>; // for Xaml to bind events
        std::optional<HWND> _hostingHwnd;

        // If you add controls here, but forget to null them either here or in
        // the ctor, you're going to have a bad time. It'll mysteriously fail to
        // activate the app.
        // ALSO: If you add any UIElements as roots here, make sure they're
        // updated in App::_ApplyTheme. The roots currently is _tabRow
        // (which is a root when the tabs are in the titlebar.)
        Microsoft::UI::Xaml::Controls::TabView _tabView{ nullptr };
        TerminalApp::TabRowControl _tabRow{ nullptr };
        Microsoft::UI::Xaml::Controls::Grid _tabContent{ nullptr };
        Microsoft::UI::Xaml::Controls::SplitButton _newTabButton{ nullptr };
        // The colors _SetNewTabButtonColor last applied to _newTabButton, if any.
        std::optional<std::pair<til::color, til::color>> _newTabButtonColors;
        Microsoft::UI::Xaml::Controls::MenuFlyout _workspaceFlyout{ nullptr };
        Microsoft::UI::Xaml::Controls::Button _workspaceDropdown{ nullptr };
        winrt::TerminalApp::ColorPickupFlyout _tabColorPicker{ nullptr };

        Microsoft::Terminal::Settings::Model::CascadiaSettings _settings{ nullptr };

        winrt::Windows::Foundation::Collections::IObservableVector<TerminalApp::Tab> _tabs;
        winrt::Windows::Foundation::Collections::IObservableVector<TerminalApp::Tab> _mruTabs;
        static winrt::com_ptr<Tab> _GetTabImpl(const TerminalApp::Tab& tab);

        void _UpdateTabIndices();

        TerminalApp::Tab _settingsTab{ nullptr };
        winrt::Microsoft::Terminal::Settings::Editor::MainPage _settingsSheet{ nullptr };

        bool _isInFocusMode{ false };
        bool _isFullscreen{ false };
        bool _isMaximized{ false };
        bool _isAlwaysOnTop{ false };
        bool _showTabsFullscreen{ false };

        std::optional<uint32_t> _loadFromPersistedLayoutIdx{};

        bool _rearranging{ false };
        std::optional<int> _rearrangeFrom{};
        std::optional<int> _rearrangeTo{};
        bool _removing{ false };

        bool _activated{ false };
        bool _visible{ true };
        bool _deferStartupFocus{ false };

        std::vector<std::vector<Microsoft::Terminal::Settings::Model::ActionAndArgs>> _previouslyClosedPanesAndTabs{};

        uint32_t _systemRowsToScroll{ DefaultRowsToScroll };

        // use a weak reference to prevent circular dependency with AppLogic
        winrt::weak_ref<winrt::TerminalApp::IDialogPresenter> _dialogPresenter;

        winrt::com_ptr<AppKeyBindings> _bindings{ winrt::make_self<implementation::AppKeyBindings>() };
        winrt::com_ptr<ShortcutActionDispatch> _actionDispatch{ winrt::make_self<implementation::ShortcutActionDispatch>() };

        winrt::Microsoft::UI::Xaml::Controls::Grid::LayoutUpdated_revoker _layoutUpdatedRevoker;
        StartupState _startupState{ StartupState::NotInitialized };

        std::vector<Microsoft::Terminal::Settings::Model::ActionAndArgs> _startupActions;
        winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection _startupConnection{ nullptr };
        std::optional<PrespawnedConnection> _prespawnedConnection;

        std::shared_ptr<Toast> _windowIdToast{ nullptr };
        std::shared_ptr<Toast> _actionSavedToast{ nullptr };
        std::shared_ptr<Toast> _actionSaveFailedToast{ nullptr };
        std::shared_ptr<Toast> _windowCwdToast{ nullptr };

        winrt::Microsoft::UI::Xaml::Controls::TextBox::LayoutUpdated_revoker _renamerLayoutUpdatedRevoker;
        int _renamerLayoutCount{ 0 };
        bool _renamerPressedEnter{ false };

        TerminalApp::WindowProperties _WindowProperties{ nullptr };
        PaneResources _paneResources;

        TerminalApp::ContentManager _manager{ nullptr };

        Microsoft::Terminal::Settings::Model::WindowSettings _currentWindowSettings() const;

        std::shared_ptr<TerminalSettingsCache> _terminalSettingsCache{};

        struct StashedDragData
        {
            winrt::com_ptr<winrt::TerminalApp::implementation::Tab> draggedTab{ nullptr };
            winrt::Windows::Foundation::Point dragOffset{ 0, 0 };
            // Set while our vertical list runs an OLE drag. A drop target that
            // asks for the tab during the drag gets it once the drag finished,
            // so the list isn't mutated (or its window closed) mid-DoDragDrop.
            bool listDragActive{ false };
            std::optional<std::pair<uint64_t, uint32_t>> pendingSend;
        } _stashed;

        // Pointer-driven vertical tab drag (Edge-style): reorder within the
        // pane, tear out into a window that follows the pointer as soon as the
        // tab leaves the pane, and merge into another window's tabs on hover.
        struct VerticalPress
        {
            winrt::weak_ref<winrt::TerminalApp::implementation::Tab> tab;
            POINT start{};
            bool moved{ false };
            bool listDragStarted{ false };
            // Window whose tab list currently holds the dragged tab.
            uint64_t holderWindowId{ 0 };
            // Window that follows the pointer (a torn-out window, or this
            // window itself when its only tab is dragged). 0 until torn out.
            uint64_t tornWindowId{ 0 };
            bool following{ false };
            // The dragged session now lives in another window (holderWindowId);
            // it's that window's focused tab.
            bool transferred{ false };
            bool tearFailed{ false };
            int reorderCooldown{ 0 };
            POINT grab{};
            winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer timer{ nullptr };
        } _verticalPress;
        void _VerticalTabsPointerPressed(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e);
        void _VerticalPressTick();
        void _VerticalDragTick(POINT cursor);
        void _VerticalDragFinish(POINT cursor);
        void _VerticalTabReleasedOutside(const winrt::com_ptr<winrt::TerminalApp::implementation::Tab>& tab, POINT cursor, const char* via);
        std::optional<RECT> _ElementScreenRect(const winrt::Microsoft::UI::Xaml::FrameworkElement& element);
        winrt::Microsoft::UI::Xaml::FrameworkElement _TabArea();
        bool _IsOverTabArea(POINT screenPoint);
        std::optional<RECT> _TabItemScreenRect(uint32_t index);
        std::optional<uint32_t> _TabInsertIndexAt(POINT screenPoint);
        bool _ReorderTabTo(uint32_t from, POINT screenPoint);
        uint64_t _AdoptTearOutWindow();
        void _ShowTornWindowAt(TerminalPage& torn, int x, int y);
        void _FinishVerticalTearOutTitle();
        static void _SetTornOutHideGuard(const TerminalPage* page, bool on);
        static void _FlushTearOutClosePending();
        winrt::Microsoft::UI::Xaml::FrameworkElement _cachedTabStrip{ nullptr };
        // Horizontal tear-out: TabView only merges into horizontal strips, so
        // a timer handles hovering the torn tab over a vertical tabs pane.
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer _tearOutHoverTimer{ nullptr };
        void _TearOutHoverTick();
        static uint64_t s_tearOutCloseGuardUntil;
        static uint64_t s_tearOutCloseGuardWindow;

        // Live tab tear-out (WinUI TabView CanTearOutTabs).
        bool _tearOutStandby{ false };
        // Set for windows that started as a tear-out standby. Their content
        // arrives via AttachContent, possibly before or after initialization.
        bool _createdAsTearOutStandby{ false };
        uint64_t _tearOutAdoptedTick{ 0 };
        bool _closePendingAfterTearOut{ false };
        winrt::Microsoft::UI::Input::InputNonClientPointerSource _nonClientPointerSource{ nullptr };
        winrt::event_token _enteringMoveSizeToken{};
        winrt::event_token _exitedMoveSizeToken{};
        static bool s_tearOutLoopActive;
        static std::vector<winrt::weak_ref<TerminalPage>> s_livePages;
        // The AppWindow handed to TabView in TabTearOutWindowRequested. WinUI
        // doesn't fill TabTearOutRequestedEventArgs.NewWindowId, so remember it.
        static uint64_t s_tearOutAppWindowId;
        // TabView keeps tracking the original TabViewItem for the rest of the
        // gesture, but the session now lives in a new Tab in another window.
        struct TornOutTab
        {
            winrt::weak_ref<winrt::Microsoft::UI::Xaml::Controls::TabViewItem> item;
            uint64_t tornWindowId{ 0 };
            uint64_t currentWindowId{ 0 };
            // Set when our hover timer merged the tab into a vertical pane.
            bool mergedIntoVertical{ false };
        };
        static TornOutTab s_tornOut;
        static winrt::com_ptr<TerminalPage> _FindPageByWindowId(uint64_t windowId);
        static winrt::com_ptr<TerminalPage> _FindPageOwningTabViewItem(const winrt::Microsoft::UI::Xaml::Controls::TabViewItem& item);
        static std::pair<winrt::com_ptr<TerminalPage>, winrt::com_ptr<Tab>> _ResolveDraggedTab(const winrt::Microsoft::UI::Xaml::Controls::TabViewItem& item);
        bool _TryDropTornOutTabOnVerticalPane();
        static void _EnsureTornOutWindowShown(uint64_t terminalWindowId);
        bool _IsScreenPointOverElement(const winrt::Microsoft::UI::Xaml::FrameworkElement& element, POINT screenPoint);
        static bool _IsPointOverAnyTerminalWindow(POINT screenPoint, const TerminalPage* exclude = nullptr);
        void _hookTearOutMoveSize();
        void _onTabTearOutWindowRequested(const winrt::Microsoft::UI::Xaml::Controls::TabView& sender, const winrt::Microsoft::UI::Xaml::Controls::TabViewTabTearOutWindowRequestedEventArgs& args);
        void _onTabTearOutRequested(const winrt::Microsoft::UI::Xaml::Controls::TabView& sender, const winrt::Microsoft::UI::Xaml::Controls::TabViewTabTearOutRequestedEventArgs& args);
        void _onExternalTornOutTabsDropping(const winrt::Microsoft::UI::Xaml::Controls::TabView& sender, const winrt::Microsoft::UI::Xaml::Controls::TabViewExternalTornOutTabsDroppingEventArgs& args);
        void _onExternalTornOutTabsDropped(const winrt::Microsoft::UI::Xaml::Controls::TabView& sender, const winrt::Microsoft::UI::Xaml::Controls::TabViewExternalTornOutTabsDroppedEventArgs& args);
        void _SyncTabsToTabViewOrder();

        // Vertical tabs (opt-in "useVerticalTabs").
        bool _verticalTabsEnabled{ false };
        bool _verticalTabsPaneCollapsed{ false };
        bool _syncingVerticalTabs{ false };
        winrt::Microsoft::UI::Xaml::Media::Animation::Storyboard _verticalTabsRevealStoryboard{ nullptr };
        winrt::Microsoft::UI::Xaml::FrameworkElement::Loaded_revoker _tabViewLoadedRevoker;
        winrt::Windows::Foundation::Collections::IObservableVector<TerminalApp::Tab> _verticalTabItems{ winrt::single_threaded_observable_vector<TerminalApp::Tab>() };
        void _ApplyVerticalTabsSetting();
        void _RefreshVerticalTabs();
        void _SetHorizontalTabStripVisible(bool visible);
        void _SetVerticalTabsPaneCollapsed(bool collapsed, bool animate = true);
        void _UpdateVerticalTabsPaneToggle(bool animate);
        void _RevealVerticalTabsPane();
        void _VerticalTabsPaneToggleClick(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& e);
        void _VerticalTabCloseClick(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& e);
        void _VerticalTabsSelectionChanged(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs& e);
        void _VerticalTabsDragItemsStarting(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::Controls::DragItemsStartingEventArgs& e);
        void _VerticalTabsDragItemsCompleted(const winrt::Microsoft::UI::Xaml::Controls::ListViewBase& sender, const winrt::Microsoft::UI::Xaml::Controls::DragItemsCompletedEventArgs& e);
        void _VerticalTabsDragOver(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::DragEventArgs& e);
        void _VerticalTabsDrop(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::DragEventArgs& e);
        void _SelectAndRevealTab(const winrt::Microsoft::UI::Xaml::Controls::ListView& list, const TerminalApp::Tab& tab);
        // Corner hover pill: hovering a terminal pane's top-right corner shows
        // a floating pill that runs the existing split, move and close actions
        // on that pane, previewing each one over the pane.
        std::weak_ptr<Pane> _pillPane;
        std::weak_ptr<Pane> _hintPane;
        bool _pointerInPillCorner{ false };
        bool _pointerInPill{ false };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer _pillHideTimer{ nullptr };
        void _InitializePaneCornerPill();
        void _PaneOverlayPointerMoved(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e);
        void _PaneOverlayPointerExited(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e);
        std::shared_ptr<Pane> _PaneUnderPoint(const winrt::Windows::Foundation::Point& point, winrt::Windows::Foundation::Rect& bounds);
        void _ShowPaneCornerPill(const std::shared_ptr<Pane>& pane, const winrt::Windows::Foundation::Rect& bounds);
        void _ScheduleHidePaneCornerPill();
        void _HidePaneCornerPill();
        void _ShowPanePreview(const winrt::Microsoft::UI::Xaml::UIElement& preview);
        void _PaneCornerPillInvoke(std::wstring_view actionId);

        // Full-bleed chrome ("tabsPosition" left/right/bottom, or setTabsPosition): the
        // tabs run the window's full height or width and the title bar goes away.
        // The window's buttons join the corner pill at the top-right, and a
        // capsule at the top center drags the window. Both appear on hover or
        // while Alt is held on its own.
        struct ChromeAnimation
        {
            winrt::Microsoft::UI::Xaml::DependencyObject target{ nullptr };
            winrt::Microsoft::UI::Xaml::DependencyProperty property{ nullptr };
            std::wstring_view path;
            double to;
            int durationMs;
            bool cubicEaseOut{ false };
        };
        std::optional<winrt::Microsoft::Terminal::Settings::Model::TabsPosition> _tabsPositionOverride;
        bool _fullBleedChrome{ false };
        // Which edge the full-bleed tabs are on (Top while there are none).
        winrt::Microsoft::Terminal::Settings::Model::TabsPosition _fullBleedSide{ winrt::Microsoft::Terminal::Settings::Model::TabsPosition::Top };
        // "tabsPosition": "bottom" mirrors the tabs into BottomTabsList instead of the sidebar.
        bool _tabsAtBottom{ false };
        bool _verticalTabsListWired{ false };
        bool _bottomTabsListWired{ false };
        winrt::weak_ref<winrt::Microsoft::UI::Xaml::FrameworkElement> _hoveredBottomTab;
        bool _fullBleedInitialized{ false };
        bool _railAnimating{ false };
        bool _railToggleHovered{ false };
        bool _railTogglePressed{ false };
        bool _railToggleSuppressHover{ false };
        bool _pillIsWindowPill{ false };
        bool _paneCornerPillShown{ false };
        bool _altRevealArmed{ false };
        bool _altRevealActive{ false };
        bool _topCenterHover{ false };
        bool _topCenterPillShown{ false };
        bool _paneWhisperRefreshQueued{ false };
        std::vector<winrt::Windows::Foundation::Rect> _chromeDragRects;
        std::unordered_map<void*, winrt::Microsoft::UI::Xaml::Media::Animation::Storyboard> _chromeStoryboards;
        std::vector<std::pair<std::weak_ptr<Pane>, winrt::Microsoft::UI::Xaml::Controls::Border>> _paneWhispers;
        std::vector<winrt::Microsoft::UI::Xaml::FrameworkElement::SizeChanged_revoker> _paneWhisperRevokers;
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer _topCenterWatchTimer{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer _altRevealTimer{ nullptr };
        winrt::Windows::UI::ViewManagement::UISettings _uiSettings{ nullptr };
        // The terminals' clip under the sidebar while it animates over them
        // (an InsetClip and its CompositionPropertySet).
        winrt::Windows::Foundation::IInspectable _railOverlapClip{ nullptr };
        winrt::Windows::Foundation::IInspectable _railOverlapProps{ nullptr };
        void _UpdateRailOverlapClip(bool enabled);
        bool _ChromeAnimationsEnabled();
        void _AnimateChrome(const winrt::Windows::Foundation::IInspectable& key, std::initializer_list<ChromeAnimation> animations, std::function<void()> completed = nullptr);
        void _SlideFadeChrome(const winrt::Microsoft::UI::Xaml::UIElement& element, const winrt::Microsoft::UI::Xaml::Media::TranslateTransform& transform, bool show, double offsetX, double offsetY, int slideMs, int fadeMs, std::function<void()> completed = nullptr);
        void _ApplyFullBleedChrome(winrt::Microsoft::Terminal::Settings::Model::TabsPosition side);
        winrt::Microsoft::UI::Xaml::Controls::ListView _TabsList();
        winrt::Microsoft::UI::Xaml::FrameworkElement _TabsPane();
        void _WireTabsList(const winrt::Microsoft::UI::Xaml::Controls::ListView& list);
        bool _UsesUnifiedPill() const noexcept;
        bool _UsesCaptionPill() const noexcept;
        void _UpdateWhisperBars();
        void _UpdateBottomStripLayout();
        bool _ShowWorkspacesButton();
        void _RailRightHeaderPointerMoved(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e);
        void _BottomTabPointerEntered(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e);
        void _BottomTabPointerExited(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e);
        void _InitializeFullBleedChrome();
        void _SetRailCollapsed(bool collapsed, bool animate);
        void _SetRailTabContent(const winrt::Microsoft::UI::Xaml::Controls::ListViewItem& container, bool animate);
        void _UpdateRailTabs(bool animate);
        void _UpdateRailToggleIcon(bool animate);
        void _UpdateRailTooltips();
        void _UpdateChromeDragRects();
        void _QueuePaneWhisperRefresh();
        void _RefreshPaneWhispers();
        void _FadePaneWhisper(const std::shared_ptr<Pane>& pane, bool visible);
        void _ShowWindowPill();
        void _SetPaneCornerPillShown(bool shown);
        void _UpdateWindowPillButtons();
        void _SetAltReveal(bool active);
        void _UpdateTopCenterPill();
        bool _IsCursorInTopCenterZone();
        void _ChromePreviewKeyDown(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e);
        void _RailToggleClick(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& e);
        void _RailWorkspacesClick(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& e);
        void _RailCommandPaletteClick(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& e);
        void _RailNewTabClick(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& e);
        void _RailNewTabMenuClick(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& e);
        void _UpdateChromeBandHoles();
        safe_void_coroutine _NewTerminalByDrop(const winrt::Windows::Foundation::IInspectable&, winrt::Microsoft::UI::Xaml::DragEventArgs e);
        std::vector<winrt::Windows::Foundation::Rect> _chromeBandHoles; // Pills the host keeps its top resize band off.
        __declspec(noinline) CommandPalette _loadCommandPaletteSlowPath();
        bool _commandPaletteIs(winrt::Microsoft::UI::Xaml::Visibility visibility);
        __declspec(noinline) SuggestionsControl _loadSuggestionsElementSlowPath();
        bool _suggestionsControlIs(winrt::Microsoft::UI::Xaml::Visibility visibility);

        winrt::Windows::Foundation::IAsyncOperation<winrt::Microsoft::UI::Xaml::Controls::ContentDialogResult> _ShowDialogHelper(const std::wstring_view& name);

        void _ShowAboutDialog();
        winrt::Windows::Foundation::IAsyncOperation<winrt::Microsoft::UI::Xaml::Controls::ContentDialogResult> _ShowConfirmCloseDialog(ConfirmCloseDialogKind kind);
        winrt::Windows::Foundation::IAsyncOperation<winrt::Microsoft::UI::Xaml::Controls::ContentDialogResult> _ShowCloseReadOnlyDialog();
        winrt::Windows::Foundation::IAsyncOperation<winrt::Microsoft::UI::Xaml::Controls::ContentDialogResult> _ShowMultiLinePasteWarningDialog();
        winrt::Windows::Foundation::IAsyncOperation<winrt::Microsoft::UI::Xaml::Controls::ContentDialogResult> _ShowLargePasteWarningDialog();

        void _CreateNewTabFlyout();
        void _PopulateNewTabFlyout(const winrt::Microsoft::UI::Xaml::Controls::MenuFlyout& newTabFlyout);
        std::vector<winrt::Microsoft::UI::Xaml::Controls::MenuFlyoutItemBase> _CreateNewTabFlyoutItems(winrt::Windows::Foundation::Collections::IVector<Microsoft::Terminal::Settings::Model::NewTabMenuEntry> entries);
        winrt::Microsoft::UI::Xaml::Controls::IconElement _CreateNewTabFlyoutIcon(const winrt::hstring& icon);
        winrt::Microsoft::UI::Xaml::Controls::MenuFlyoutItem _CreateNewTabFlyoutProfile(const Microsoft::Terminal::Settings::Model::Profile profile, int profileIndex, const winrt::hstring& iconPathOverride);
        winrt::Microsoft::UI::Xaml::Controls::MenuFlyoutItem _CreateNewTabFlyoutAction(const winrt::hstring& actionId, const winrt::hstring& iconPathOverride);

        void _OpenNewTabDropdown();
        HRESULT _OpenNewTab(const Microsoft::Terminal::Settings::Model::INewContentArgs& newContentArgs);
        TerminalApp::Tab _CreateNewTabFromPane(std::shared_ptr<Pane> pane, uint32_t insertPosition = -1);

        std::wstring _evaluatePathForCwd(std::wstring_view path);

        winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection _CreateConnectionFromSettings(Microsoft::Terminal::Settings::Model::Profile profile, Microsoft::Terminal::Control::IControlSettings settings, const bool inheritCursor);
        winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection _takePrespawnedConnection(const Microsoft::Terminal::Settings::Model::NewTerminalArgs& newTerminalArgs,
                                                                                                    const Microsoft::Terminal::Settings::Model::Profile& profile,
                                                                                                    const Microsoft::Terminal::Control::IControlSettings& settings);
        void _discardPrespawnedConnection();
        winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection _duplicateConnectionForRestart(const TerminalApp::TerminalPaneContent& paneContent);
        void _restartPaneConnection(const TerminalApp::TerminalPaneContent&, const winrt::Windows::Foundation::IInspectable&);

        void _OpenNewWindow(const Microsoft::Terminal::Settings::Model::INewContentArgs& contentArgs);
        void _OpenWorkspaceWindow(const winrt::hstring name);

        void _OpenNewTerminalViaDropdown(const Microsoft::Terminal::Settings::Model::NewTerminalArgs newTerminalArgs);

        bool _displayingCloseDialog{ false };
        void _SettingsButtonOnClick(const IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& eventArgs);
        void _CommandPaletteButtonOnClick(const IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& eventArgs);
        void _AboutButtonOnClick(const IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& eventArgs);

        void _KeyDownHandler(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e);
        static ::Microsoft::Terminal::Core::ControlKeyStates _GetPressedModifierKeys() noexcept;
        static void _ClearKeyboardState(const WORD vkey, const WORD scanCode) noexcept;
        void _HookupKeyBindings(const Microsoft::Terminal::Settings::Model::IActionMapView& actionMap) noexcept;
        void _RegisterActionCallbacks();

        void _UpdateTitle(const Tab& tab);
        void _UpdateTabIcon(Tab& tab);
        void _UpdateTabView();
        void _UpdateTabWidthMode();
        void _SetBackgroundImage(const winrt::Microsoft::Terminal::Settings::Model::IAppearanceConfig& newAppearance);

        void _DuplicateFocusedTab();
        void _DuplicateTab(const Tab& tab);

        safe_void_coroutine _ExportTab(const Tab& tab, winrt::hstring filepath);

        winrt::Windows::Foundation::IAsyncAction _HandleCloseTabRequested(winrt::TerminalApp::Tab tab, bool skipConfirmClose = false);
        void _CloseTabAtIndex(uint32_t index);
        void _RemoveTab(const winrt::TerminalApp::Tab& tab);
        safe_void_coroutine _RemoveTabs(const std::vector<winrt::TerminalApp::Tab> tabs);
        void _SaveWorkspaceIfNeeded();

        void _InitializeTab(winrt::com_ptr<Tab> newTabImpl, uint32_t insertPosition = -1);
        void _RegisterTerminalEvents(Microsoft::Terminal::Control::TermControl term);
        void _RegisterTabEvents(Tab& hostingTab);

        void _DismissTabContextMenus();
        void _FocusCurrentTab(const bool focusAlways);
        bool _HasMultipleTabs() const;
        bool _isHostingWindowForeground() const noexcept;
        void _SelectNextTab(const bool bMoveRight, const winrt::Windows::Foundation::IReference<Microsoft::Terminal::Settings::Model::TabSwitcherMode>& customTabSwitcherMode);
        bool _SelectTab(uint32_t tabIndex);
        bool _MoveFocus(const Microsoft::Terminal::Settings::Model::FocusDirection& direction);
        bool _SwapPane(const Microsoft::Terminal::Settings::Model::FocusDirection& direction);
        bool _MovePane(const Microsoft::Terminal::Settings::Model::MovePaneArgs args);
        bool _MoveTab(winrt::com_ptr<Tab> tab, const Microsoft::Terminal::Settings::Model::MoveTabArgs args);

        std::shared_ptr<ThrottledFunc<>> _adjustProcessPriorityThrottled;
        void _adjustProcessPriority() const;

        template<typename F>
        bool _ApplyToActiveControls(F f) const
        {
            if (const auto tab{ _GetFocusedTabImpl() })
            {
                if (const auto activePane = tab->GetActivePane())
                {
                    activePane->WalkTree([&](auto p) {
                        if (const auto& control{ p->GetTerminalControl() })
                        {
                            f(control);
                        }
                    });

                    return true;
                }
            }
            return false;
        }

        winrt::Microsoft::Terminal::Control::TermControl _GetActiveControl() const;
        std::optional<uint32_t> _GetFocusedTabIndex() const noexcept;
        std::optional<uint32_t> _GetTabIndex(const TerminalApp::Tab& tab) const noexcept;
        TerminalApp::Tab _GetFocusedTab() const noexcept;
        winrt::com_ptr<Tab> _GetFocusedTabImpl() const noexcept;
        TerminalApp::Tab _GetTabByTabViewItem(const IInspectable& tabViewItem) const noexcept;

        void _HandleClosePaneRequested(std::shared_ptr<Pane> pane);
        bool _ShouldWarnOnClose() const;
        bool _ShouldWarnOnCloseTab(const winrt::com_ptr<Tab>& tab) const;
        safe_void_coroutine _SetFocusedTab(const winrt::TerminalApp::Tab tab);
        safe_void_coroutine _CloseFocusedPane();
        safe_void_coroutine _ClosePanes(weak_ref<Tab> weakTab, std::vector<uint32_t> paneIds);
        void _CloseRemainingPanes(weak_ref<Tab> weakTab, std::vector<uint32_t> paneIds);
        winrt::Windows::Foundation::IAsyncOperation<bool> _PaneConfirmCloseReadOnly(std::shared_ptr<Pane> pane);
        void _AddPreviouslyClosedPaneOrTab(std::vector<Microsoft::Terminal::Settings::Model::ActionAndArgs>&& args);

        void _Scroll(ScrollDirection scrollDirection, const winrt::Windows::Foundation::IReference<uint32_t>& rowsToScroll);

        void _SplitPane(const winrt::com_ptr<Tab>& tab,
                        const Microsoft::Terminal::Settings::Model::SplitDirection splitType,
                        const float splitSize,
                        std::shared_ptr<Pane> newPane);
        winrt::Microsoft::Terminal::TerminalConnection::ConptyConnection _PrestartPaneConnection(const winrt::com_ptr<Tab>& tab,
                                                                                                 const Microsoft::Terminal::Settings::Model::SplitDirection splitType,
                                                                                                 const float splitSize,
                                                                                                 const std::shared_ptr<Pane>& newPane);
        bool _ResizePane(const Microsoft::Terminal::Settings::Model::ResizeDirection& direction);
        void _ToggleSplitOrientation();

        void _ScrollPage(ScrollDirection scrollDirection);
        void _ScrollToBufferEdge(ScrollDirection scrollDirection);
        void _SetAcceleratorForMenuItem(Microsoft::UI::Xaml::Controls::MenuFlyoutItem& menuItem, const winrt::Microsoft::Terminal::Control::KeyChord& keyChord);

        safe_void_coroutine _PasteFromClipboardHandler(const IInspectable sender,
                                                       const Microsoft::Terminal::Control::PasteFromClipboardEventArgs eventArgs);

        safe_void_coroutine _OpenHyperlinkHandler(const IInspectable sender, const Microsoft::Terminal::Control::OpenHyperlinkEventArgs eventArgs);
        static bool _IsUriSupported(const winrt::Windows::Foundation::Uri& parsedUri, std::wstring_view launchTarget);
        bool _IsUriConsideredSomewhatSafe(const winrt::Windows::Foundation::Uri& parsedUri, std::wstring_view launchTarget) const;

        void _ShowCouldNotOpenDialog(winrt::hstring reason, winrt::hstring uri);
        bool _CopyText(bool dismissSelection, bool singleLine, bool withControlSequences, Microsoft::Terminal::Control::CopyFormat formats);

        safe_void_coroutine _SetTaskbarProgressHandler(const IInspectable sender, const IInspectable eventArgs);

        safe_void_coroutine _copyToClipboard(IInspectable, Microsoft::Terminal::Control::WriteToClipboardEventArgs args) const;
        void _PasteText();

        safe_void_coroutine _ControlNoticeRaisedHandler(const IInspectable sender, const Microsoft::Terminal::Control::NoticeEventArgs eventArgs);
        void _ShowControlNoticeDialog(const winrt::hstring& title, const winrt::hstring& message);

        safe_void_coroutine _LaunchSettings(const Microsoft::Terminal::Settings::Model::SettingsTarget target);

        bool _tabDragDropEnabled() const;
        void _TabDragStarted(const IInspectable& sender, const IInspectable& eventArgs);
        void _TabDragCompleted(const IInspectable& sender, const IInspectable& eventArgs);

        // BODGY: WinUI's TabView has a broken close event handler:
        // If the close button is disabled, middle-clicking the tab raises no close
        // event. Because that's dumb, we implement our own middle-click handling.
        // `_tabItemMiddleClickHookEnabled` is true whenever the close button is hidden,
        // and that enables all of the rest of this machinery (and this workaround).
        bool _tabItemMiddleClickHookEnabled = false; winrt::weak_ref<winrt::Microsoft::UI::Xaml::Controls::TabViewItem> _tabRowMiddlePressed{ nullptr };
        bool _tabItemMiddleClickExited = false;
        PointerEntered_revoker _tabItemMiddleClickPointerEntered;
        PointerExited_revoker _tabItemMiddleClickPointerExited;
        PointerCaptureLost_revoker _tabItemMiddleClickPointerCaptureLost;
        void _OnTabPointerPressed(const IInspectable& sender, const Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& eventArgs);
        safe_void_coroutine _OnTabPointerReleasedCloseTab(IInspectable sender);

        void _OnTabSelectionChanged(const IInspectable& sender, const Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs& eventArgs);
        void _OnTabItemsChanged(const IInspectable& sender, const winrt::Windows::Foundation::Collections::IVectorChangedEventArgs& eventArgs);
        void _OnTabCloseRequested(const IInspectable& sender, const Microsoft::UI::Xaml::Controls::TabViewTabCloseRequestedEventArgs& eventArgs);
        void _OnFirstLayout(const IInspectable& sender, const IInspectable& eventArgs);
        void _UpdatedSelectedTab(const winrt::TerminalApp::Tab& tab);
        void _UpdateBackground(const winrt::Microsoft::Terminal::Settings::Model::Profile& profile);

        void _OnDispatchCommandRequested(const IInspectable& sender, const Microsoft::Terminal::Settings::Model::Command& command);
        void _OnCommandLineExecutionRequested(const IInspectable& sender, const winrt::hstring& commandLine);
        void _OnSwitchToTabRequested(const IInspectable& sender, const winrt::TerminalApp::Tab& tab);

        void _Find(const Tab& tab);

        winrt::Microsoft::Terminal::Control::TermControl _CreateNewControlAndContent(const winrt::Microsoft::Terminal::Settings::TerminalSettingsCreateResult& settings,
                                                                                     const winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection& connection);
        winrt::Microsoft::Terminal::Control::TermControl _SetupControl(const winrt::Microsoft::Terminal::Control::TermControl& term);
        winrt::Microsoft::Terminal::Control::TermControl _AttachControlToContent(const uint64_t& contentGuid);
        void _FocusPaneBeforeSheetCloses();
        TerminalApp::IPaneContent _makeSettingsContent();
        void _hookUpSettingsUI(const winrt::Microsoft::Terminal::Settings::Editor::MainPage& sui);
        void _OpenSettingsSheet();
        void _CloseSettingsSheet();
        std::shared_ptr<Pane> _MakeTerminalPane(const Microsoft::Terminal::Settings::Model::NewTerminalArgs& newTerminalArgs = nullptr,
                                                const winrt::TerminalApp::Tab& sourceTab = nullptr,
                                                winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection existingConnection = nullptr);
        std::shared_ptr<Pane> _MakePane(const Microsoft::Terminal::Settings::Model::INewContentArgs& newContentArgs = nullptr,
                                        const winrt::TerminalApp::Tab& sourceTab = nullptr,
                                        winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection existingConnection = nullptr);

        void _RefreshUIForSettingsReload();

        void _SetNewTabButtonColor(til::color color, til::color accentColor);
        void _ClearNewTabButtonColor();

        safe_void_coroutine _CompleteInitialization();

        void _FocusActiveControl(IInspectable sender, IInspectable eventArgs);

        void _UnZoomIfNeeded();

        static int _ComputeScrollDelta(ScrollDirection scrollDirection, const uint32_t rowsToScroll);
        static uint32_t _ReadSystemRowsToScroll();

        void _UpdateMRUTab(const winrt::TerminalApp::Tab& tab);

        void _TryMoveTab(const uint32_t currentTabIndex, const int32_t suggestedNewTabIndex);

        void _PreviewAction(const Microsoft::Terminal::Settings::Model::ActionAndArgs& args);
        void _PreviewActionHandler(const IInspectable& sender, const Microsoft::Terminal::Settings::Model::Command& args);
        void _EndPreview();
        void _RunRestorePreviews();
        void _PreviewColorScheme(const Microsoft::Terminal::Settings::Model::SetColorSchemeArgs& args);
        void _PreviewAdjustOpacity(const Microsoft::Terminal::Settings::Model::AdjustOpacityArgs& args);
        void _PreviewSendInput(const Microsoft::Terminal::Settings::Model::SendInputArgs& args);

        winrt::Microsoft::Terminal::Settings::Model::ActionAndArgs _lastPreviewedAction{ nullptr };
        std::vector<std::function<void()>> _restorePreviewFuncs{};

        HRESULT _OnNewConnection(const winrt::Microsoft::Terminal::TerminalConnection::ConptyConnection& connection);
        void _HandleToggleInboundPty(const IInspectable& sender, const Microsoft::Terminal::Settings::Model::ActionEventArgs& args);

        void _WindowRenamerActionClick(const IInspectable& sender, const IInspectable& eventArgs);
        void _RequestWindowRename(const winrt::hstring& newName);
        void _WindowRenamerKeyDown(const IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e);
        void _WindowRenamerKeyUp(const IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e);

        void _UpdateTeachingTipTheme(winrt::Microsoft::UI::Xaml::FrameworkElement element);

        winrt::Microsoft::Terminal::Settings::Model::Profile GetClosestProfileForDuplicationOfProfile(const winrt::Microsoft::Terminal::Settings::Model::Profile& profile) const noexcept;

        bool _maybeElevate(const winrt::Microsoft::Terminal::Settings::Model::NewTerminalArgs& newTerminalArgs,
                           const winrt::Microsoft::Terminal::Settings::TerminalSettingsCreateResult& controlSettings,
                           const winrt::Microsoft::Terminal::Settings::Model::Profile& profile);
        void _OpenElevatedWT(winrt::Microsoft::Terminal::Settings::Model::NewTerminalArgs newTerminalArgs);

        safe_void_coroutine _ConnectionStateChangedHandler(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Windows::Foundation::IInspectable& args);
        void _CloseOnExitInfoDismissHandler(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Windows::Foundation::IInspectable& args) const;
        static bool _IsMessageDismissed(const winrt::Microsoft::Terminal::Settings::Model::InfoBarMessage& message);
        static void _DismissMessage(const winrt::Microsoft::Terminal::Settings::Model::InfoBarMessage& message);

        void _updateThemeColors();
        void _updateAllTabCloseButtons();
        void _updatePaneResources(const winrt::Microsoft::UI::Xaml::ElementTheme& requestedTheme);

        safe_void_coroutine _ControlCompletionsChangedHandler(const winrt::Windows::Foundation::IInspectable sender, const winrt::Microsoft::Terminal::Control::CompletionsChangedEventArgs args);

        void _OpenSuggestions(const Microsoft::Terminal::Control::TermControl& sender, winrt::Windows::Foundation::Collections::IVector<winrt::Microsoft::Terminal::Settings::Model::Command> commandsCollection, winrt::TerminalApp::SuggestionsMode mode, winrt::hstring filterText);

        void _ShowWindowChangedHandler(const IInspectable sender, const winrt::Microsoft::Terminal::Control::ShowWindowArgs args);
        winrt::Windows::Foundation::IAsyncAction _SearchMissingCommandHandler(const IInspectable sender, const winrt::Microsoft::Terminal::Control::SearchMissingCommandEventArgs args);
        static winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::Foundation::Collections::IVectorView<winrt::Microsoft::Management::Deployment::MatchResult>> _FindPackageAsync(hstring query);

        void _WindowSizeChanged(const IInspectable sender, const winrt::Microsoft::Terminal::Control::WindowSizeChangedEventArgs args);
        void _windowPropertyChanged(const IInspectable& sender, const winrt::Microsoft::UI::Xaml::Data::PropertyChangedEventArgs& args);

        void _onTabDragStarting(const winrt::Microsoft::UI::Xaml::Controls::TabView& sender, const winrt::Microsoft::UI::Xaml::Controls::TabViewTabDragStartingEventArgs& e);
        void _onTabStripDragOver(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::DragEventArgs& e);
        void _onTabStripDrop(winrt::Windows::Foundation::IInspectable sender, winrt::Microsoft::UI::Xaml::DragEventArgs e);
        void _onTabDroppedOutside(winrt::Windows::Foundation::IInspectable sender, winrt::Microsoft::UI::Xaml::Controls::TabViewTabDroppedOutsideEventArgs e);

        void _DetachPaneFromWindow(std::shared_ptr<Pane> pane);
        void _DetachTabFromWindow(const winrt::com_ptr<Tab>& tabImpl);
        void _MoveContent(std::vector<winrt::Microsoft::Terminal::Settings::Model::ActionAndArgs>&& actions,
                          const winrt::hstring& windowName,
                          const uint32_t tabIndex,
                          const std::optional<winrt::Windows::Foundation::Point>& dragPoint = std::nullopt);
        void _sendDraggedTabToWindow(const winrt::hstring& windowId, const uint32_t tabIndex, std::optional<winrt::Windows::Foundation::Point> dragPoint);

        void _PopulateContextMenu(const Microsoft::Terminal::Control::TermControl& control, const Microsoft::UI::Xaml::Controls::CommandBarFlyout& sender, const bool withSelection);
        void _PopulateQuickFixMenu(const Microsoft::Terminal::Control::TermControl& control, const Microsoft::UI::Xaml::Controls::MenuFlyout& sender);
        void _PopulateWorkspaceFlyout();
        winrt::Microsoft::UI::Xaml::Controls::MenuFlyout _CreateRunAsAdminFlyout(int profileIndex);

        winrt::Microsoft::Terminal::Control::TermControl _senderOrActiveControl(const winrt::Windows::Foundation::IInspectable& sender);
        winrt::com_ptr<Tab> _senderOrFocusedTab(const IInspectable& sender);

        void _activePaneChanged(winrt::TerminalApp::Tab tab, winrt::Windows::Foundation::IInspectable args);
        safe_void_coroutine _doHandleSuggestions(Microsoft::Terminal::Settings::Model::SuggestionsArgs realArgs);

        void _SendDesktopNotification(const winrt::hstring& tabTitle, const winrt::hstring& body, const winrt::com_ptr<Tab>& tab, const winrt::TerminalApp::IPaneContent& content);

#pragma region ActionHandlers
        // These are all defined in AppActionHandlers.cpp
#define ON_ALL_ACTIONS(action) DECLARE_ACTION_HANDLER(action);
        ALL_SHORTCUT_ACTIONS
        INTERNAL_SHORTCUT_ACTIONS
#undef ON_ALL_ACTIONS
#pragma endregion

        friend class TerminalAppLocalTests::TabTests;
        friend class TerminalAppLocalTests::SettingsTests;
    };
}

namespace winrt::TerminalApp::factory_implementation
{
    BASIC_FACTORY(TerminalPage);
    BASIC_FACTORY(WindowListEntry);
}
