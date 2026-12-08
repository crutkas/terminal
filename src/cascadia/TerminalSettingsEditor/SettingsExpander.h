/*++
Copyright (c) Microsoft Corporation
Licensed under the MIT license.

Module Name:
- SettingsExpander

Abstract:
- A collapsable container for grouping multiple SettingsCards. Based
  on the Windows Community Toolkit's SettingsExpander.

Author(s):
- Carlos Zamora - May 2026 (port from CommunityToolkit.WinUI.Controls.SettingsExpander)

--*/

#pragma once

#include "SettingsExpander.g.h"
#include "SettingsExpanderItemStyleSelector.g.h"
#include "Utils.h"

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    struct SettingsExpander : SettingsExpanderT<SettingsExpander>
    {
    public:
        SettingsExpander();

        void OnApplyTemplate();

        Microsoft::UI::Xaml::Automation::Peers::AutomationPeer OnCreateAutomationPeer();

        til::typed_event<Editor::SettingsExpander, winrt::Windows::Foundation::IInspectable> Expanded;
        til::typed_event<Editor::SettingsExpander, winrt::Windows::Foundation::IInspectable> Collapsed;

        DEPENDENCY_PROPERTY(winrt::Windows::Foundation::IInspectable, Header);
        DEPENDENCY_PROPERTY(winrt::Windows::Foundation::IInspectable, Description);
        DEPENDENCY_PROPERTY(Microsoft::UI::Xaml::Controls::IconElement, HeaderIcon);
        DEPENDENCY_PROPERTY(winrt::Windows::Foundation::IInspectable, Content);
        DEPENDENCY_PROPERTY(bool, IsExpanded);
        DEPENDENCY_PROPERTY(bool, IsExperimental);
        DEPENDENCY_PROPERTY(hstring, Note);
        DEPENDENCY_PROPERTY(Microsoft::UI::Xaml::UIElement, ItemsHeader);
        DEPENDENCY_PROPERTY(Microsoft::UI::Xaml::UIElement, ItemsFooter);
        DEPENDENCY_PROPERTY(winrt::Windows::Foundation::Collections::IVector<winrt::Windows::Foundation::IInspectable>, Items);
        DEPENDENCY_PROPERTY(winrt::Windows::Foundation::IInspectable, ItemsSource);
        DEPENDENCY_PROPERTY(winrt::Windows::Foundation::IInspectable, ItemTemplate);
        DEPENDENCY_PROPERTY(Microsoft::UI::Xaml::Controls::StyleSelector, ItemContainerStyleSelector);

    private:
        static void _InitializeProperties();
        static void _OnIsExpandedChanged(const Microsoft::UI::Xaml::DependencyObject& d, const Microsoft::UI::Xaml::DependencyPropertyChangedEventArgs& e);
        static void _OnDescriptionChanged(const Microsoft::UI::Xaml::DependencyObject& d, const Microsoft::UI::Xaml::DependencyPropertyChangedEventArgs& e);
        static void _OnItemsConnectedPropertyChanged(const Microsoft::UI::Xaml::DependencyObject& d, const Microsoft::UI::Xaml::DependencyPropertyChangedEventArgs& e);

        void _SetAccessibleName();
        void _UpdateFullDescription();
        void _UpdateItemsSource();
        void _SubscribeToItemsVectorChanged();
        void _ApplyItemContainerStyles();
        static void _SkipInitialStateAnimations(const Microsoft::UI::Xaml::Controls::Control& control);

        Microsoft::UI::Xaml::Controls::ItemsControl _itemsHost{ nullptr };
        Microsoft::UI::Xaml::FrameworkElement::Loaded_revoker _expanderLoadedRevoker;
        winrt::Windows::Foundation::Collections::IObservableVector<winrt::Windows::Foundation::IInspectable>::VectorChanged_revoker _itemsVectorChangedRevoker;
    };

    // AutomationPeer for SettingsExpander. Reports class name and falls back to
    // Header text for the name when AutomationProperties.Name is unset.
    struct SettingsExpanderAutomationPeer : Microsoft::UI::Xaml::Automation::Peers::FrameworkElementAutomationPeerT<SettingsExpanderAutomationPeer>
    {
    public:
        SettingsExpanderAutomationPeer(const Editor::SettingsExpander& owner);

        Microsoft::UI::Xaml::Automation::Peers::AutomationControlType GetAutomationControlTypeCore() const;
        hstring GetClassNameCore() const;
        hstring GetNameCore() const;
    };

    // StyleSelector used by SettingsExpander to choose between a clickable vs.
    // non-clickable SettingsCard container style for items in its ItemsControl.
    // Ported from the Windows Community Toolkit's SettingsExpanderItemStyleSelector.
    struct SettingsExpanderItemStyleSelector : SettingsExpanderItemStyleSelectorT<SettingsExpanderItemStyleSelector>
    {
        SettingsExpanderItemStyleSelector() = default;

        Microsoft::UI::Xaml::Style SelectStyleCore(const winrt::Windows::Foundation::IInspectable& item, const Microsoft::UI::Xaml::DependencyObject& container);

        WINRT_PROPERTY(Microsoft::UI::Xaml::Style, DefaultStyle, nullptr);
        WINRT_PROPERTY(Microsoft::UI::Xaml::Style, ClickableStyle, nullptr);
    };
}

namespace winrt::Microsoft::Terminal::Settings::Editor::factory_implementation
{
    BASIC_FACTORY(SettingsExpander);
    BASIC_FACTORY(SettingsExpanderItemStyleSelector);
}
