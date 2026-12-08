// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include "SettingsStyleResources.g.h"

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    struct SettingsStyleResources : SettingsStyleResourcesT<SettingsStyleResources>
    {
        SettingsStyleResources();

        // Process-wide, because every Settings tab shows the same settings.json.
        // MainPage sets it before it creates any page.
        static Model::SettingsUiStyle CurrentStyle() noexcept;
        static void CurrentStyle(Model::SettingsUiStyle style) noexcept;
        static bool IsGitHub() noexcept { return CurrentStyle() == Model::SettingsUiStyle::GitHub; }
    };
}

namespace winrt::Microsoft::Terminal::Settings::Editor::factory_implementation
{
    BASIC_FACTORY(SettingsStyleResources);
}
