/*++
Copyright (c) Microsoft Corporation
Licensed under the MIT license.

Module Name:
- SettingsControlsHelpers

Abstract:
- Helper types backing the Windows Community Toolkit port of SettingsCard/SettingsExpander.
  Grouped into a single file so the port boundary is obvious.

Author(s):
- Carlos Zamora - June 2026

--*/

#pragma once

#include "ControlSizeTrigger.g.h"
#include "TopCornerRadiusFilterConverter.g.h"
#include "BottomCornerRadiusFilterConverter.g.h"
#include "StringDefaultTemplateSelector.g.h"
#include "StyleExtensions.g.h"
#include "Utils.h"

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    hstring BuildAccessibleName(const hstring& baseName, bool isExperimental);

    struct ControlSizeTrigger : ControlSizeTriggerT<ControlSizeTrigger>
    {
    public:
        ControlSizeTrigger();

        bool IsActive() const { return _isActive; }

        DEPENDENCY_PROPERTY(bool, CanTrigger);
        DEPENDENCY_PROPERTY(double, MinWidth);
        DEPENDENCY_PROPERTY(double, MaxWidth);
        DEPENDENCY_PROPERTY(double, MinHeight);
        DEPENDENCY_PROPERTY(double, MaxHeight);
        DEPENDENCY_PROPERTY(Microsoft::UI::Xaml::FrameworkElement, TargetElement);

    private:
        static void _InitializeProperties();
        static void _OnTriggerInputChanged(const Microsoft::UI::Xaml::DependencyObject& d, const Microsoft::UI::Xaml::DependencyPropertyChangedEventArgs& e);
        static void _OnTargetElementChanged(const Microsoft::UI::Xaml::DependencyObject& d, const Microsoft::UI::Xaml::DependencyPropertyChangedEventArgs& e);

        void _UpdateTargetElement(const Microsoft::UI::Xaml::FrameworkElement& oldValue, const Microsoft::UI::Xaml::FrameworkElement& newValue);
        void _UpdateTrigger();

        Microsoft::UI::Xaml::FrameworkElement::SizeChanged_revoker _sizeChangedRevoker;
        bool _isActive{ false };
    };

    struct TopCornerRadiusFilterConverter : TopCornerRadiusFilterConverterT<TopCornerRadiusFilterConverter>
    {
        TopCornerRadiusFilterConverter() = default;

        winrt::Windows::Foundation::IInspectable Convert(const winrt::Windows::Foundation::IInspectable& value, const winrt::Windows::UI::Xaml::Interop::TypeName& targetType, const winrt::Windows::Foundation::IInspectable& parameter, const hstring& language);
        winrt::Windows::Foundation::IInspectable ConvertBack(const winrt::Windows::Foundation::IInspectable& value, const winrt::Windows::UI::Xaml::Interop::TypeName& targetType, const winrt::Windows::Foundation::IInspectable& parameter, const hstring& language);
    };

    struct BottomCornerRadiusFilterConverter : BottomCornerRadiusFilterConverterT<BottomCornerRadiusFilterConverter>
    {
        BottomCornerRadiusFilterConverter() = default;

        winrt::Windows::Foundation::IInspectable Convert(const winrt::Windows::Foundation::IInspectable& value, const winrt::Windows::UI::Xaml::Interop::TypeName& targetType, const winrt::Windows::Foundation::IInspectable& parameter, const hstring& language);
        winrt::Windows::Foundation::IInspectable ConvertBack(const winrt::Windows::Foundation::IInspectable& value, const winrt::Windows::UI::Xaml::Interop::TypeName& targetType, const winrt::Windows::Foundation::IInspectable& parameter, const hstring& language);
    };

    struct StringDefaultTemplateSelector : StringDefaultTemplateSelectorT<StringDefaultTemplateSelector>
    {
        StringDefaultTemplateSelector() = default;

        Microsoft::UI::Xaml::DataTemplate SelectTemplateCore(const winrt::Windows::Foundation::IInspectable& item, const winrt::Microsoft::UI::Xaml::DependencyObject& container);
        Microsoft::UI::Xaml::DataTemplate SelectTemplateCore(const winrt::Windows::Foundation::IInspectable& item);

        WINRT_PROPERTY(winrt::Microsoft::UI::Xaml::DataTemplate, StringTemplate, nullptr);
    };

    struct StyleExtensions
    {
        StyleExtensions() = default;

        static void EnsureImplicitStylesMergedInto(const Microsoft::UI::Xaml::FrameworkElement& target);

    private:
        static Microsoft::UI::Xaml::ResourceDictionary _SharedImplicitStylesDictionary();

        static Microsoft::UI::Xaml::ResourceDictionary _sharedImplicitStylesDictionary;
    };
}

namespace winrt::Microsoft::Terminal::Settings::Editor::factory_implementation
{
    BASIC_FACTORY(ControlSizeTrigger);
    BASIC_FACTORY(TopCornerRadiusFilterConverter);
    BASIC_FACTORY(BottomCornerRadiusFilterConverter);
    BASIC_FACTORY(StringDefaultTemplateSelector);
    BASIC_FACTORY(StyleExtensions);
}
