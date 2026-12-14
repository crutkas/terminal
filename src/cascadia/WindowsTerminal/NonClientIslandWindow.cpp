/********************************************************
*                                                       *
*   Copyright (C) Microsoft. All rights reserved.       *
*                                                       *
********************************************************/
#include "pch.h"
#include <StaticColors.h>
#include "NonClientIslandWindow.h"

#include <dwmapi.h>
#include <uxtheme.h>

#include "../types/inc/utils.hpp"

using namespace winrt::Windows::UI;
using namespace winrt::Microsoft::UI::Composition;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Hosting;
using namespace winrt::Windows::Foundation::Numerics;
using namespace ::Microsoft::Console;

static constexpr int AutohideTaskbarSize = 2;

NonClientIslandWindow::NonClientIslandWindow(const ElementTheme& requestedTheme) noexcept :
    IslandWindow{},
    _backgroundBrushColor{ 0, 0, 0 },
    _theme{ requestedTheme },
    _isMaximized{ false }
{
}

NonClientIslandWindow::~NonClientIslandWindow()
{
    Close();
}

void NonClientIslandWindow::Close()
{
    // Avoid further callbacks into XAML/WinUI-land after we've Close()d the DesktopWindowXamlSource
    // inside `IslandWindow::Close()`. XAML thanks us for doing that by not crashing. Thank you XAML.
    SetWindowLongPtr(_dragBarWindow.get(), GWLP_USERDATA, 0); _UnhookNcInputWindow();
    IslandWindow::Close();
}

static constexpr const wchar_t* dragBarClassName{ L"DRAG_BAR_WINDOW_CLASS" };

[[nodiscard]] LRESULT __stdcall NonClientIslandWindow::_StaticInputSinkWndProc(HWND const window, UINT const message, WPARAM const wparam, LPARAM const lparam) noexcept
{
    WINRT_ASSERT(window);

    if (WM_NCCREATE == message)
    {
        auto cs = reinterpret_cast<CREATESTRUCT*>(lparam);
        auto nonClientIslandWindow{ reinterpret_cast<NonClientIslandWindow*>(cs->lpCreateParams) };
        SetWindowLongPtr(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(nonClientIslandWindow));
        // fall through to default window procedure
    }
    else if (auto nonClientIslandWindow{ reinterpret_cast<NonClientIslandWindow*>(GetWindowLongPtr(window, GWLP_USERDATA)) })
    {
        return nonClientIslandWindow->_InputSinkMessageHandler(message, wparam, lparam);
    }

    return DefWindowProc(window, message, wparam, lparam);
}

void NonClientIslandWindow::MakeWindow() noexcept
{
    if (_window)
    {
        // no-op if we already have a window.
        return;
    }

    IslandWindow::MakeWindow();

    static auto dragBarWindowClass{ []() {
        WNDCLASSEX wcEx{};
        wcEx.cbSize = sizeof(wcEx);
        wcEx.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wcEx.lpszClassName = dragBarClassName;
        wcEx.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        wcEx.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wcEx.lpfnWndProc = &NonClientIslandWindow::_StaticInputSinkWndProc;
        wcEx.hInstance = wil::GetModuleInstanceHandle();
        wcEx.cbWndExtra = sizeof(NonClientIslandWindow*);
        return RegisterClassEx(&wcEx);
    }() };

    // The drag bar window is a child window of the top level window that is put
    // right on top of the drag bar. The XAML island window "steals" our mouse
    // messages which makes it hard to implement a custom drag area. By putting
    // a window on top of it, we prevent it from "stealing" the mouse messages.
    _dragBarWindow.reset(CreateWindowExW(WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP,
                                         dragBarClassName,
                                         L"",
                                         WS_CHILD,
                                         0,
                                         0,
                                         0,
                                         0,
                                         GetHandle(),
                                         nullptr,
                                         wil::GetModuleInstanceHandle(),
                                         this));
    THROW_HR_IF_NULL(E_UNEXPECTED, _dragBarWindow);
}

LRESULT NonClientIslandWindow::_dragBarNcHitTest(const til::point pointer)
{
    auto rcParent = GetWindowRect();

    // Full-bleed chrome has no caption buttons (the page's pill has its own):
    // its drag areas are all caption, but for the top resize border.
    if (_fullBleed)
    {
        const auto isOnResizeBorder = !_isMaximized && pointer.y < rcParent.top + _FullBleedTopResizeHeight();
        return isOnResizeBorder ? HTTOP : HTCAPTION;
    }

    // The size of the buttons doesn't change over the life of the application.
    const auto buttonWidthInDips{ _titlebar.CaptionButtonWidth() };

    // However, the DPI scaling might, so get the updated size of the buttons in pixels
    const auto buttonWidthInPixels{ buttonWidthInDips * GetCurrentDpiScale() };

    // make sure to account for the width of the window frame!
    const til::rect nonClientFrame{ GetNonClientFrame(_currentDpi) };
    const auto rightBorder{ rcParent.right - nonClientFrame.right };
    // From the right to the left,
    // * are we in the close button?
    // * the maximize button?
    // * the minimize button?
    // If we're not, then we're in either the top resize border, or just
    // generally in the titlebar.
    if ((rightBorder - pointer.x) < (buttonWidthInPixels))
    {
        return HTCLOSE;
    }
    else if ((rightBorder - pointer.x) < (buttonWidthInPixels * 2))
    {
        return HTMAXBUTTON;
    }
    else if ((rightBorder - pointer.x) < (buttonWidthInPixels * 3))
    {
        return HTMINBUTTON;
    }
    else
    {
        // If we're not on a caption button, then check if we're on the top
        // border. If we're not on the top border, then we're just generally in
        // the caption area.
        const auto resizeBorderHeight = _GetResizeHandleHeight();
        const auto isOnResizeBorder = pointer.y < rcParent.top + resizeBorderHeight;

        return isOnResizeBorder ? HTTOP : HTCAPTION;
    }
}

// Function Description:
// - The window procedure for the drag bar forwards clicks on its client area to
//   its parent as non-client clicks.
// - BODGY: It also _manually_ handles the caption buttons. They exist in the
//   titlebar, and work reasonably well with just XAML, if the drag bar isn't
//   covering them.
// - However, to get snap layout support (GH#9443), we need to actually return
//   HTMAXBUTTON where the maximize button is. If the drag bar doesn't cover the
//   caption buttons, then the core input site (which takes up the entirety of
//   the XAML island) will steal the WM_NCHITTEST before we get a chance to
//   handle it.
// - So, the drag bar covers the caption buttons, and manually handles hovering
//   and pressing them when needed. This gives the impression that they're
//   getting input as they normally would, even if they're not _really_ getting
//   input via XAML.
LRESULT NonClientIslandWindow::_InputSinkMessageHandler(UINT const message,
                                                        WPARAM const wparam,
                                                        LPARAM const lparam) noexcept
{
    switch (message)
    {
    case WM_NCHITTEST:
    {
        // Try to determine what part of the window is being hovered here. This
        // is absolutely critical to making sure Snap Layouts (GH#9443) works!
        return _dragBarNcHitTest({ GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) });
    }
    break;

    case WM_NCMOUSEMOVE:
        // When we get this message, it's because the mouse moved when it was
        // over somewhere we said was the non-client area.
        //
        // We'll use this to communicate state to the title bar control, so that
        // it can update its visuals.
        // - If we're over a button, hover it.
        // - If we're over _anything else_, stop hovering the buttons.
        switch (wparam)
        {
        case HTTOP:
        case HTCAPTION:
        {
            _titlebar.ReleaseButtons();
            _OnSinkPointerMoved(lparam);
            // Pass caption-related nonclient messages to the parent window.
            // Make sure to do this for the HTTOP, which is the top resize
            // border, so we can resize the window on the top.
            auto parentWindow{ GetHandle() };
            return SendMessage(parentWindow, message, wparam, lparam);
        }
        case HTMINBUTTON:
        case HTMAXBUTTON:
        case HTCLOSE:
            _titlebar.HoverButton(static_cast<winrt::TerminalApp::CaptionButton>(wparam));
            break;
        default:
            _titlebar.ReleaseButtons();
        }

        // If we haven't previously asked for mouse tracking, request mouse
        // tracking. We need to do this so we can get the WM_NCMOUSELEAVE
        // message when the mouse leave the titlebar. Otherwise, we won't always
        // get that message (especially if the user moves the mouse _real
        // fast_).
        if (!_trackingMouse &&
            (wparam == HTMINBUTTON || wparam == HTMAXBUTTON || wparam == HTCLOSE))
        {
            TRACKMOUSEEVENT ev{};
            ev.cbSize = sizeof(TRACKMOUSEEVENT);
            // TME_NONCLIENT is absolutely critical here. In my experimentation,
            // we'd get WM_MOUSELEAVE messages after just a HOVER_DEFAULT
            // timeout even though we're not requesting TME_HOVER, which kinda
            // ruined the whole point of this.
            ev.dwFlags = TME_LEAVE | TME_NONCLIENT;
            ev.hwndTrack = _dragBarWindow.get();
            ev.dwHoverTime = HOVER_DEFAULT; // we don't _really_ care about this.
            LOG_IF_WIN32_BOOL_FALSE(TrackMouseEvent(&ev));
            _trackingMouse = true;
        }
        break;

    case WM_NCMOUSELEAVE:
    case WM_MOUSELEAVE:
        // When the mouse leaves the drag rect, make sure to dismiss any hover.
        _titlebar.ReleaseButtons();
        _trackingMouse = false;
        break;

    // NB: *Shouldn't be forwarding these* when they're not over the caption
    // because they can inadvertently take action using the system's default
    // metrics instead of our own.
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK:
        // Manual handling for mouse clicks in the drag bar. If it's in a
        // caption button, then tell the titlebar to "press" the button, which
        // should change its visual state.
        //
        // If it's not in a caption button, then just forward the message along
        // to the root HWND. Make sure to do this for the HTTOP, which is the
        // top resize border.
        switch (wparam)
        {
        case HTTOP:
        case HTCAPTION:
        {
            // Pass caption-related nonclient messages to the parent window.
            auto parentWindow{ GetHandle() };
            return SendMessage(parentWindow, message, wparam, lparam);
        }
        // The buttons won't work as you'd expect; we need to handle those
        // ourselves.
        case HTMINBUTTON:
        case HTMAXBUTTON:
        case HTCLOSE:
            _titlebar.PressButton(static_cast<winrt::TerminalApp::CaptionButton>(wparam));
            break;
        }
        return 0;

    case WM_NCLBUTTONUP:
        // Manual handling for mouse RELEASES in the drag bar. If it's in a
        // caption button, then manually handle what we'd expect for that button.
        //
        // If it's not in a caption button, then just forward the message along
        // to the root HWND.
        switch (wparam)
        {
        case HTTOP:
        case HTCAPTION:
        {
            // Pass caption-related nonclient messages to the parent window.
            // The buttons won't work as you'd expect; we need to handle those ourselves.
            auto parentWindow{ GetHandle() };
            return SendMessage(parentWindow, message, wparam, lparam);
        }
        break;

        // If we do find a button, then tell the titlebar to raise the same
        // event that would be raised if it were "tapped"
        case HTMINBUTTON:
        case HTMAXBUTTON:
        case HTCLOSE:
            _titlebar.ReleaseButtons();
            _titlebar.ClickButton(static_cast<winrt::TerminalApp::CaptionButton>(wparam));
            break;
        }
        return 0;

    // Make sure to pass along right-clicks in this region to our parent window
    // - we don't need to handle these.
    case WM_NCRBUTTONDOWN:
    case WM_NCRBUTTONDBLCLK:
    case WM_NCRBUTTONUP:
        auto parentWindow{ GetHandle() };
        return SendMessage(parentWindow, message, wparam, lparam);
    }

    return DefWindowProc(_dragBarWindow.get(), message, wparam, lparam);
}

// Method Description:
// - Resizes and shows/hides the drag bar input sink window.
//   This window is used to capture clicks on the non-client area.
void NonClientIslandWindow::_ResizeDragBarWindow() noexcept
{
    if (_ResizeFullBleedDragWindow())
    {
        return;
    }

    const til::rect dragRect{ _GetDragAreaRect() };
    if (_IsTitlebarVisible() && dragRect.size().area() > 0)
    {
        // Over an open vertical tabs sidebar, the title bar space between the
        // sidebar toggle and the tab row's buttons drags the window too. The
        // input sink then starts there, and its region skips the buttons.
        auto rect = dragRect;
        auto sidebarRight = 0;
        if (const auto area{ _titlebar ? _titlebar.SidebarDragArea() : winrt::Windows::Foundation::Rect{} }; area.Width > 0)
        {
            const auto scale = GetCurrentDpiScale();
            const auto bounds = _titlebar.TransformToVisual(_rootGrid).TransformBounds(area);
            const auto left = gsl::narrow_cast<til::CoordType>(bounds.X * scale);
            if (left < rect.left)
            {
                sidebarRight = gsl::narrow_cast<til::CoordType>((bounds.X + bounds.Width) * scale) - left;
                rect.left = left;
            }
        }

        SetWindowPos(_dragBarWindow.get(),
                     HWND_TOP,
                     rect.left,
                     rect.top + _GetTopBorderHeight(),
                     rect.width(),
                     rect.height(),
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SetLayeredWindowAttributes(_dragBarWindow.get(), 0, 255, LWA_ALPHA);

        // The command search box sits inside the drag area, between the drag
        // bar and the caption buttons. Cut a hole in the input sink over it,
        // so that it gets XAML input like any other control.
        wil::unique_hrgn region{ CreateRectRgn(dragRect.left - rect.left, 0, rect.width(), rect.height()) };
        if (sidebarRight > 0)
        {
            wil::unique_hrgn sidebar{ CreateRectRgn(0, 0, sidebarRight, rect.height()) };
            CombineRgn(region.get(), region.get(), sidebar.get(), RGN_OR);
        }
        if (const auto search{ _titlebar ? _titlebar.CommandSearchButton() : nullptr };
            search && search.Visibility() == Visibility::Visible && search.ActualWidth() > 0)
        {
            const auto scale = GetCurrentDpiScale();
            const auto bounds = search.TransformToVisual(_rootGrid).TransformBounds(winrt::Windows::Foundation::Rect{
                0.0f, 0.0f, static_cast<float>(search.ActualWidth()), static_cast<float>(search.ActualHeight()) });
            const auto left = gsl::narrow_cast<int>(bounds.X * scale) - rect.left;
            const auto top = gsl::narrow_cast<int>(bounds.Y * scale) - rect.top;
            const auto right = gsl::narrow_cast<int>((bounds.X + bounds.Width) * scale) - rect.left;
            const auto bottom = gsl::narrow_cast<int>((bounds.Y + bounds.Height) * scale) - rect.top;
            wil::unique_hrgn hole{ CreateRectRgn(left, top, right, bottom) };
            CombineRgn(region.get(), region.get(), hole.get(), RGN_DIFF);
        }
        if (SetWindowRgn(_dragBarWindow.get(), region.get(), TRUE))
        {
            // The system owns the region now.
            region.release();
        }
    }
    else
    {
        SetWindowPos(_dragBarWindow.get(), HWND_BOTTOM, 0, 0, 0, 0, SWP_HIDEWINDOW | SWP_NOMOVE | SWP_NOSIZE);
    }
}

// Method Description:
// - With full-bleed chrome there's no title bar. The input sink covers the
//   page's drag rects instead (the sidebar's header gap, the space under its
//   tabs, the top center capsule, and the top resize border), so they act like one.
// Return Value:
// - false when the window has a title bar, for _ResizeDragBarWindow to handle.
bool NonClientIslandWindow::_ResizeFullBleedDragWindow() noexcept
{
    if (!_fullBleed)
    {
        return false;
    }

    const auto scale = GetCurrentDpiScale();
    std::vector<RECT> rects;
    RECT bounds{ LONG_MAX, LONG_MAX, LONG_MIN, LONG_MIN };
    if (!_fullscreen)
    {
        for (const auto& r : _fullBleedDragRects)
        {
            const RECT pixels{
                std::lround(r.X * scale),
                std::lround(r.Y * scale),
                std::lround((r.X + r.Width) * scale),
                std::lround((r.Y + r.Height) * scale),
            };
            if (pixels.right <= pixels.left || pixels.bottom <= pixels.top)
            {
                continue;
            }
            rects.push_back(pixels);
            bounds.left = std::min(bounds.left, pixels.left);
            bounds.top = std::min(bounds.top, pixels.top);
            bounds.right = std::max(bounds.right, pixels.right);
            bounds.bottom = std::max(bounds.bottom, pixels.bottom);
        }
    }
    _AddTopResizeBand(rects, bounds);
    if (rects.empty())
    {
        SetWindowPos(_dragBarWindow.get(), HWND_BOTTOM, 0, 0, 0, 0, SWP_HIDEWINDOW | SWP_NOMOVE | SWP_NOSIZE);
        return true;
    }

    SetWindowPos(_dragBarWindow.get(),
                 HWND_TOP,
                 bounds.left,
                 bounds.top + _GetTopBorderHeight(),
                 bounds.right - bounds.left,
                 bounds.bottom - bounds.top,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    SetLayeredWindowAttributes(_dragBarWindow.get(), 0, 255, LWA_ALPHA);

    wil::unique_hrgn region{ CreateRectRgn(0, 0, 0, 0) };
    for (const auto& r : rects)
    {
        wil::unique_hrgn part{ CreateRectRgn(r.left - bounds.left, r.top - bounds.top, r.right - bounds.left, r.bottom - bounds.top) };
        CombineRgn(region.get(), region.get(), part.get(), RGN_OR);
    }
    if (SetWindowRgn(_dragBarWindow.get(), region.get(), TRUE))
    {
        // The system owns the region now.
        region.release();
    }
    return true;
}

// Method Description:
// - Called when the app's size changes. When that happens, the size of the drag
//   bar may have changed. If it has, we'll need to update the WindowRgn of the
//   interop window.
// Arguments:
// - <unused>
// Return Value:
// - <none>
void NonClientIslandWindow::_OnDragBarSizeChanged(winrt::Windows::Foundation::IInspectable /*sender*/,
                                                  winrt::Microsoft::UI::Xaml::SizeChangedEventArgs /*eventArgs*/)
{
    _ResizeDragBarWindow();
}

void NonClientIslandWindow::OnAppInitialized()
{
    IslandWindow::OnAppInitialized();
}

void NonClientIslandWindow::Initialize()
{
    IslandWindow::Initialize();

    _UpdateFrameMargins();

    // Set up our grid of content. We'll use _rootGrid as our root element.
    // There will be two children of this grid - the TitlebarControl, and the
    // "client content"
    _rootGrid.Children().Clear();
    Controls::RowDefinition titlebarRow{};
    Controls::RowDefinition contentRow{};
    titlebarRow.Height(GridLengthHelper::Auto());

    _rootGrid.RowDefinitions().Clear();
    _rootGrid.RowDefinitions().Append(titlebarRow);
    _rootGrid.RowDefinitions().Append(contentRow);

    // Create our titlebar control
    _titlebar = winrt::TerminalApp::TitlebarControl{ reinterpret_cast<uint64_t>(GetHandle()) };
    _dragBar = _titlebar.DragBar();

    _callbacks.dragBarSizeChanged = _dragBar.SizeChanged(winrt::auto_revoke, { this, &NonClientIslandWindow::_OnDragBarSizeChanged });
    _callbacks.rootGridSizeChanged = _rootGrid.SizeChanged(winrt::auto_revoke, { this, &NonClientIslandWindow::_OnDragBarSizeChanged });

    _rootGrid.Children().Append(_titlebar);

    Controls::Grid::SetRow(_titlebar, 0);

    // GH#3440 - When the titlebar is loaded (officially added to our UI tree),
    // then make sure to update its visual state to reflect if we're in the
    // maximized state on launch.
    _callbacks.titlebarLoaded = _titlebar.Loaded(winrt::auto_revoke, [this](auto&&, auto&&) { _OnMaximizeChange(); });

    // LOAD BEARING: call _ResizeDragBarWindow to update the position of our
    // XAML island to reflect our current bounds. In the case of a "warm init"
    // (i.e. re-using an existing window), we need to manually update the
    // island's position to fill the new window bounds.
    _ResizeDragBarWindow();
}

// Method Description:
// - Set the content of the "client area" of our window to the given content.
// Arguments:
// - content: the new UI element to use as the client content
// Return Value:
// - <none>
void NonClientIslandWindow::SetContent(winrt::Microsoft::UI::Xaml::UIElement content)
{
    _rootGrid.Children().Append(content);

    // SetRow only works on FrameworkElement's, so cast it to a FWE before
    // calling. We know that our content is a Grid, so we don't need to worry
    // about this.
    const auto fwe = content.try_as<winrt::Microsoft::UI::Xaml::FrameworkElement>();
    if (fwe)
    {
        Controls::Grid::SetRow(fwe, 1);
    }
}

// Method Description:
// - Set the content of the "titlebar area" of our window to the given content.
// Arguments:
// - content: the new UI element to use as the titlebar content
// Return Value:
// - <none>
void NonClientIslandWindow::SetTitlebarContent(winrt::Microsoft::UI::Xaml::UIElement content)
{
    _titlebar.Content(content);

    // GH#4288 - add a SizeChanged handler to this content. It's possible that
    // this element's size will change after the dragbar's. When that happens,
    // the drag bar won't send another SizeChanged event, because the dragbar's
    // _size_ didn't change, only its position.
    const auto fwe = content.try_as<winrt::Microsoft::UI::Xaml::FrameworkElement>();
    if (fwe)
    {
        fwe.SizeChanged({ this, &NonClientIslandWindow::_OnDragBarSizeChanged });
    }
}

winrt::Microsoft::UI::Xaml::Controls::Button NonClientIslandWindow::CommandSearchButton() const
{
    return _titlebar ? _titlebar.CommandSearchButton() : nullptr;
}

// Method Description:
// - This method computes the height of the little border above the title bar
//   and returns it. If the border is disabled, then this method will return 0.
// Return Value:
// - the height of the border above the title bar or 0 if it's disabled
int NonClientIslandWindow::_GetTopBorderHeight() const noexcept
{
    // No border when maximized or fullscreen.
    // Yet we still need it in the focus mode to allow dragging (GH#7012)
    if (_isMaximized || _fullscreen)
    {
        return 0;
    }

    return topBorderVisibleHeight;
}

til::rect NonClientIslandWindow::_GetDragAreaRect() const noexcept
{
    if (_dragBar && _dragBar.Visibility() == Visibility::Visible)
    {
        const auto scale = GetCurrentDpiScale();
        const auto transform = _dragBar.TransformToVisual(_rootGrid);

        // GH#9443: Previously, we'd only extend the drag bar from the left of
        // the tabs to the right of the caption buttons. Now, we're extending it
        // all the way to the right side of the window, covering the caption
        // buttons. We'll manually handle input to those buttons, to make it
        // seem like they're still getting XAML input. We do this so we can get
        // snap layout support for the maximize button.
        const auto logicalDragBarRect = winrt::Windows::Foundation::Rect{
            0.0f,
            0.0f,
            static_cast<float>(_rootGrid.ActualWidth()),
            static_cast<float>(_dragBar.ActualHeight())
        };

        const auto clientDragBarRect = transform.TransformBounds(logicalDragBarRect);

        // Make sure to trim the right side of the rectangle, so that it doesn't
        // hang off the right side of the root window. This normally wouldn't
        // matter, but UIA will still think its bounds can extend past the right
        // of the parent HWND.
        //
        // x here is the width of the tabs.
        const auto x = gsl::narrow_cast<til::CoordType>(clientDragBarRect.X * scale);

        return {
            x,
            gsl::narrow_cast<til::CoordType>(clientDragBarRect.Y * scale),
            gsl::narrow_cast<til::CoordType>((clientDragBarRect.Width + clientDragBarRect.X) * scale) - x,
            gsl::narrow_cast<til::CoordType>((clientDragBarRect.Height + clientDragBarRect.Y) * scale),
        };
    }

    return {};
}

// Method Description:
// - Called when the size of the window changes for any reason. Updates the
//   XAML island to match our new sizing and also updates the maximize icon
//   if the window went from maximized to restored or the opposite.
void NonClientIslandWindow::OnSize(const UINT width, const UINT height)
{
    _UpdateMaximizedState();

    if (_interopWindowHandle)
    {
        _UpdateIslandPosition(width, height);
    }

    // GH#11367: We need to do this,
    // otherwise the titlebar may still be partially visible
    // when we move between different DPI monitors.
    RefreshCurrentDPI();
    _UpdateFrameMargins();
}

// Method Description:
// - Checks if the window has been maximized or restored since the last time.
//   If it has been maximized or restored, then it updates the _isMaximized
//   flags and notifies of the change by calling
//   NonClientIslandWindow::_OnMaximizeChange.
void NonClientIslandWindow::_UpdateMaximizedState()
{
    const auto windowStyle = GetWindowStyle(_window.get());
    const auto newIsMaximized = WI_IsFlagSet(windowStyle, WS_MAXIMIZE);

    if (_isMaximized != newIsMaximized)
    {
        _isMaximized = newIsMaximized;
        _OnMaximizeChange();
    }
}

// Method Description:
// - Called when the windows goes from restored to maximized or from
//   maximized to restored. Updates the maximize button's icon and the frame
//   margins.
void NonClientIslandWindow::_OnMaximizeChange() noexcept
{
    if (_titlebar)
    {
        const auto windowStyle = GetWindowStyle(_window.get());
        const auto isIconified = WI_IsFlagSet(windowStyle, WS_ICONIC);

        const auto state = _isMaximized ? winrt::TerminalApp::WindowVisualState::WindowVisualStateMaximized :
                           isIconified  ? winrt::TerminalApp::WindowVisualState::WindowVisualStateIconified :
                                          winrt::TerminalApp::WindowVisualState::WindowVisualStateNormal;

        try
        {
            _titlebar.SetWindowVisualState(state);
        }
        CATCH_LOG();
    }

    // no frame margin when maximized
    _UpdateFrameMargins();
}

// Method Description:
// - Called when the size of the window changes for any reason. Updates the
//   sizes of our child XAML Islands to match our new sizing.
void NonClientIslandWindow::_UpdateIslandPosition(const UINT windowWidth, const UINT windowHeight)
{
    const auto originalTopHeight = _GetTopBorderHeight();
    // GH#7422
    // !! BODGY !!
    //
    // For inexplicable reasons, the top row of pixels on our tabs, new tab
    // button, and caption buttons is totally un-clickable. The mouse simply
    // refuses to interact with them. So when we're maximized, on certain
    // monitor configurations, this results in the top row of pixels not
    // reacting to clicks at all. To obey Fitt's Law, we're gonna shift
    // the entire island up one pixel. That will result in the top row of pixels
    // in the window actually being the _second_ row of pixels for those
    // buttons, which will make them clickable. It's perhaps not the right fix,
    // but it works.
    // _GetTopBorderHeight() returns 0 when we're maximized.
    const auto topBorderHeight = (originalTopHeight == 0) ? -1 : originalTopHeight;

    const til::point newIslandPos = { 0, topBorderHeight };

    winrt::check_bool(SetWindowPos(_interopWindowHandle,
                                   HWND_BOTTOM,
                                   newIslandPos.x,
                                   newIslandPos.y,
                                   windowWidth,
                                   windowHeight - topBorderHeight,
                                   SWP_SHOWWINDOW | SWP_NOACTIVATE));

    // This happens when we go from maximized to restored or the opposite
    // because topBorderHeight changes.
    if (!_oldIslandPos.has_value() || _oldIslandPos.value() != newIslandPos)
    {
        // The drag bar's position changed compared to the client area because
        // the island moved but we will not be notified about this in the
        // NonClientIslandWindow::OnDragBarSizeChanged method because this
        // method is only called when the position of the drag bar changes
        // **inside** the island which is not the case here.
        _ResizeDragBarWindow();

        _oldIslandPos = { newIslandPos };
    }
}

// Method Description:
// - Returns the height of the little space at the top of the window used to
//   resize the window.
// Return Value:
// - the height of the window's top resize handle
int NonClientIslandWindow::_GetResizeHandleHeight() const noexcept
{
    // there isn't a SM_CYPADDEDBORDER for the Y axis
    return ::GetSystemMetricsForDpi(SM_CXPADDEDBORDER, _currentDpi) +
           ::GetSystemMetricsForDpi(SM_CYSIZEFRAME, _currentDpi);
}

// Method Description:
// - Responds to the WM_NCCALCSIZE message by calculating and creating the new
//   window frame.
[[nodiscard]] LRESULT NonClientIslandWindow::_OnNcCalcSize(const WPARAM wParam, const LPARAM lParam) noexcept
{
    if (!wParam)
    {
        return 0;
    }

    auto params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);

    // Store the original top before the default window proc applies the
    // default frame.
    const auto originalTop = params->rgrc[0].top;

    const auto originalSize = params->rgrc[0];

    // apply the default frame
    const auto ret = DefWindowProc(_window.get(), WM_NCCALCSIZE, wParam, lParam);
    if (ret != 0)
    {
        return ret;
    }

    auto newSize = params->rgrc[0];
    // Re-apply the original top from before the size of the default frame was applied.
    newSize.top = originalTop;

    // WM_NCCALCSIZE is called before WM_SIZE
    _UpdateMaximizedState();

    // We don't need this correction when we're fullscreen. We will have the
    // WS_POPUP size, so we don't have to worry about borders, and the default
    // frame will be fine.
    if (_isMaximized && !_fullscreen)
    {
        // When a window is maximized, its size is actually a little bit more
        // than the monitor's work area. The window is positioned and sized in
        // such a way that the resize handles are outside of the monitor and
        // then the window is clipped to the monitor so that the resize handle
        // do not appear because you don't need them (because you can't resize
        // a window when it's maximized unless you restore it).
        newSize.top += _GetResizeHandleHeight();
    }

    // GH#1438 - Attempt to detect if there's an autohide taskbar, and if there
    // is, reduce our size a bit on the side with the taskbar, so the user can
    // still mouse-over the taskbar to reveal it.
    // GH#5209 - make sure to use MONITOR_DEFAULTTONEAREST, so that this will
    // still find the right monitor even when we're restoring from minimized.
    auto hMon = MonitorFromWindow(_window.get(), MONITOR_DEFAULTTONEAREST);
    if (hMon && (_isMaximized || _fullscreen))
    {
        MONITORINFO monInfo{ 0 };
        monInfo.cbSize = sizeof(MONITORINFO);
        GetMonitorInfo(hMon, &monInfo);

        // First, check if we have an auto-hide taskbar at all:
        APPBARDATA autohide{ 0 };
        autohide.cbSize = sizeof(autohide);
        auto state = (UINT)SHAppBarMessage(ABM_GETSTATE, &autohide);
        if (WI_IsFlagSet(state, ABS_AUTOHIDE))
        {
            // This helper can be used to determine if there's an auto-hide
            // taskbar on the given edge of the monitor we're currently on.
            auto hasAutohideTaskbar = [&monInfo](const UINT edge) -> bool {
                APPBARDATA data{ 0 };
                data.cbSize = sizeof(data);
                data.uEdge = edge;
                data.rc = monInfo.rcMonitor;
                auto hTaskbar = (HWND)SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &data);
                return hTaskbar != nullptr;
            };

            const auto onTop = hasAutohideTaskbar(ABE_TOP);
            const auto onBottom = hasAutohideTaskbar(ABE_BOTTOM);
            const auto onLeft = hasAutohideTaskbar(ABE_LEFT);
            const auto onRight = hasAutohideTaskbar(ABE_RIGHT);

            // If there's a taskbar on any side of the monitor, reduce our size
            // a little bit on that edge.
            //
            // Note to future code archaeologists:
            // This doesn't seem to work for fullscreen on the primary display.
            // However, testing a bunch of other apps with fullscreen modes
            // and an auto-hiding taskbar has shown that _none_ of them
            // reveal the taskbar from fullscreen mode. This includes Edge,
            // Firefox, Chrome, Sublime Text, PowerPoint - none seemed to
            // support this.
            //
            // This does however work fine for maximized.
            if (onTop)
            {
                // Peculiarly, when we're fullscreen,
                newSize.top += AutohideTaskbarSize;
            }
            if (onBottom)
            {
                newSize.bottom -= AutohideTaskbarSize;
            }
            if (onLeft)
            {
                newSize.left += AutohideTaskbarSize;
            }
            if (onRight)
            {
                newSize.right -= AutohideTaskbarSize;
            }
        }
    }

    params->rgrc[0] = newSize;

    return 0;
}

// Method Description:
// - Hit test the frame for resizing and moving.
// Arguments:
// - ptMouse: the mouse point being tested, in absolute (NOT WINDOW) coordinates.
// Return Value:
// - one of the values from
//   https://docs.microsoft.com/en-us/windows/desktop/inputdev/wm-nchittest#return-value
//   corresponding to the area of the window that was hit
[[nodiscard]] LRESULT NonClientIslandWindow::_OnNcHitTest(POINT ptMouse) const noexcept
{
    // This will handle the left, right and bottom parts of the frame because
    // we didn't change them.
    LPARAM lParam = MAKELONG(ptMouse.x, ptMouse.y);
    const auto originalRet = DefWindowProc(_window.get(), WM_NCHITTEST, 0, lParam);

    if (originalRet != HTCLIENT)
    {
        // If we're the quake window, suppress resizing on any side except the
        // bottom. I don't believe that this actually works on the top. That's
        // handled below.
        if (IsQuakeWindow())
        {
            switch (originalRet)
            {
            case HTBOTTOMRIGHT:
            case HTRIGHT:
            case HTTOPRIGHT:
            case HTTOP:
            case HTTOPLEFT:
            case HTLEFT:
            case HTBOTTOMLEFT:
                return HTCLIENT;
            }
        }
        return originalRet;
    }

    // At this point, we know that the cursor is inside the client area so it
    // has to be either the little border at the top of our custom title bar,
    // the drag bar or something else in the XAML island. But the XAML Island
    // handles WM_NCHITTEST on its own so actually it cannot be the XAML
    // Island. Then it must be the drag bar or the little border at the top
    // which the user can use to move or resize the window.

    RECT rcWindow;
    winrt::check_bool(::GetWindowRect(_window.get(), &rcWindow));

    const auto resizeBorderHeight = _GetResizeHandleHeight();
    const auto isOnResizeBorder = ptMouse.y < rcWindow.top + resizeBorderHeight;

    // the top of the drag bar is used to resize the window
    if (!_isMaximized && isOnResizeBorder)
    {
        // However, if we're the quake window, then just return HTCAPTION so we
        // don't get a resize handle on the top.
        return IsQuakeWindow() ? HTCAPTION : HTTOP;
    }

    return HTCAPTION;
}

// Method Description:
// - Sets the cursor to the sizing cursor when we hit-test the top sizing border.
//   We need to do this because we've covered it up with a child window.
[[nodiscard]] LRESULT NonClientIslandWindow::_OnSetCursor(WPARAM wParam, LPARAM lParam) const noexcept
{
    if (LOWORD(lParam) == HTCLIENT)
    {
        // Get the cursor position from the _last message_ and not from
        // `GetCursorPos` (which returns the cursor position _at the
        // moment_) because if we're lagging behind the cursor's position,
        // we still want to get the cursor position that was associated
        // with that message at the time it was sent to handle the message
        // correctly.
        const auto screenPtLparam{ GetMessagePos() };
        const auto hitTest{ SendMessage(GetHandle(), WM_NCHITTEST, 0, screenPtLparam) };
        if (hitTest == HTTOP)
        {
            // We have to set the vertical resize cursor manually on
            // the top resize handle because Windows thinks that the
            // cursor is on the client area because it asked the asked
            // the drag window with `WM_NCHITTEST` and it returned
            // `HTCLIENT`.
            // We don't want to modify the drag window's `WM_NCHITTEST`
            // handling to return `HTTOP` because otherwise, the system
            // would resize the drag window instead of the top level
            // window!
            SetCursor(LoadCursor(nullptr, IDC_SIZENS));
            return TRUE;
        }
        else
        {
            // reset cursor
            SetCursor(LoadCursor(nullptr, IDC_ARROW));
            return TRUE;
        }
    }

    return DefWindowProc(GetHandle(), WM_SETCURSOR, wParam, lParam);
}
// Method Description:
// - Get the dimensions of our non-client area, as a rect where each component
//   represents that side.
// - The .left will be a negative number, to represent that the actual side of
//   the non-client area is outside the border of our window. It's roughly 8px (
//   * DPI scaling) to the left of the visible border.
// - The .right component will be positive, indicating that the nonclient border
//   is in the positive-x direction from the edge of our client area.
// - This DOES NOT include our titlebar! It's in the client area for us.
// Arguments:
// - dpi: the scaling that we should use to calculate the border sizes.
// Return Value:
// - a til::rect whose components represent the margins of the nonclient area,
//   relative to the client area.
til::rect NonClientIslandWindow::GetNonClientFrame(UINT dpi) const noexcept
{
    const auto windowStyle = static_cast<DWORD>(GetWindowLong(_window.get(), GWL_STYLE));
    til::rect islandFrame;

    // If we failed to get the correct window size for whatever reason, log
    // the error and go on. We'll use whatever the control proposed as the
    // size of our window, which will be at least close.
    LOG_IF_WIN32_BOOL_FALSE(AdjustWindowRectExForDpi(islandFrame.as_win32_rect(), windowStyle, false, 0, dpi));

    islandFrame.top = -topBorderVisibleHeight;
    return islandFrame;
}

// Method Description:
// - Gets the difference between window and client area size.
// Arguments:
// - dpi: dpi of a monitor on which the window is placed
// Return Value
// - The size difference
til::size NonClientIslandWindow::GetTotalNonClientExclusiveSize(UINT dpi) const noexcept
{
    const auto islandFrame{ GetNonClientFrame(dpi) };
    const auto scale = GetCurrentDpiScale();

    // If we have a titlebar, this is being called after we've initialized, and
    // we can just ask that titlebar how big it wants to be.
    const auto titleBarHeight = _titlebar ? static_cast<LONG>(_titlebar.ActualHeight()) * scale : 0;

    return {
        islandFrame.right - islandFrame.left,
        islandFrame.bottom - islandFrame.top + static_cast<til::CoordType>(titleBarHeight)
    };
}

// Method Description:
// - Updates the borders of our window frame, using DwmExtendFrameIntoClientArea.
// Arguments:
// - <none>
// Return Value:
// - the HRESULT returned by DwmExtendFrameIntoClientArea.
void NonClientIslandWindow::_UpdateFrameMargins() const noexcept
{
    MARGINS margins = { 0, 0, 0, 0 };

    // GH#603: When we're in Focus Mode, hide the titlebar, by setting it to a single
    // pixel tall. Otherwise, the titlebar will be visible underneath controls with
    // vintage opacity set.
    //
    // We can't set it to all 0's unfortunately.
    if (_borderless || _fullBleed)
    {
        margins.cyTopHeight = 1;
    }
    else if (_GetTopBorderHeight() != 0)
    {
        RECT frame = {};
        winrt::check_bool(::AdjustWindowRectExForDpi(&frame, GetWindowStyle(_window.get()), FALSE, 0, _currentDpi));

        // We removed the whole top part of the frame (see handling of
        // WM_NCCALCSIZE) so the top border is missing now. We add it back here.
        // Note #1: You might wonder why we don't remove just the title bar instead
        //  of removing the whole top part of the frame and then adding the little
        //  top border back. I tried to do this but it didn't work: DWM drew the
        //  whole title bar anyways on top of the window. It seems that DWM only
        //  wants to draw either nothing or the whole top part of the frame.
        // Note #2: For some reason if you try to set the top margin to just the
        //  top border height (what we want to do), then there is a transparency
        //  bug when the window is inactive, so I've decided to add the whole top
        //  part of the frame instead and then we will hide everything that we
        //  don't need (that is, the whole thing but the little 1 pixel wide border
        //  at the top) in the WM_PAINT handler. This eliminates the transparency
        //  bug and it's what a lot of Win32 apps that customize the title bar do
        //  so it should work fine.
        //
        // Notes #3 (circa late 2022): We want to make some changes here to
        // support Mica. This introduces some complications.
        // - If we leave the titlebar visible AT ALL, then a transparent
        //   titlebar (theme.tabRow.background:#ff00ff00 for example) will allow
        //   the DWM titlebar to be visible, underneath our content. EVEN MORE
        //   SO: Mica + "show accent color on title bars" will _always_ show the
        //   accent-colored strip of the titlebar, even on top of the Mica.
        // - It _seems_ like we can just set this to 0, and have it work. You'd
        //   be wrong. On Windows 10, setting this to 0 will cause the topmost
        //   pixel of our window to be just a little darker than the rest of the
        //   frame. So ONLY set this to 0 when the user has explicitly asked for
        //   Mica. Though it won't do anything on Windows 10, they should be
        //   able to opt back out of having that weird dark pixel.
        // - This is LOAD-BEARING. By having the titlebar a totally empty rect,
        //   DWM will know that we don't have the traditional titlebar, and will
        //   use NCHITTEST to determine where to place the Snap Flyout. The drag
        //   rect will handle that.

        margins.cyTopHeight = (_useMica || _acrylicBackdrop || _titlebarOpacity < 1.0) ? 0 : -frame.top;
    }

    // Extend the frame into the client area. microsoft/terminal#2735 - Just log
    // the failure here, don't crash. If DWM crashes for any reason, calling
    // THROW_IF_FAILED() will cause us to take a trip upstate. Just log, and
    // we'll fix ourselves when DWM comes back.
    LOG_IF_FAILED(DwmExtendFrameIntoClientArea(_window.get(), &margins));
}

// Method Description:
// - Handle window messages from the message loop.
// Arguments:
// - message: A window message ID identifying the message.
// - wParam: The contents of this parameter depend on the value of the message parameter.
// - lParam: The contents of this parameter depend on the value of the message parameter.
// Return Value:
// - The return value is the result of the message processing and depends on the
//   message sent.
[[nodiscard]] LRESULT NonClientIslandWindow::MessageHandler(UINT const message,
                                                            WPARAM const wParam,
                                                            LPARAM const lParam) noexcept
{
    switch (message)
    {
    case WM_NCACTIVATE:
    {
        const bool activated = LOWORD(wParam) != 0;
        _titlebar.Focused(activated); _HookNcInputWindow(); // #18: see _HookNcInputWindow
        break;
    }
    case WM_PARENTNOTIFY: if (LOWORD(wParam) == WM_CREATE) { _HookNcInputWindow(); } break; case WM_SETCURSOR: if (LOWORD(lParam) == HTCAPTION) { _HookNcInputWindow(); } // #18: hooks the tab row's input window when WinUI creates it (no WS_EX_NOPARENTNOTIFY), else over the caption
        return _OnSetCursor(wParam, lParam);
    case WM_DISPLAYCHANGE:
        // GH#4166: When the DPI of the monitor changes out from underneath us,
        // resize our drag bar, to reflect its newly scaled size.
        _ResizeDragBarWindow();
        return 0;
    case WM_NCCALCSIZE:
        return _OnNcCalcSize(wParam, lParam);
    case WM_NCHITTEST:
        return _OnNcHitTest({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) });
    case WM_PAINT:
        return _OnPaint();
    case WM_NCRBUTTONUP:
    case WM_NCMBUTTONUP: case WM_NCMBUTTONDOWN: case WM_MBUTTONUP: case WM_CAPTURECHANGED: // Tab tear-out makes the tab list a caption region: see _TabRowNonClientClick (#18).
        if (_TabRowNonClientClick(message, wParam, lParam))
        {
            return 0;
        }
        if (message == WM_NCRBUTTONUP && wParam == HTCAPTION) { OpenSystemMenu(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)); } // DefWindowProc doesn't open it.
        break;
    }

    return IslandWindow::MessageHandler(message, wParam, lParam);
}

// Method Description:
// - This method is called when the window receives the WM_PAINT message.
// - It paints the client area with the color of the title bar to hide the
//   system's title bar behind the XAML Islands window during a resize.
//   Indeed, the XAML Islands window doesn't resize at the same time than
//   the top level window
//   (see https://github.com/microsoft/microsoft-ui-xaml/issues/759).
// Return Value:
// - The value returned from the window proc.
[[nodiscard]] LRESULT NonClientIslandWindow::_OnPaint() noexcept
{
    if (!_titlebar)
    {
        return 0;
    }

    PAINTSTRUCT ps{ 0 };
    const auto hdc = wil::BeginPaint(_window.get(), &ps);
    if (!hdc)
    {
        return 0;
    }

    const auto topBorderHeight = _GetTopBorderHeight();

    if (ps.rcPaint.top < topBorderHeight)
    {
        auto rcTopBorder = ps.rcPaint;
        rcTopBorder.bottom = topBorderHeight;

        // To show the original top border, we have to paint on top of it with
        // the alpha component set to 0. This page recommends to paint the area
        // in black using the stock BLACK_BRUSH to do this:
        // https://docs.microsoft.com/en-us/windows/win32/dwm/customframe#extending-the-client-frame
        ::FillRect(hdc.get(), &rcTopBorder, GetStockBrush(BLACK_BRUSH));
    }

    if (ps.rcPaint.bottom > topBorderHeight)
    {
        auto rcRest = ps.rcPaint;
        rcRest.top = topBorderHeight;

        const auto backgroundBrush = _titlebar.Background();
        const auto backgroundSolidBrush = backgroundBrush.try_as<Media::SolidColorBrush>();
        const auto backgroundAcrylicBrush = backgroundBrush.try_as<Media::AcrylicBrush>();

        til::color backgroundColor = StaticColors::Black;
        if (backgroundSolidBrush)
        {
            backgroundColor = backgroundSolidBrush.Color();
        }
        else if (backgroundAcrylicBrush)
        {
            backgroundColor = backgroundAcrylicBrush.FallbackColor();
        }

        if (!_backgroundBrush || backgroundColor != _backgroundBrushColor)
        {
            // Create brush for titlebar color.
            _backgroundBrush = wil::unique_hbrush(CreateSolidBrush(backgroundColor));
        }

        // To hide the original title bar, we have to paint on top of it with
        // the alpha component set to 255. This is a hack to do it with GDI.
        // See NonClientIslandWindow::_UpdateFrameMargins for more information.
        HDC opaqueDc;
        BP_PAINTPARAMS params = { sizeof(params), BPPF_NOCLIP | BPPF_ERASE };
        auto buf = BeginBufferedPaint(hdc.get(), &rcRest, BPBF_TOPDOWNDIB, &params, &opaqueDc);
        if (!buf || !opaqueDc)
        {
            // MSFT:34673647 - BeginBufferedPaint can fail, but it probably
            // shouldn't bring the whole Terminal down with it. So don't
            // throw_last_error here.
            LOG_LAST_ERROR();
            return 0;
        }

        ::FillRect(opaqueDc, &rcRest, _backgroundBrush.get());
        ::BufferedPaintSetAlpha(buf, nullptr, 255);
        ::EndBufferedPaint(buf, TRUE);
    }

    return 0;
}

// Method Description:
// - Called when the app wants to change its theme. We'll update the frame
//   theme to match the new theme.
// Arguments:
// - requestedTheme: the ElementTheme to use as the new theme for the UI
// Return Value:
// - <none>
void NonClientIslandWindow::OnApplicationThemeChanged(const ElementTheme& requestedTheme)
{
    IslandWindow::OnApplicationThemeChanged(requestedTheme);

    _theme = requestedTheme;
}

// Method Description:
// - Enable or disable borderless mode. When entering borderless mode, we'll
//   need to manually hide the entire titlebar.
// - See also IslandWindow::_SetIsBorderless, which does similar, but different work.
// Arguments:
// - borderlessEnabled: If true, we're entering borderless mode. If false, we're leaving.
// Return Value:
// - <none>
void NonClientIslandWindow::_SetIsBorderless(const bool borderlessEnabled)
{
    _borderless = borderlessEnabled;

    // Explicitly _don't_ call IslandWindow::_SetIsBorderless. That version will
    // change the window styles appropriately for the window with the default
    // titlebar, but for the tabs-in-titlebar mode, we can just get rid of the
    // title bar entirely.

    if (_titlebar)
    {
        _ApplyTitlebarVisibility();
    }

    // Update the margins when entering/leaving focus mode, so we can prevent
    // the titlebar from showing through transparent terminal controls
    _UpdateFrameMargins();

    // GH#4224 - When the auto-hide taskbar setting is enabled, then we don't
    // always get another window message to trigger us to remove the drag bar.
    // So, make sure to update the size of the drag region here, so that it
    // _definitely_ goes away.
    _ResizeDragBarWindow();

    // Resize the window, with SWP_FRAMECHANGED, to trigger user32 to
    // recalculate the non/client areas
    const til::rect windowPos{ GetWindowRect() };
    SetWindowPos(GetHandle(),
                 HWND_TOP,
                 windowPos.left,
                 windowPos.top,
                 windowPos.width(),
                 windowPos.height(),
                 SWP_SHOWWINDOW | SWP_FRAMECHANGED | SWP_NOACTIVATE);
}

// Method Description:
// - Enable or disable fullscreen mode. When entering fullscreen mode, we'll
//   need to check whether to hide the titlebar.
// - See also IslandWindow::_SetIsFullscreen, which does additional work.
// Arguments:
// - fullscreenEnabled: If true, we're entering fullscreen mode. If false, we're leaving.
// Return Value:
// - <none>
void NonClientIslandWindow::_SetIsFullscreen(const bool fullscreenEnabled)
{
    IslandWindow::_SetIsFullscreen(fullscreenEnabled);
    _UpdateTitlebarVisibility();
    // GH#4224 - When the auto-hide taskbar setting is enabled, then we don't
    // always get another window message to trigger us to remove the drag bar.
    // So, make sure to update the size of the drag region here, so that it
    // _definitely_ goes away.
    _ResizeDragBarWindow();
}

void NonClientIslandWindow::SetShowTabsFullscreen(const bool newShowTabsFullscreen)
{
    IslandWindow::SetShowTabsFullscreen(newShowTabsFullscreen);

    // don't waste time recalculating UI elements if we're not
    // in fullscreen state - this setting doesn't affect other
    // window states
    if (_fullscreen)
    {
        _UpdateTitlebarVisibility();
    }
}

void NonClientIslandWindow::_UpdateTitlebarVisibility()
{
    if (!_titlebar)
    {
        return;
    }

    _ApplyTitlebarVisibility();
    _titlebar.FullscreenChanged(_fullscreen);
}

// Full-bleed chrome hides the title bar by giving it no height rather than
// collapsing it: the tab view inside drives tab selection, and a tab view that
// was collapsed from the start never gets its template, so it never selects.
void NonClientIslandWindow::_ApplyTitlebarVisibility()
{
    const auto visible = _IsTitlebarVisible();
    const auto zeroHeight = !visible && _fullBleed;
    _titlebar.Visibility(visible || zeroHeight ? Visibility::Visible : Visibility::Collapsed);
    _titlebar.Height(zeroHeight ? 0.0 : NAN);
}

// Method Description:
// - Returns true if the titlebar is visible. For borderless mode (aka "focus mode"),
//   this will return false. For fullscreen, this will return false unless the user
//   has enabled fullscreen tabs.
// Arguments:
// - <none>
// Return Value:
// - true iff the titlebar is visible
bool NonClientIslandWindow::_IsTitlebarVisible() const
{
    return !_borderless && !_fullBleed && (!_fullscreen || _showTabsFullscreen);
}

void NonClientIslandWindow::SetTitlebarBackground(winrt::Microsoft::UI::Xaml::Media::Brush brush)
{
    _titlebar.Background(brush);
}

void NonClientIslandWindow::UseMica(const bool newValue, const double titlebarOpacity)
{
    // Stash internally if we're using Mica. If we aren't, we don't want to
    // totally blow away our titlebar with DwmExtendFrameIntoClientArea,
    // especially on Windows 10
    _useMica = newValue;
    _titlebarOpacity = titlebarOpacity;

    IslandWindow::UseMica(newValue, titlebarOpacity);

    _UpdateFrameMargins();
}

void NonClientIslandWindow::SetCommandPaletteShortcut(const winrt::hstring& keyChord)
{
    if (_titlebar)
    {
        _titlebar.SetCommandPaletteShortcut(keyChord);
    }
}

winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton NonClientIslandWindow::SidebarToggleButton() const
{
    return _titlebar ? _titlebar.SidebarToggleButton() : nullptr;
}

void NonClientIslandWindow::SetSidebarToggleState(const bool visible, const bool open, const winrt::hstring& keyChord, const double sidebarWidth)
{
    if (_titlebar)
    {
        _titlebar.SetSidebarToggleState(visible, open, keyChord, sidebarWidth);
    }
}

// Method Description:
// - Full-bleed chrome ("tabsPosition" left/right/bottom): the page's tabs run the
//   window's full height or width, so hide the title bar like focus mode does, and drag
//   the window from the page's rects instead.
// - dragRects: the areas that drag the window; bandHoles: the page's pills,
//   which the top resize band goes around. In DIPs relative to the page.
void NonClientIslandWindow::SetFullBleedChrome(const bool enabled, std::vector<winrt::Windows::Foundation::Rect> dragRects, std::vector<winrt::Windows::Foundation::Rect> bandHoles)
{
    _fullBleedDragRects = std::move(dragRects);
    _fullBleedBandHoles = std::move(bandHoles);
    if (_fullBleed != enabled)
    {
        _fullBleed = enabled;
        _UpdateTitlebarVisibility();
        // Like focus mode, keep the title bar from showing through.
        _UpdateFrameMargins();
    }
    _ResizeDragBarWindow();
}

// Method Description:
// - Full-bleed chrome has no title bar, so the XAML island would take the
//   window's top edge. Cover a strip across its whole width instead, as tall
//   as the terminals' top padding (8 DIPs, the gap above their text): its top
//   4 DIPs resize the window and the rest drags it like a title bar
//   (_dragBarNcHitTest; maximized, it all drags). The sidebar header's buttons
//   start below it. A pill the page shows (its buttons) stays clickable: the
//   strip goes around it. In island pixels, like the page's drag rects.
void NonClientIslandWindow::_AddTopResizeBand(std::vector<RECT>& rects, RECT& bounds) const noexcept
{
    if (_fullscreen)
    {
        return;
    }
    RECT client{};
    if (!GetClientRect(_window.get(), &client))
    {
        return;
    }
    // The island starts below the top frame line.
    const auto scale = GetCurrentDpiScale();
    const auto height = std::max<int>(_GetResizeHandleHeight() - _GetTopBorderHeight(), std::lround(8 * scale));
    if (height <= 0 || client.right <= client.left)
    {
        return;
    }
    std::vector<RECT> pieces{ RECT{ 0, 0, client.right - client.left, height } };
    for (const auto& h : _fullBleedBandHoles)
    {
        const RECT hole{
            static_cast<LONG>(std::floor(h.X * scale)),
            static_cast<LONG>(std::floor(h.Y * scale)),
            static_cast<LONG>(std::ceil((h.X + h.Width) * scale)),
            static_cast<LONG>(std::ceil((h.Y + h.Height) * scale)),
        };
        std::vector<RECT> rest;
        for (const auto& p : pieces)
        {
            RECT overlap{};
            if (!IntersectRect(&overlap, &p, &hole))
            {
                rest.push_back(p);
                continue;
            }
            // What's left of p: the strips above and below the hole, then beside it.
            if (p.top < overlap.top)
            {
                rest.push_back({ p.left, p.top, p.right, overlap.top });
            }
            if (overlap.bottom < p.bottom)
            {
                rest.push_back({ p.left, overlap.bottom, p.right, p.bottom });
            }
            if (p.left < overlap.left)
            {
                rest.push_back({ p.left, overlap.top, overlap.left, overlap.bottom });
            }
            if (overlap.right < p.right)
            {
                rest.push_back({ overlap.right, overlap.top, p.right, overlap.bottom });
            }
        }
        pieces = std::move(rest);
    }
    for (const auto& piece : pieces)
    {
        rects.push_back(piece);
        bounds.left = std::min(bounds.left, piece.left);
        bounds.top = std::min(bounds.top, piece.top);
        bounds.right = std::max(bounds.right, piece.right);
        bounds.bottom = std::max(bounds.bottom, piece.bottom);
    }
}

// Method Description:
// - Full-bleed chrome: XAML doesn't see the pointer over the input sink (the
//   top resize band and the page's drag areas), so tell the page where it is,
//   for the hover that reveals the top center drag capsule.
// Arguments:
// - lparam: the WM_NCMOUSEMOVE position, in screen pixels.
void NonClientIslandWindow::_OnSinkPointerMoved(const LPARAM lparam)
{
    if (_fullBleed)
    {
        SinkPointerMoved.raise(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
    }
}

// Method Description:
// - Full-bleed's top strip (_AddTopResizeBand): how far down from the
//   window's top, counting the frame line, it resizes the window rather than
//   dragging it. About 4 DIPs, like a thin top edge.
int NonClientIslandWindow::_FullBleedTopResizeHeight() const noexcept
{
    return static_cast<int>(std::lround(4 * GetCurrentDpiScale()));
}

// BEGIN tabRowNcGesture (tools\tabrow_nc_test.cpp compiles this block with mocks)
// The middle press/release bookkeeping of NonClientIslandWindow::_TabRowNonClientClick,
// kept free of Win32 calls:
// - middleCaptured is the calling window's own flag (a member, never thread_local):
//   WindowEmperor runs every window on one thread, so a message to one window must not
//   read, clear or release another window's gesture.
// - dispatch(kind, point) hands an event to the tab row and returns true if a tab took
//   it. Kinds: 0 right release, 1 middle press, 2 middle release, 3 middle cancel.
// - toPoint(fromClient) places this message in XAML host DIPs (its lParam is screen
//   coordinates, or capture-window client ones for WM_MBUTTONUP); nullopt if it can't.
// - capture() takes the mouse and returns whether we now own it; owns() says whether
//   this window holds the thread's capture right now; release() gives the thread's
//   capture back, so it runs only right after owns() confirmed it is ours.
// Only the release of a capture we still own (WM_MBUTTONUP) may commit (kind 2). A press
// we can't capture, a release we can't place or no longer own, a capture lost first, and
// any uncaptured WM_NCMBUTTONUP all cancel (kind 3, sent without a point).
template<typename Dispatch, typename ToPoint, typename Capture, typename Owns, typename Release>
bool TabRowNcGesture(const UINT message, const WPARAM wParam, bool& middleCaptured, uint32_t& kindOut, Dispatch&& dispatch, ToPoint&& toPoint, Capture&& capture, Owns&& owns, Release&& release)
{
    using P = std::remove_cvref_t<decltype(*toPoint(false))>;
    const auto send = [&](const uint32_t kind, const P& point) {
        kindOut = kind;
        return dispatch(kind, point);
    };
    const auto releaseOwned = [&]() {
        if (!owns())
        {
            return false;
        }
        release();
        return true;
    };
    switch (message)
    {
    case WM_NCRBUTTONUP:
        if (wParam == HTCAPTION)
        {
            if (const auto point = toPoint(false))
            {
                return send(0, *point);
            }
        }
        return false;
    case WM_NCMBUTTONDOWN:
        if (wParam == HTCAPTION)
        {
            if (const auto point = toPoint(false); point && send(1, *point))
            {
                middleCaptured = capture();
                if (!middleCaptured)
                {
                    send(3, P{});
                    return false;
                }
                return true;
            }
        }
        return false;
    case WM_MBUTTONUP:
        if (middleCaptured)
        {
            middleCaptured = false;
            const auto point = toPoint(true);
            if (releaseOwned() && point)
            {
                return send(2, *point);
            }
            send(3, P{});
        }
        return false;
    case WM_NCMBUTTONUP:
        if (middleCaptured)
        {
            middleCaptured = false;
            releaseOwned();
        }
        send(3, P{});
        return false;
    case WM_CAPTURECHANGED:
        if (middleCaptured)
        {
            middleCaptured = false;
            send(3, P{});
        }
        return false;
    default:
        return false;
    }
}
// END tabRowNcGesture

// Method Description:
// - With tab tear-out on, the WinUI TabView makes its tab list a caption region,
//   so right and middle clicks on a tab (or in its rename box) arrive here as
//   non-client messages instead of reaching XAML. Hands them to the tab row
//   (TabRowNcGesture above): a right click opens the tab's or its rename box's
//   menu; a middle press captures the mouse and its release closes the tab only
//   over the same tab; everything else cancels.
// - With WT_STARTUP_TRACE set, records each one (message, hit-test code, kind, taken).
// Return Value:
// - true if the tab row took a release; else the caller keeps its old behavior.
//   Presses, cancels and capture changes always continue to the old handling.
bool NonClientIslandWindow::_TabRowNonClientClick(const UINT message, const WPARAM wParam, const LPARAM lParam) noexcept
{
    auto& middleCaptured = _tabRowMiddleCaptured;
    auto taken = false;
    auto kind = UINT32_MAX;
    POINT screen{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
    if (TabRowNonClientClick)
    {
        try
        {
            taken = TabRowNcGesture(
                message, wParam, middleCaptured, kind,
                [&](const uint32_t k, const winrt::Windows::Foundation::Point& point) { return TabRowNonClientClick(point, k); },
                [&](const bool fromClient) -> std::optional<winrt::Windows::Foundation::Point> {
                    auto pt = screen;
                    if (fromClient && !ClientToScreen(GetHandle(), &pt))
                    {
                        return std::nullopt;
                    }
                    screen = pt;
                    if (!ScreenToClient(_interopWindowHandle, &pt))
                    {
                        return std::nullopt;
                    }
                    const auto scale = GetCurrentDpiScale();
                    return winrt::Windows::Foundation::Point{ pt.x / scale, pt.y / scale };
                },
                [&]() {
                    SetCapture(GetHandle());
                    return GetCapture() == GetHandle();
                },
                [&]() { return GetCapture() == GetHandle(); },
                [&]() { ReleaseCapture(); });
        }
        catch (...)
        {
            LOG_CAUGHT_EXCEPTION();
            taken = false;
            if (std::exchange(middleCaptured, false) && GetCapture() == GetHandle())
            {
                ReleaseCapture();
            }
            try
            {
                TabRowNonClientClick({}, 3);
            }
            CATCH_LOG();
        }
    }
    if ((kind != UINT32_MAX || message == WM_NCRBUTTONUP || message == WM_NCMBUTTONUP) && ::Microsoft::Console::Utils::StartupTrace::File() != INVALID_HANDLE_VALUE)
    {
        char line[112];
        if (sprintf_s(&line[0], sizeof(line), "tabrowNc msg=0x%X ht=%u screen=%ld,%ld kind=%d handled=%d", message, static_cast<unsigned>(wParam), screen.x, screen.y, static_cast<int>(kind), taken ? 1 : 0) > 0)
        {
            WT_STARTUP_MARK(&line[0]);
        }
    }
    return taken && (kind == 0 || kind == 2);
}

// #18: with tab tear-out on, WinUI covers the tab row with an InputNonClientPointerSource child
// window that answers WM_NCHITTEST with HTCAPTION itself. Right and middle clicks on a tab then go
// to that child and never reach MessageHandler above, so a right click became the system menu and
// a middle click did nothing. Once WinUI has created the child, we subclass it (it lives on this
// window's thread) and offer those clicks to the tab row first:
// - a right press is swallowed where its release will open a tab's (or rename box's) menu;
// - right release, middle press and middle release go through _TabRowNonClientClick, as here.
// Anything the tab row doesn't take, and every other message, goes on to the child's own procedure.
static constexpr const wchar_t* ncInputClassName{ L"InputNonClientPointerSource" };
// Each hooked child's entry: its owner (cleared on detach) and the procedure it forwards to (the one
// our install actually replaced). Entries live in a process-wide map (SRWLOCK) that is allocated
// before the install, so nothing after the install can fail. An entry is erased only once our
// procedure is out of the child's chain (a confirmed restore) or the child is destroyed.
struct NcInputEntry
{
    NonClientIslandWindow* owner{ nullptr };
    WNDPROC prev{ nullptr };
};
static SRWLOCK ncInputLock = SRWLOCK_INIT;
static std::unordered_map<HWND, NcInputEntry>& ncInputEntries() noexcept
{
    static std::unordered_map<HWND, NcInputEntry> entries;
    return entries;
}
static NcInputEntry ncInputGet(const HWND child) noexcept
{
    AcquireSRWLockShared(&ncInputLock);
    const auto& entries = ncInputEntries();
    const auto it = entries.find(child);
    const auto entry = it == entries.end() ? NcInputEntry{} : it->second;
    ReleaseSRWLockShared(&ncInputLock);
    return entry;
}
// Inserts (may allocate, so it's the only call that can fail) or updates an entry.
static bool ncInputPut(const HWND child, const NcInputEntry entry) noexcept
{
    auto ok = false;
    AcquireSRWLockExclusive(&ncInputLock);
    try
    {
        ncInputEntries()[child] = entry;
        ok = true;
    }
    catch (...)
    {
    }
    ReleaseSRWLockExclusive(&ncInputLock);
    return ok;
}
// Updates an existing entry in place (no allocation); false if there's none.
static bool ncInputUpdate(const HWND child, NonClientIslandWindow* const owner, const WNDPROC prev, const bool setPrev) noexcept
{
    auto found = false;
    AcquireSRWLockExclusive(&ncInputLock);
    auto& entries = ncInputEntries();
    if (const auto it = entries.find(child); it != entries.end())
    {
        it->second.owner = owner;
        if (setPrev)
        {
            it->second.prev = prev;
        }
        found = true;
    }
    ReleaseSRWLockExclusive(&ncInputLock);
    return found;
}
static void ncInputErase(const HWND child) noexcept
{
    AcquireSRWLockExclusive(&ncInputLock);
    ncInputEntries().erase(child);
    ReleaseSRWLockExclusive(&ncInputLock);
}
static const wchar_t* ncModuleName(const void* address) noexcept
{
    static thread_local wchar_t name[MAX_PATH];
    HMODULE module{};
    name[0] = L'\0';
    if (address && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(address), &module))
    {
        wchar_t path[MAX_PATH];
        if (GetModuleFileNameW(module, &path[0], MAX_PATH))
        {
            const auto slash = wcsrchr(&path[0], L'\\');
            wcscpy_s(&name[0], MAX_PATH, slash ? slash + 1 : &path[0]);
        }
    }
    return &name[0];
}

void NonClientIslandWindow::_HookNcInputWindow() noexcept
{
    if (_ncInputWindow && IsWindow(_ncInputWindow))
    {
        return;
    }
    _ncInputWindow = nullptr;
    HWND found{ nullptr };
    EnumChildWindows(
        GetHandle(), [](HWND child, LPARAM out) -> BOOL {
            wchar_t cls[64]{};
            if (GetClassNameW(child, &cls[0], 64) && wcscmp(&cls[0], ncInputClassName) == 0)
            {
                *reinterpret_cast<HWND*>(out) = child;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&found));
    // A child we already failed to hook isn't retried; a new child (WinUI recreated it) is.
    if (!found || found == _ncInputFailed || GetWindowThreadProcessId(found, nullptr) != GetCurrentThreadId())
    {
        return;
    }
    // Our procedure may still be in the child's chain (an earlier unhook couldn't take it out, or
    // something subclassed the child after us): its entry still holds the procedure it forwards to.
    if (ncInputUpdate(found, this, nullptr, false))
    {
        _ncInputWindow = found;
        _NcInputTrace("tabrowNcHook reattached child=0x%p err=%lu", found, 0);
        return;
    }
    const auto ours = reinterpret_cast<LONG_PTR>(&NonClientIslandWindow::_NcInputWndProc);
    const auto prev = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(found, GWLP_WNDPROC));
    // The entry (owner + procedure to forward to) exists before the install, so the first message
    // our procedure sees has both.
    if (!prev || !ncInputPut(found, { this, prev }))
    {
        _ncInputFailed = found;
        _NcInputTrace("tabrowNcHook entry failed child=0x%p err=%lu", found, GetLastError());
        return;
    }
    SetLastError(0);
    const auto replaced = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(found, GWLP_WNDPROC, ours));
    const auto err = GetLastError();
    if (!replaced && err)
    {
        // Documented failure (0 with a last error; the old procedure wasn't 0): ours isn't installed.
        ncInputErase(found);
        _ncInputFailed = found;
        _NcInputTrace("tabrowNcHook install failed child=0x%p err=%lu", found, err);
        return;
    }
    // Installed: forward to what the install actually replaced (an in-place update, can't fail).
    const auto actual = replaced ? replaced : prev;
    ncInputUpdate(found, this, actual, true);
    _ncInputWindow = found;
    if (GetWindowLongPtrW(found, GWLP_WNDPROC) != ours)
    {
        // Installed, but no longer first in the chain (or the readback failed): ours still forwards.
        _NcInputTrace("tabrowNcHook readback differs child=0x%p err=%lu", found, GetLastError());
    }
    if (::Microsoft::Console::Utils::StartupTrace::File() != INVALID_HANDLE_VALUE)
    {
        // Also records which module owns this window's own procedure: something other than
        // WindowsTerminal.exe means the window is subclassed ahead of MessageHandler.
        const auto own = reinterpret_cast<const void*>(GetWindowLongPtrW(GetHandle(), GWLP_WNDPROC));
        char line[200];
        std::wstring prevModule{ ncModuleName(reinterpret_cast<const void*>(actual)) };
        if (sprintf_s(&line[0], sizeof(line), "tabrowNcHook child=0x%p childProc=%ls windowProc=%ls", found, prevModule.c_str(), ncModuleName(own)) > 0)
        {
            WT_STARTUP_MARK(&line[0]);
        }
    }
}

void NonClientIslandWindow::_UnhookNcInputWindow() noexcept
{
    const auto child = std::exchange(_ncInputWindow, nullptr);
    if (!child)
    {
        return;
    }
    // First the owner (in place, can't fail): from here on _NcInputWndProc only forwards and never
    // touches this object. The entry keeps the procedure it forwards to.
    ncInputUpdate(child, nullptr, nullptr, false);
    if (!IsWindow(child))
    {
        ncInputErase(child);
        return;
    }
    const auto ours = reinterpret_cast<LONG_PTR>(&NonClientIslandWindow::_NcInputWndProc);
    const auto prev = ncInputGet(child).prev;
    if (!prev || GetWindowLongPtrW(child, GWLP_WNDPROC) != ours)
    {
        // Something subclassed the child after us: ours stays in its chain and keeps forwarding.
        return;
    }
    SetLastError(0);
    const auto replaced = SetWindowLongPtrW(child, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(prev));
    const auto err = GetLastError();
    if (replaced == ours && GetWindowLongPtrW(child, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(prev))
    {
        ncInputErase(child);
        return;
    }
    // Not confirmed out of the chain: keep the entry so the ownerless hook still forwards.
    _NcInputTrace("tabrowNcHook restore unconfirmed child=0x%p err=%lu", child, err);
}
void NonClientIslandWindow::_NcInputTrace(const char* format, const HWND child, const unsigned long err) noexcept
{
    if (::Microsoft::Console::Utils::StartupTrace::File() != INVALID_HANDLE_VALUE)
    {
        char line[120];
        if (sprintf_s(&line[0], sizeof(line), format, child, err) > 0)
        {
            WT_STARTUP_MARK(&line[0]);
        }
    }
}

// Kind 4 (the default): whether a right release at this screen point would open a tab's menu (a
// hit test only). Kind 5: a left double-click there renames the tab under it.
bool NonClientIslandWindow::_TabRowOverTab(const LPARAM lParam, const uint32_t kind) noexcept
{
    POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
    if (!TabRowNonClientClick || !ScreenToClient(_interopWindowHandle, &pt))
    {
        return false;
    }
    const auto scale = GetCurrentDpiScale();
    try
    {
        return TabRowNonClientClick(winrt::Windows::Foundation::Point{ pt.x / scale, pt.y / scale }, kind);
    }
    CATCH_LOG();
    return false;
}

LRESULT __stdcall NonClientIslandWindow::_NcInputWndProc(HWND const window, UINT const message, WPARAM const wparam, LPARAM const lparam) noexcept
{
    const auto entry = ncInputGet(window);
    if (const auto self = entry.owner)
    {
        switch (message)
        {
        case WM_NCRBUTTONDOWN:
        case WM_NCRBUTTONDBLCLK:
        case WM_NCLBUTTONDBLCLK: // A double-click on a tab renames it (TabViewItem.DoubleTapped never fires here); elsewhere the caption maximizes.
            if (wparam == HTCAPTION && self->_TabRowOverTab(lparam, message == WM_NCLBUTTONDBLCLK ? 5u : 4u))
            {
                if (::Microsoft::Console::Utils::StartupTrace::File() != INVALID_HANDLE_VALUE)
                {
                    char line[96];
                    if (sprintf_s(&line[0], sizeof(line), "tabrowNc msg=0x%X ht=%u screen=%ld,%ld kind=%u handled=1", message, static_cast<unsigned>(wparam), GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), message == WM_NCLBUTTONDBLCLK ? 5u : 4u) > 0)
                    {
                        WT_STARTUP_MARK(&line[0]);
                    }
                }
                return 0;
            }
            break;
        case WM_NCRBUTTONUP:
        case WM_NCMBUTTONDOWN:
        case WM_NCMBUTTONUP:
            if (self->_TabRowNonClientClick(message, wparam, lparam) || (message == WM_NCMBUTTONDOWN && self->_tabRowMiddleCaptured))
            {
                return 0;
            }
            break;
        case WM_NCDESTROY:
            self->_UnhookNcInputWindow();
            break;
        default:
            break;
        }
    }
    if (message == WM_NCDESTROY)
    {
        // The child is going away: its entry goes too (entry.prev was read above).
        ncInputErase(window);
    }
    // entry.prev is only missing for a window with no entry, which our procedure never stays on.
    return entry.prev ? CallWindowProcW(entry.prev, window, message, wparam, lparam) : DefWindowProcW(window, message, wparam, lparam);
}