/*++
Copyright (c) Microsoft Corporation
Licensed under the MIT license.

Module Name:
- SettingsCard

Abstract:
- A base control for building consistent settings experiences. Based
  on the Windows Community Toolkit's SettingsCard.

Author(s):
- Carlos Zamora - 2026 May

--*/

#pragma once

#include "SettingsCard.g.h"
#include "Utils.h"

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    struct SettingsCard : SettingsCardT<SettingsCard>
    {
    public:
        SettingsCard();

        void OnApplyTemplate();
        void OnPointerEntered(const Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e);
        void OnPointerExited(const Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e);
        void OnPointerPressed(const Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e);
        void OnPointerReleased(const Microsoft::UI::Xaml::Input::PointerRoutedEventArgs& e);
        void OnKeyDown(const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e);
        void OnKeyUp(const Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e);

        // Automation peer override.
        Microsoft::UI::Xaml::Automation::Peers::AutomationPeer OnCreateAutomationPeer();

        DEPENDENCY_PROPERTY(winrt::Windows::Foundation::IInspectable, Header);
        DEPENDENCY_PROPERTY(winrt::Windows::Foundation::IInspectable, Description);
        DEPENDENCY_PROPERTY(Microsoft::UI::Xaml::Controls::IconElement, HeaderIcon);
        DEPENDENCY_PROPERTY(winrt::Windows::Foundation::IInspectable, ActionIcon);
        DEPENDENCY_PROPERTY(hstring, ActionIconToolTip);
        DEPENDENCY_PROPERTY(bool, IsClickEnabled);
        DEPENDENCY_PROPERTY(bool, IsActionIconVisible);
        DEPENDENCY_PROPERTY(bool, IsExperimental);
        DEPENDENCY_PROPERTY(hstring, Note);
        DEPENDENCY_PROPERTY(Editor::SettingsCardContentAlignment, ContentAlignment);

    private:
        static void _InitializeProperties();
        static void _OnHeaderChanged(const Microsoft::UI::Xaml::DependencyObject& d, const Microsoft::UI::Xaml::DependencyPropertyChangedEventArgs& e);
        static void _OnDescriptionChanged(const Microsoft::UI::Xaml::DependencyObject& d, const Microsoft::UI::Xaml::DependencyPropertyChangedEventArgs& e);
        static void _OnNoteChanged(const Microsoft::UI::Xaml::DependencyObject& d, const Microsoft::UI::Xaml::DependencyPropertyChangedEventArgs& e);
        static void _OnHeaderIconChanged(const Microsoft::UI::Xaml::DependencyObject& d, const Microsoft::UI::Xaml::DependencyPropertyChangedEventArgs& e);
        static void _OnIsClickEnabledChanged(const Microsoft::UI::Xaml::DependencyObject& d, const Microsoft::UI::Xaml::DependencyPropertyChangedEventArgs& e);
        static void _OnIsActionIconVisibleChanged(const Microsoft::UI::Xaml::DependencyObject& d, const Microsoft::UI::Xaml::DependencyPropertyChangedEventArgs& e);
        static void _OnContentAlignmentChanged(const Microsoft::UI::Xaml::DependencyObject& d, const Microsoft::UI::Xaml::DependencyPropertyChangedEventArgs& e);

        void _EnableButtonInteraction();
        void _DisableButtonInteraction();
        void _GoToCommonState(const std::wstring_view& state, bool useTransitions);
        void _UpdateActionIconVisibility();
        void _EnsureDefaultActionIcon();
        void _UpdateHeaderVisibility();
        void _UpdateDescriptionVisibility();
        void _UpdateNoteVisibility();
        void _UpdateFullDescription();
        void _UpdateHeaderIconVisibility();
        void _UpdateExperimentalBadgeVisibility();
        void _UpdateContentVisibility();
        void _UpdateContentAlignmentState();
        void _CheckInitialVisualState();
        void _CheckHeaderIconState();
        void _CheckVerticalSpacingState(const Microsoft::UI::Xaml::VisualState& state);
        void _SetAccessibleContentName();
        Microsoft::UI::Xaml::FrameworkElement _GetFocusedElement();

        bool _interactionEnabled{ false };
        Microsoft::UI::Xaml::Controls::Control::IsEnabledChanged_revoker _isEnabledChangedRevoker;
        Microsoft::UI::Xaml::UIElement::PointerEntered_revoker _pointerEnteredRevoker;
        Microsoft::UI::Xaml::UIElement::PointerExited_revoker _pointerExitedRevoker;
        Microsoft::UI::Xaml::UIElement::PointerCaptureLost_revoker _pointerCaptureLostRevoker;
        Microsoft::UI::Xaml::UIElement::PointerCanceled_revoker _pointerCanceledRevoker;
        Microsoft::UI::Xaml::VisualStateGroup::CurrentStateChanged_revoker _contentAlignmentStatesChangedRevoker;
        int64_t _contentChangedToken{ 0 };
    };

    // AutomationPeer for SettingsCard. Mirrors the Community Toolkit's
    // SettingsCardAutomationPeer: only exposes Invoke + Button control type when
    // the card has IsClickEnabled=true; otherwise reports as a Group. We have to use
    // ButtonAutomationPeer to support Invoke.
    struct SettingsCardAutomationPeer : Microsoft::UI::Xaml::Automation::Peers::ButtonAutomationPeerT<SettingsCardAutomationPeer>
    {
    public:
        SettingsCardAutomationPeer(const Editor::SettingsCard& owner);

        Microsoft::UI::Xaml::Automation::Peers::AutomationControlType GetAutomationControlTypeCore() const;
        hstring GetClassNameCore() const;
        hstring GetNameCore() const;
        winrt::Windows::Foundation::IInspectable GetPatternCore(Microsoft::UI::Xaml::Automation::Peers::PatternInterface patternInterface) const;
    };
}

namespace winrt::Microsoft::Terminal::Settings::Editor::factory_implementation
{
    BASIC_FACTORY(SettingsCard);
}
