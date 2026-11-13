/*++
Copyright (c) Microsoft Corporation
Licensed under the MIT license.

Module Name:
- SettingResetButton

Abstract:
- A small "reset value" button (eraser glyph) shown next to a profile setting's
  control. When the setting has a value set at the current inheritance layer, the
  button is enabled; clicking it clears that value so the setting reverts to its
  inherited value. The button drives all of its state generically through the
  IInheritableViewModel projected on the owning view model, keyed by SettingName.

  Because clearing the value disables the button, it also moves focus to a nearby
  control so keyboard users aren't dropped past the setting. See _FindFocusTarget.

--*/

#pragma once

#include "SettingResetButton.g.h"
#include "Utils.h"

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    struct SettingResetButton : SettingResetButtonT<SettingResetButton>
    {
    public:
        SettingResetButton();

        DEPENDENCY_PROPERTY(Editor::IInheritableViewModel, Target);
        DEPENDENCY_PROPERTY(hstring, SettingName);

    private:
        static void _InitializeProperties();
        static void _OnTargetChanged(const Microsoft::UI::Xaml::DependencyObject& d, const Microsoft::UI::Xaml::DependencyPropertyChangedEventArgs& e);
        static void _OnSettingNameChanged(const Microsoft::UI::Xaml::DependencyObject& d, const Microsoft::UI::Xaml::DependencyPropertyChangedEventArgs& e);

        void _ResubscribeToTarget();
        void _OnTargetPropertyChanged(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::Data::PropertyChangedEventArgs& args);
        void _Update();
        void _OnClick(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& args);
        hstring _GenerateOverrideMessage(const winrt::Windows::Foundation::IInspectable& settingOrigin);

        Microsoft::UI::Xaml::Controls::Control _FindFocusTarget();

        Microsoft::UI::Xaml::Data::INotifyPropertyChanged::PropertyChanged_revoker _targetPropertyChangedRevoker;
    };
}

namespace winrt::Microsoft::Terminal::Settings::Editor::factory_implementation
{
    BASIC_FACTORY(SettingResetButton);
}
