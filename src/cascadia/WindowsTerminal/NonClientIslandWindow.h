/*++
Copyright (c) Microsoft Corporation

Module Name:
- NonClientIslandWindow.h

Abstract:
- This class represents a window hosting two XAML Islands. One is in the client
  area of the window, as it is in the base IslandWindow class. The second is in
  the titlebar of the window, in the "non-client" area of the window. This
  enables an app to place xaml content in the titlebar.
- Placing content in the frame is enabled with DwmExtendFrameIntoClientArea. See
  https://docs.microsoft.com/en-us/windows/desktop/dwm/customframe
  for information on how this is done.

Author(s):
    Mike Griese (migrie) April-2019
--*/

#pragma once
#include "IslandWindow.h"

class NonClientIslandWindow : public IslandWindow
{
public:
    // this is the same for all DPIs
    static constexpr const int topBorderVisibleHeight = 1;

    NonClientIslandWindow(const winrt::Microsoft::UI::Xaml::ElementTheme& requestedTheme) noexcept;
    ~NonClientIslandWindow();

    virtual void Close() override;
    void MakeWindow() noexcept override;
    virtual void OnSize(const UINT width, const UINT height) override;

    [[nodiscard]] virtual LRESULT MessageHandler(UINT const message, WPARAM const wparam, LPARAM const lparam) noexcept;

    virtual til::rect GetNonClientFrame(UINT dpi) const noexcept override;
    virtual til::size GetTotalNonClientExclusiveSize(UINT dpi) const noexcept override;

    void Initialize() override;

    void OnAppInitialized() override;
    void SetContent(winrt::Microsoft::UI::Xaml::UIElement content) override;
    void SetTitlebarContent(winrt::Microsoft::UI::Xaml::UIElement content);
    winrt::Microsoft::UI::Xaml::Controls::Button CommandSearchButton() const;
    void SetCommandPaletteShortcut(const winrt::hstring& keyChord);
    winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton SidebarToggleButton() const;
    void SetSidebarToggleState(const bool visible, const bool open, const winrt::hstring& keyChord, const double sidebarWidth);
    void SetFullBleedChrome(const bool enabled, std::vector<winrt::Windows::Foundation::Rect> dragRects, std::vector<winrt::Windows::Foundation::Rect> bandHoles = {});
    void OnApplicationThemeChanged(const winrt::Microsoft::UI::Xaml::ElementTheme& requestedTheme) override;

    void SetTitlebarBackground(winrt::Microsoft::UI::Xaml::Media::Brush brush);
    void SetShowTabsFullscreen(const bool newShowTabsFullscreen) override;

    virtual void UseMica(const bool newValue, const double titlebarOpacity) override;

private:
    std::optional<til::point> _oldIslandPos;

    winrt::TerminalApp::TitlebarControl _titlebar{ nullptr };

    wil::unique_hbrush _backgroundBrush;
    til::color _backgroundBrushColor;

    winrt::Microsoft::UI::Xaml::Controls::Border _dragBar{ nullptr };
    wil::unique_hwnd _dragBarWindow;

    winrt::Microsoft::UI::Xaml::ElementTheme _theme;

    bool _useMica{ false };
    double _titlebarOpacity{ 1.0 };

    bool _isMaximized;
    bool _trackingMouse{ false }; bool _tabRowMiddleCaptured{ false }; HWND _ncInputWindow{ nullptr }; WNDPROC _ncInputPrevProc{ nullptr }; HWND _ncInputFailed{ nullptr };
    bool _TabRowNonClientClick(const UINT message, const WPARAM wParam, const LPARAM lParam) noexcept; void _HookNcInputWindow() noexcept; void _UnhookNcInputWindow() noexcept; bool _TabRowOverTab(const LPARAM lParam) noexcept; [[nodiscard]] static LRESULT __stdcall _NcInputWndProc(HWND const window, UINT const message, WPARAM const wparam, LPARAM const lparam) noexcept; static void _NcInputTrace(const char* format, const HWND child, const unsigned long err) noexcept;
    // Full-bleed chrome: no title bar; the page's rects (DIPs) drag the window.
    bool _fullBleed{ false };
    std::vector<winrt::Windows::Foundation::Rect> _fullBleedDragRects;
    std::vector<winrt::Windows::Foundation::Rect> _fullBleedBandHoles; // The page's pills (DIPs): the top resize band goes around them.
    [[nodiscard]] static LRESULT __stdcall _StaticInputSinkWndProc(HWND const window, UINT const message, WPARAM const wparam, LPARAM const lparam) noexcept;
    [[nodiscard]] LRESULT _InputSinkMessageHandler(UINT const message, WPARAM const wparam, LPARAM const lparam) noexcept;
    void _OnSinkPointerMoved(const LPARAM lparam);
    void _ResizeDragBarWindow() noexcept;
    bool _ResizeFullBleedDragWindow() noexcept;
    void _AddTopResizeBand(std::vector<RECT>& rects, RECT& bounds) const noexcept;
    int _GetResizeHandleHeight() const noexcept;
    til::rect _GetDragAreaRect() const noexcept;
    int _GetTopBorderHeight() const noexcept;
    LRESULT _dragBarNcHitTest(const til::point pointer);
    int _FullBleedTopResizeHeight() const noexcept;
    [[nodiscard]] LRESULT _OnNcCalcSize(const WPARAM wParam, const LPARAM lParam) noexcept;
    [[nodiscard]] LRESULT _OnNcHitTest(POINT ptMouse) const noexcept;
    [[nodiscard]] LRESULT _OnPaint() noexcept;
    [[nodiscard]] LRESULT _OnSetCursor(WPARAM wParam, LPARAM lParam) const noexcept;
    void _OnMaximizeChange() noexcept;
    void _OnDragBarSizeChanged(winrt::Windows::Foundation::IInspectable sender, winrt::Microsoft::UI::Xaml::SizeChangedEventArgs eventArgs);

    void _SetIsBorderless(const bool borderlessEnabled) override;
    void _SetIsFullscreen(const bool fullscreenEnabled) override;
    bool _IsTitlebarVisible() const;

    void _UpdateFrameMargins() const noexcept;
    void _UpdateMaximizedState();
    void _UpdateIslandPosition(const UINT windowWidth, const UINT windowHeight);
    void _UpdateTitlebarVisibility();
    void _ApplyTitlebarVisibility();

    struct Revokers
    {
        winrt::Microsoft::UI::Xaml::Controls::Border::SizeChanged_revoker dragBarSizeChanged;
        winrt::Microsoft::UI::Xaml::Controls::Grid::SizeChanged_revoker rootGridSizeChanged;
        winrt::TerminalApp::TitlebarControl::Loaded_revoker titlebarLoaded;
    } _callbacks{};
};
