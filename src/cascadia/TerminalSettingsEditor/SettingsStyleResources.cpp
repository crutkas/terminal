// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "SettingsStyleResources.h"
#include "SettingsStyleResources.g.cpp"

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    static std::atomic<Model::SettingsUiStyle> s_currentStyle{ Model::SettingsUiStyle::Default };

    SettingsStyleResources::SettingsStyleResources()
    {
        const auto source = s_currentStyle.load(std::memory_order_relaxed) == Model::SettingsUiStyle::GitHub ?
                                L"ms-appx:///Microsoft.Terminal.Settings.Editor/GitHubSettingsStyle.xaml" :
                                L"ms-appx:///Microsoft.Terminal.Settings.Editor/CommonResources.xaml";
        // Load it the way compiled XAML loads a library's dictionaries (Nested), not by
        // setting Source: x:Uid inside its templates (e.g. the NEW badge) only finds this
        // library's strings when the dictionary's base URI is Nested.
        const winrt::Windows::Foundation::Uri uri{ source };
        try
        {
            winrt::Microsoft::UI::Xaml::Application::LoadComponent(*this, uri, winrt::Microsoft::UI::Xaml::Controls::Primitives::ComponentResourceLocation::Nested);
        }
        catch (...)
        {
            LOG_CAUGHT_EXCEPTION();
            Source(uri);
        }
    }

    Model::SettingsUiStyle SettingsStyleResources::CurrentStyle() noexcept
    {
        return s_currentStyle.load(std::memory_order_relaxed);
    }

    void SettingsStyleResources::CurrentStyle(Model::SettingsUiStyle style) noexcept
    {
        s_currentStyle.store(style, std::memory_order_relaxed);
    }
}
