// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include "TitlebarControl.g.h"

namespace winrt::TerminalApp::implementation
{
    struct TitlebarControl : TitlebarControlT<TitlebarControl>
    {
        TitlebarControl(uint64_t handle);

        void HoverButton(CaptionButton button);
        void PressButton(CaptionButton button);
        safe_void_coroutine ClickButton(CaptionButton button);
        void ReleaseButtons();
        float CaptionButtonWidth();

        bool Focused();
        void Focused(bool focused);

        IInspectable Content();
        void Content(IInspectable content);

        void SetWindowVisualState(WindowVisualState visualState);
        void Root_SizeChanged(const IInspectable& sender, const Microsoft::UI::Xaml::SizeChangedEventArgs& e);
        void FullscreenChanged(const bool fullscreen);
        void SetCommandPaletteShortcut(const winrt::hstring& keyChord);
        void SetSidebarToggleState(const bool visible, const bool open, const winrt::hstring& keyChord, const double sidebarWidth);
        winrt::Windows::Foundation::Rect SidebarDragArea();

        void Minimize_Click(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& e);
        void Maximize_Click(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& e);
        void Close_Click(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::RoutedEventArgs& e);
        void DragBar_DoubleTapped(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs& e);

    private:
        void _OnMaximizeOrRestore(byte flag);
        HWND _window{ nullptr }; // non-owning handle; should not be freed in the dtor.
        bool _iconOnlySearch{ false };
        void _backgroundChanged(winrt::Microsoft::UI::Xaml::Media::Brush brush);
        winrt::Windows::Foundation::IInspectable _CommandSearchToolTip(bool hasKey);
        struct DecodedIcon
        {
            std::vector<uint8_t> pixels;
            UINT width = 0;
            UINT height = 0;
        };
        safe_void_coroutine _LoadAppIcon();
        static DecodedIcon _DecodeIcon(const std::wstring& path);
        void _ApplySearchLayout(bool compact, bool iconOnly);
        void _SetCompactSearch(bool compact);
        void _UpdateCommandSearchHint();
        winrt::hstring _commandPaletteShortcut;
        bool _compactSearch{ false };
        bool _sidebarOpen{ false };
    };
}

namespace winrt::TerminalApp::factory_implementation
{
    BASIC_FACTORY(TitlebarControl);
}
