// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "ColorSchemes.h"
#include "ColorTableEntry.g.cpp"
#include "ColorSchemes.g.cpp"

using namespace winrt;
using namespace winrt::Windows::UI;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Navigation;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml::Media;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Foundation::Collections;
using namespace winrt::Microsoft::UI::Xaml::Controls;

namespace winrt
{
    namespace MUX = Microsoft::UI::Xaml;
    namespace WUX = Microsoft::UI::Xaml;
}

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    ColorSchemes::ColorSchemes()
    {
        InitializeComponent();

        Automation::AutomationProperties::SetName(AddNewButton(), RS_(L"ColorScheme_AddNewButton/Text"));
    }

    void ColorSchemes::OnNavigatedTo(const NavigationEventArgs& e)
    {
        const auto args = e.Parameter().as<Editor::NavigateToPageArgs>();
        _ViewModel = args.ViewModel().as<Editor::ColorSchemesPageViewModel>();
        _ViewModel.CurrentPage(ColorSchemesSubPage::Base);
        BringIntoViewWhenLoaded(args.ElementToFocus());

        _applyFilter();
        _vmChangedRevoker = _ViewModel.PropertyChanged(winrt::auto_revoke, [weakThis = get_weak()](auto&&, const winrt::Microsoft::UI::Xaml::Data::PropertyChangedEventArgs& e) {
            if (const auto self = weakThis.get(); self && e.PropertyName() == L"AllColorSchemes")
            {
                self->_applyFilter();
            }
        });

        _layoutUpdatedRevoker = LayoutUpdated(winrt::auto_revoke, [this](auto /*s*/, auto /*e*/) {
            // Only let this succeed once.
            _layoutUpdatedRevoker.revoke();

            ColorSchemeListView().Focus(FocusState::Programmatic);
        });

        TraceLoggingWrite(
            g_hTerminalSettingsEditorProvider,
            "NavigatedToPage",
            TraceLoggingDescription("Event emitted when the user navigates to a page in the settings UI"),
            TraceLoggingValue("colorSchemes", "PageId", "The identifier of the page that was navigated to"),
            TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
            TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));
    }

    void ColorSchemes::AddNew_Click(const IInspectable& /*sender*/, const RoutedEventArgs& /*e*/)
    {
        if (const auto newSchemeVM{ _ViewModel.RequestAddNew() })
        {
            ColorSchemeListView().SelectedItem(newSchemeVM);
            _ViewModel.RequestEditSelectedScheme();
        }
    }

    void ColorSchemes::_applyFilter()
    {
        auto filtered = winrt::single_threaded_observable_vector<Editor::ColorSchemeViewModel>();
        for (const auto& scheme : _ViewModel.AllColorSchemes())
        {
            if (_filter == 0 || (_filter == 1) == scheme.IsDark())
            {
                filtered.Append(scheme);
            }
        }
        ColorSchemeListView().ItemsSource(filtered);
        if (const auto current = _ViewModel.CurrentScheme())
        {
            uint32_t index;
            if (filtered.IndexOf(current, index))
            {
                ColorSchemeListView().SelectedIndex(static_cast<int32_t>(index));
            }
        }
    }

    void ColorSchemes::Filter_Click(const IInspectable& sender, const RoutedEventArgs& /*e*/)
    {
        _filter = sender == FilterDark() ? 1 : sender == FilterLight() ? 2 : 0;
        FilterAll().IsChecked(_filter == 0);
        FilterDark().IsChecked(_filter == 1);
        FilterLight().IsChecked(_filter == 2);
        _applyFilter();
    }

    void ColorSchemes::SchemeGallery_SelectionChanged(const IInspectable& /*sender*/, const SelectionChangedEventArgs& /*e*/)
    {
        if (const auto selected = ColorSchemeListView().SelectedItem().try_as<Editor::ColorSchemeViewModel>())
        {
            _ViewModel.CurrentScheme(selected);
        }
    }

    void ColorSchemes::ListView_PreviewKeyDown(const IInspectable& /*sender*/, const winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs& e)
    {
        if (e.OriginalKey() == winrt::Windows::System::VirtualKey::Enter)
        {
            // Treat this as if 'edit' was clicked
            _ViewModel.RequestEditSelectedScheme();
            e.Handled(true);
        }
    }
}
