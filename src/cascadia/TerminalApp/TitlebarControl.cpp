// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.
//
// Implementation of the TitlebarControl class
//

#include "pch.h"

#include "TitlebarControl.h"
#include "../../types/inc/ColorFix.hpp"

#include <wincodec.h>
#include <robuffer.h>
#include <winrt/Windows.Storage.Streams.h>
#include <wil/win32_helpers.h>

#include "TitlebarControl.g.cpp"

using namespace winrt::Microsoft::UI::Xaml;

namespace winrt::TerminalApp::implementation
{
    TitlebarControl::TitlebarControl(uint64_t handle) :
        _window{ reinterpret_cast<HWND>(handle) }
    {
        InitializeComponent();
        _LoadAppIcon();

        // Register our event handlers on the MMC buttons.
        MinMaxCloseControl().MinimizeClick({ this, &TitlebarControl::Minimize_Click });
        MinMaxCloseControl().MaximizeClick({ this, &TitlebarControl::Maximize_Click });
        MinMaxCloseControl().CloseClick({ this, &TitlebarControl::Close_Click });

        // Listen for changes to the Background. If the Background changes,
        // we'll want to manually adjust the RequestedTheme of our caption
        // buttons, so the foreground stands out against whatever BG color was
        // selected for us.
        //
        // This is how you register a PropertyChanged event for the Background
        // property of a Grid. The Background property is defined in the base
        // class Panel.
        const auto bgProperty{ winrt::Microsoft::UI::Xaml::Controls::Panel::BackgroundProperty() };
        RegisterPropertyChangedCallback(bgProperty, [weakThis = get_weak(), bgProperty](auto& /*sender*/, auto& e) {
            if (auto self{ weakThis.get() })
            {
                if (e == bgProperty)
                {
                    self->_backgroundChanged(self->Background());
                }
            }
        });
    }

    // The app icon's XAML BitmapImage is decoded asynchronously, so the icon used
    // to pop in a frame after the window appeared. Decode the (tiny) packaged PNG
    // into a WriteableBitmap that is in the window's first frame instead. The WIC
    // work (~6 ms, mostly loading the codec) runs on a background thread while the
    // UI thread builds the rest of the window; only the bitmap is made on the UI thread.
    // High contrast keeps the XAML source, whose resource lookup picks the
    // contrast-specific asset; any failure also leaves it in place.
    safe_void_coroutine TitlebarControl::_LoadAppIcon()
    {
        HIGHCONTRASTW hc{ sizeof(hc) };
        if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) && WI_IsFlagSet(hc.dwFlags, HCF_HIGHCONTRASTON))
        {
            co_return;
        }

        // The icon is 16x16 DIPs; use the packaged target-size asset for its pixel size.
        const auto dpi = _window ? GetDpiForWindow(_window) : USER_DEFAULT_SCREEN_DPI;
        const auto pixels = MulDiv(16, dpi ? dpi : USER_DEFAULT_SCREEN_DPI, USER_DEFAULT_SCREEN_DPI);
        static constexpr int targetSizes[]{ 16, 20, 24, 30, 32, 36, 40, 48, 60, 64, 72, 80, 96, 256 };
        auto size = 256;
        for (const auto s : targetSizes)
        {
            if (s >= pixels)
            {
                size = s;
                break;
            }
        }
        auto path = wil::GetModuleFileNameW<std::wstring>(nullptr);
        path.resize(path.find_last_of(L'\\') + 1);
        path += fmt::format(FMT_COMPILE(L"Images\\Square44x44Logo.targetsize-{}.png"), size);

        const auto weak = get_weak();
        const auto dispatcher = DispatcherQueue();
        co_await winrt::resume_background();

        DecodedIcon icon;
        try
        {
            icon = _DecodeIcon(path);
        }
        catch (...)
        {
            LOG_CAUGHT_EXCEPTION();
        }
        if (icon.pixels.empty())
        {
            co_return;
        }

        co_await wil::resume_foreground(dispatcher);
        const auto self = weak.get();
        if (!self)
        {
            co_return;
        }

        try
        {
            Microsoft::UI::Xaml::Media::Imaging::WriteableBitmap bitmap{ gsl::narrow<int32_t>(icon.width), gsl::narrow<int32_t>(icon.height) };
            const auto buffer = bitmap.PixelBuffer();
            uint8_t* data = nullptr;
            THROW_IF_FAILED(buffer.as<::Windows::Storage::Streams::IBufferByteAccess>()->Buffer(&data));
            memcpy(data, icon.pixels.data(), icon.pixels.size());
            bitmap.Invalidate();
            self->AppIcon().Source(bitmap);
        }
        CATCH_LOG();
    }

    // Runs on a background thread: WIC is free-threaded, so the thread just joins the MTA for the duration.
    TitlebarControl::DecodedIcon TitlebarControl::_DecodeIcon(const std::wstring& path)
    {
        const auto coInit = wil::CoInitializeEx(COINIT_MULTITHREADED);
        const auto factory = wil::CoCreateInstance<IWICImagingFactory>(CLSID_WICImagingFactory);
        wil::com_ptr<IWICBitmapDecoder> decoder;
        THROW_IF_FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, decoder.addressof()));
        wil::com_ptr<IWICBitmapFrameDecode> frame;
        THROW_IF_FAILED(decoder->GetFrame(0, frame.addressof()));
        wil::com_ptr<IWICFormatConverter> converter;
        THROW_IF_FAILED(factory->CreateFormatConverter(converter.addressof()));
        THROW_IF_FAILED(converter->Initialize(frame.get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom));
        DecodedIcon icon;
        THROW_IF_FAILED(converter->GetSize(&icon.width, &icon.height));
        icon.pixels.resize(size_t{ icon.width } * icon.height * 4);
        THROW_IF_FAILED(converter->CopyPixels(nullptr, icon.width * 4, gsl::narrow<UINT>(icon.pixels.size()), icon.pixels.data()));
        return icon;
    }

    float TitlebarControl::CaptionButtonWidth()
    {
        // Divide by three, since we know there are only three buttons. When
        // Windows 12 comes along and adds another, we can update this /s
        const auto minMaxCloseWidth = MinMaxCloseControl().ActualWidth();
        return static_cast<float>(minMaxCloseWidth) / 3.0f;
    }

    bool TitlebarControl::Focused()
    {
        return MinMaxCloseControl().Focused();
    }

    void TitlebarControl::Focused(bool focused)
    {
        MinMaxCloseControl().Focused(focused);
    }

    IInspectable TitlebarControl::Content()
    {
        return ContentRoot().Content();
    }

    void TitlebarControl::Content(IInspectable content)
    {
        ContentRoot().Content(content);
    }

    void TitlebarControl::Root_SizeChanged(const IInspectable& /*sender*/,
                                           const Microsoft::UI::Xaml::SizeChangedEventArgs& /*e*/)
    {
        const auto windowWidth = ActualWidth();

        // Below ~1200 DIPs, the full-width command search starves the tabs (titles clip to "Setting"):
        // drop the shortcut chip and narrow it. Below 800 it's just the icon, so a tab still fits (#41).
        const auto compactSearch = windowWidth < 1200;
        const auto searchWidth = windowWidth < 800 ? 30.0 : compactSearch ? 168.0 : 248.0;
        if (CommandSearchButton().Width() != searchWidth)
        {
            CommandSearchButton().Width(searchWidth);
            _ApplySearchLayout(compactSearch, searchWidth < 100);
        }

        const auto minMaxCloseWidth = MinMaxCloseControl().ActualWidth();
        const auto dragBarMinWidth = DragBar().MinWidth();
        const auto toggle = SidebarToggleButton();
        const auto icon = AppIcon();
        const auto chromeWidth = (icon.Visibility() == Visibility::Visible ? icon.ActualWidth() + icon.Margin().Left + icon.Margin().Right : 0.0) +
                                 (toggle.Visibility() == Visibility::Visible ? toggle.Width() + toggle.Margin().Left : 0.0) +
                                 (CommandSearchButton().Visibility() == Visibility::Visible ? searchWidth + CommandSearchButton().Margin().Right : 0.0);
        const auto maxWidth = windowWidth - minMaxCloseWidth - dragBarMinWidth - chromeWidth;
        // Only set our MaxWidth if it's greater than 0. Setting it to a
        // negative value will cause a crash.
        if (maxWidth >= 0)
        {
            ContentRoot().MaxWidth(maxWidth);
        }
    }

    void TitlebarControl::FullscreenChanged(const bool fullscreen)
    {
        MinMaxCloseControl().Visibility(fullscreen ? Visibility::Collapsed : Visibility::Visible);
    }

    void TitlebarControl::_OnMaximizeOrRestore(byte flag)
    {
        POINT point1 = {};
        ::GetCursorPos(&point1);
        const auto lParam = MAKELPARAM(point1.x, point1.y);
        WINDOWPLACEMENT placement = { sizeof(placement) };
        ::GetWindowPlacement(_window, &placement);
        if (placement.showCmd == SW_SHOWNORMAL)
        {
            ::PostMessage(_window, WM_SYSCOMMAND, SC_MAXIMIZE | flag, lParam);
        }
        else if (placement.showCmd == SW_SHOWMAXIMIZED)
        {
            ::PostMessage(_window, WM_SYSCOMMAND, SC_RESTORE | flag, lParam);
        }
    }

    void TitlebarControl::Maximize_Click(const winrt::Windows::Foundation::IInspectable& /*sender*/, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& /*e*/)
    {
        _OnMaximizeOrRestore(HTMAXBUTTON);
    }

    void TitlebarControl::DragBar_DoubleTapped(const winrt::Windows::Foundation::IInspectable& /*sender*/, const winrt::Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs& /*e*/)
    {
        _OnMaximizeOrRestore(HTCAPTION);
    }

    void TitlebarControl::Minimize_Click(const winrt::Windows::Foundation::IInspectable& /*sender*/, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& /*e*/)
    {
        if (_window)
        {
            ::PostMessage(_window, WM_SYSCOMMAND, SC_MINIMIZE | HTMINBUTTON, 0);
        }
    }

    void TitlebarControl::Close_Click(const winrt::Windows::Foundation::IInspectable& /*sender*/, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& /*e*/)
    {
        ::PostMessage(_window, WM_SYSCOMMAND, SC_CLOSE, 0);
    }

    void TitlebarControl::SetWindowVisualState(WindowVisualState visualState)
    {
        MinMaxCloseControl().SetWindowVisualState(visualState);
    }

    // GH#9443: HoverButton, PressButton, ClickButton and ReleaseButtons are all
    // used to manually interact with the buttons, in the same way that XAML
    // would normally send events.

    void TitlebarControl::HoverButton(CaptionButton button)
    {
        MinMaxCloseControl().HoverButton(button);
    }
    void TitlebarControl::PressButton(CaptionButton button)
    {
        MinMaxCloseControl().PressButton(button);
    }
    safe_void_coroutine TitlebarControl::ClickButton(CaptionButton button)
    {
        // GH#8587: Handle this on the _next_ pass of the UI thread. If we
        // handle this immediately, then we'll accidentally leave the button in
        // the "Hovered" state when we minimize. This will leave the button
        // visibly hovered in the taskbar preview for our window.
        auto weakThis{ get_weak() };
        co_await wil::resume_foreground(MinMaxCloseControl().DispatcherQueue());
        if (auto self{ weakThis.get() })
        {
            // Just handle this in the same way we would if the button were
            // clicked normally.
            switch (button)
            {
            case CaptionButton::Minimize:
                Minimize_Click(nullptr, nullptr);
                break;
            case CaptionButton::Maximize:
                Maximize_Click(nullptr, nullptr);
                break;
            case CaptionButton::Close:
                Close_Click(nullptr, nullptr);
                break;
            }
        }
    }
    void TitlebarControl::ReleaseButtons()
    {
        MinMaxCloseControl().ReleaseButtons();
    }

    void TitlebarControl::_backgroundChanged(winrt::Microsoft::UI::Xaml::Media::Brush brush)
    {
        // Loosely cribbed from TerminalPage::_SetNewTabButtonColor
        til::color c;
        if (auto acrylic = brush.try_as<winrt::Microsoft::UI::Xaml::Media::AcrylicBrush>())
        {
            c = acrylic.TintColor();
        }
        else if (auto solidColor = brush.try_as<winrt::Microsoft::UI::Xaml::Media::SolidColorBrush>())
        {
            c = solidColor.Color();
        }
        else
        {
            return;
        }

        // A transparent titlebar (Mica/default themes) shows the window's own
        // theme through it, so follow that instead of judging transparent black.
        if (c.a != 0xff)
        {
            MinMaxCloseControl().RequestedTheme(winrt::Microsoft::UI::Xaml::ElementTheme::Default);
            return;
        }

        constexpr auto lightnessThreshold = 0.6f;
        const auto isBrightColor = ColorFix::GetLightness(c) >= lightnessThreshold;
        MinMaxCloseControl().RequestedTheme(isBrightColor ? winrt::Microsoft::UI::Xaml::ElementTheme::Light :
                                                            winrt::Microsoft::UI::Xaml::ElementTheme::Dark);
    }

    // The command search shows the command palette's actual key binding: on the chip when there's room,
    // otherwise as the tooltip, never both, and nowhere when the palette has no binding.
    void TitlebarControl::SetCommandPaletteShortcut(const winrt::hstring& keyChord)
    {
        _commandPaletteShortcut = keyChord;
        _UpdateCommandSearchHint();
    }

    void TitlebarControl::_SetCompactSearch(const bool compact)
    {
        _compactSearch = compact;
        _UpdateCommandSearchHint();
    }

    void TitlebarControl::_UpdateCommandSearchHint()
    {
        const auto hasKey = !_commandPaletteShortcut.empty();
        CommandSearchShortcutText().Text(_commandPaletteShortcut);
        CommandSearchShortcut().Visibility(hasKey && !_compactSearch ? Visibility::Visible : Visibility::Collapsed);
        Controls::ToolTipService::SetToolTip(CommandSearchButton(), _CommandSearchToolTip(hasKey));
        Automation::AutomationProperties::SetAcceleratorKey(CommandSearchButton(), _commandPaletteShortcut);
    }

    // The sidebar toggle mirrors the vertical tabs pane: hidden without vertical
    // tabs, checked while the pane is open. Its divider animates between the two
    // states unless the system has animations turned off.
    void TitlebarControl::SetSidebarToggleState(const bool visible, const bool open, const winrt::hstring& keyChord, const double sidebarWidth)
    {
        const auto toggle = SidebarToggleButton();
        const auto wasVisible = toggle.Visibility() == Visibility::Visible;
        if (wasVisible != visible)
        {
            toggle.Visibility(visible ? Visibility::Visible : Visibility::Collapsed);
            // With vertical tabs the toggle takes the app icon's place at the window's left edge.
            AppIcon().Visibility(visible ? Visibility::Collapsed : Visibility::Visible);
        }

        // Over an open sidebar the title bar reads as the sidebar's top: the tab
        // row's buttons (workspaces, new tab) line up with its right edge, and its
        // divider runs up to the top of the window. Over the collapsed rail they
        // sit next to the toggle.
        const auto toggleRight = toggle.Margin().Left + toggle.Width();
        const auto overSidebar = visible && open && sidebarWidth > toggleRight;
        const auto content = ContentRoot();
        if (overSidebar)
        {
            // The same 4 px inset as the tab list's items.
            content.MinWidth(sidebarWidth - 4 - toggleRight);
            content.HorizontalContentAlignment(HorizontalAlignment::Right);
            SidebarDivider().Margin({ sidebarWidth - 1, 0, 0, 0 });
        }
        else
        {
            content.ClearValue(FrameworkElement::MinWidthProperty());
            content.ClearValue(Controls::ContentPresenter::HorizontalContentAlignmentProperty());
        }
        SidebarDivider().Visibility(overSidebar ? Visibility::Visible : Visibility::Collapsed);
        Root_SizeChanged(nullptr, nullptr);

        toggle.IsChecked(open);
        const auto animate = wasVisible && visible && open != _sidebarOpen && winrt::Windows::UI::ViewManagement::UISettings{}.AnimationsEnabled();
        _sidebarOpen = open;
        // The template isn't applied while the toggle is collapsed; apply it so the state sticks.
        toggle.ApplyTemplate();
        VisualStateManager::GoToState(toggle, open ? L"SidebarOpen" : L"SidebarClosed", animate);

        const auto name = Automation::AutomationProperties::GetName(toggle);
        Controls::ToolTipService::SetToolTip(toggle, winrt::box_value(keyChord.empty() ? name : name + L" (" + keyChord + L")"));
        Automation::AutomationProperties::SetAcceleratorKey(toggle, keyChord);
    }

    // While the open sidebar pushes the tab row's buttons to its right edge, the
    // space between them and the toggle is plain title bar, so the window's drag
    // area (NonClientIslandWindow) covers it too.
    winrt::Windows::Foundation::Rect TitlebarControl::SidebarDragArea()
    {
        const auto toggle = SidebarToggleButton();
        const auto content = ContentRoot().Content().try_as<FrameworkElement>();
        if (SidebarDivider().Visibility() != Visibility::Visible || !content || toggle.ActualWidth() <= 0)
        {
            return {};
        }
        const auto left = toggle.TransformToVisual(*this).TransformPoint({ static_cast<float>(toggle.ActualWidth()), 0.0f }).X;
        const auto right = content.TransformToVisual(*this).TransformPoint({ 0.0f, 0.0f }).X;
        if (right - left < 1.0f)
        {
            return {};
        }
        return { left, 0.0f, right - left, static_cast<float>(ActualHeight()) };
    }

    // The command search's narrowest size (#41): just the icon, centered in a square button.
    void TitlebarControl::_ApplySearchLayout(const bool compact, const bool iconOnly)
    {
        _iconOnlySearch = iconOnly;
        CommandSearchLabel().Visibility(iconOnly ? Visibility::Collapsed : Visibility::Visible);
        CommandSearchContent().ColumnSpacing(iconOnly ? 0.0 : 8.0);
        const auto button = CommandSearchButton();
        button.Padding(iconOnly ? Thickness{ 0, 0, 0, 0 } : Thickness{ 10, 0, 5, 0 });
        button.HorizontalContentAlignment(iconOnly ? HorizontalAlignment::Center : HorizontalAlignment::Stretch);
        _SetCompactSearch(compact);
    }

    // The key binding goes in the tooltip when the chip doesn't fit; with just the icon, the tooltip names the button too.
    winrt::Windows::Foundation::IInspectable TitlebarControl::_CommandSearchToolTip(const bool hasKey)
    {
        if (_iconOnlySearch)
        {
            const auto name = Automation::AutomationProperties::GetName(CommandSearchButton());
            return winrt::box_value(hasKey ? name + L" (" + _commandPaletteShortcut + L")" : name);
        }
        return hasKey && _compactSearch ? winrt::box_value(_commandPaletteShortcut) : winrt::Windows::Foundation::IInspectable{ nullptr };
    }
}
