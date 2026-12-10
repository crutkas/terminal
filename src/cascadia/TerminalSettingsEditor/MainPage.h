// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include "MainPage.g.h"
#include "Breadcrumb.g.h"
#include "NavigateToPageArgs.g.h"
#include "Utils.h"
#include "SearchIndex.h"

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    struct Breadcrumb : BreadcrumbT<Breadcrumb>
    {
        Breadcrumb(IInspectable tag, winrt::hstring label, BreadcrumbSubPage subPage) :
            _Tag{ tag },
            _Label{ label },
            _SubPage{ subPage } {}

        hstring ToString() { return _Label; }

        WINRT_PROPERTY(IInspectable, Tag);
        WINRT_PROPERTY(winrt::hstring, Label);
        WINRT_PROPERTY(BreadcrumbSubPage, SubPage);
    };

    struct NavigateToPageArgs : NavigateToPageArgsT<NavigateToPageArgs>
    {
    public:
        NavigateToPageArgs(winrt::Windows::Foundation::IInspectable viewModel, Editor::IHostedInWindow windowRoot, const hstring& elementToFocus = {}) :
            _ViewModel(viewModel),
            _WeakWindowRoot(windowRoot),
            _ElementToFocus(elementToFocus) {}

        Editor::IHostedInWindow WindowRoot() const noexcept { return _WeakWindowRoot.get(); }
        winrt::Windows::Foundation::IInspectable ViewModel() const noexcept { return _ViewModel; }
        hstring ElementToFocus() const noexcept { return _ElementToFocus; }

    private:
        winrt::weak_ref<Editor::IHostedInWindow> _WeakWindowRoot;
        winrt::Windows::Foundation::IInspectable _ViewModel{ nullptr };
        hstring _ElementToFocus{};
    };

    struct MainPage : MainPageT<MainPage>
    {
        MainPage() = delete;
        MainPage(const Model::CascadiaSettings& settings, const Model::WindowSettings& windowSettings);

        void UpdateSettings(const Model::CascadiaSettings& settings, const Model::WindowSettings& windowSettings);

        safe_void_coroutine SettingsSearchBox_TextChanged(const Microsoft::UI::Xaml::Controls::AutoSuggestBox& sender, const Microsoft::UI::Xaml::Controls::AutoSuggestBoxTextChangedEventArgs& args);
        void SettingsSearchBox_QuerySubmitted(const Microsoft::UI::Xaml::Controls::AutoSuggestBox& sender, const Microsoft::UI::Xaml::Controls::AutoSuggestBoxQuerySubmittedEventArgs& args);
        void SettingsSearchBox_SuggestionChosen(const Microsoft::UI::Xaml::Controls::AutoSuggestBox& sender, const Microsoft::UI::Xaml::Controls::AutoSuggestBoxSuggestionChosenEventArgs& args);

        void Page_GettingFocus(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::Input::GettingFocusEventArgs& args);
        void SettingsNav_Loaded(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& args);
        void SettingsNav_ItemInvoked(const Microsoft::UI::Xaml::Controls::NavigationView& sender, const Microsoft::UI::Xaml::Controls::NavigationViewItemInvokedEventArgs& args);
        void SettingsNav_PaneOpened(const Microsoft::UI::Xaml::Controls::NavigationView& sender, const winrt::Windows::Foundation::IInspectable& args);
        void SettingsNav_PaneClosed(const Microsoft::UI::Xaml::Controls::NavigationView& sender, const winrt::Windows::Foundation::IInspectable& args);
        void SaveButton_Click(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& args);
        void ResetButton_Click(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& args);
        void BreadcrumbBar_ItemClicked(const Microsoft::UI::Xaml::Controls::BreadcrumbBar& sender, const Microsoft::UI::Xaml::Controls::BreadcrumbBarItemClickedEventArgs& args);
        void SheetCloseButton_Click(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& args);
        void SaveFailedRetry_Click(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& args);
        void SetHostingWindow(uint64_t hostingWindow) noexcept;
        bool TryPropagateHostingWindow(IInspectable object) noexcept;
        uint64_t GetHostingWindow() const noexcept;

        winrt::Microsoft::UI::Xaml::Media::Brush BackgroundBrush();

        winrt::Windows::Foundation::Collections::IObservableVector<IInspectable> Breadcrumbs() noexcept;
        Editor::ExtensionsViewModel ExtensionsVM() const noexcept { return _extensionsVM; }
        Editor::ActionsViewModel ActionsVM() const noexcept { return _actionsVM; }

        til::typed_event<winrt::Windows::Foundation::IInspectable, Model::SettingsTarget> OpenJson;
        til::typed_event<winrt::Windows::Foundation::IInspectable, winrt::Windows::Foundation::Collections::IVectorView<Model::SettingsLoadWarnings>> ShowLoadWarningsDialog;
        til::typed_event<winrt::Windows::Foundation::IInspectable, winrt::Windows::Foundation::IInspectable> CloseRequested;

    private:
        winrt::Windows::Foundation::Collections::IObservableVector<IInspectable> _breadcrumbs;
        winrt::Windows::Foundation::Collections::IObservableVector<IInspectable> _menuItemSource;
        size_t _originalNumItems = 0u;
        winrt::hstring _stashedSavedJson; // #38: set before _settingsClone when it adopts a change an earlier sheet couldn't save
        Model::CascadiaSettings _settingsSource;
        Model::CascadiaSettings _settingsClone;
        winrt::hstring _savedJson;
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer _dirtyTimer{ nullptr };
        void _updateSaveBar();

        // Instant apply (GitHub style): _pendingJson is the last unsaved state seen by the
        // timer; _lastWrittenJson lets UpdateSettings recognize the reload of our own save.
        winrt::hstring _pendingJson;
        winrt::hstring _lastWrittenJson;
        void _saveNow(const winrt::hstring& json);
        void _flushPendingChanges();
        void _RequestClose();
        // A save that didn't land (#34): the state it tried, and the sheet's one refusal to close.
        winrt::hstring _failedJson;
        bool _closeDespiteFailedSave{ false };
        void _SaveFailed(const winrt::hstring& json);
        void _DismissSaveFailed();
        void _ClearPendingSave();
        void _CloseUnlessSaveFailed();
        void _ApplySheetChrome();
        void _UpdateSheetNavItems();
        void _UpdateSheetNavIcons();
        void _UpdateSheetMargins();
        winrt::Microsoft::UI::Xaml::FrameworkElement _MakeSheetProfilesHeader();
        static winrt::hstring _SheetVersionText();
        winrt::Microsoft::UI::Xaml::Media::SolidColorBrush _sheetNavIconBrush{};
        winrt::Microsoft::UI::Xaml::Style _defaultSearchTextBoxStyle{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::IconElement _defaultSearchQueryIcon{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::InfoBadge _defaultActionsBadge{ nullptr };
        double _defaultCompactPaneLength{ 48 };
        Model::WindowSettings _windowSettingsSource{ nullptr };
        Model::WindowSettings _windowSettingsClone{ nullptr };
        void _FlushOrStashUnsaved();
        std::optional<HWND> _hostingHwnd;
        Model::CascadiaSettings _TakeStashedSave(const Model::CascadiaSettings& settings);
        void _InitializeProfilesList();
        void _CreateAndNavigateToNewProfile(const Model::Profile& profile);
        void _DeleteProfile(const winrt::Windows::Foundation::IInspectable sender, const Editor::DeleteProfileEventArgs& args);
        void _AddProfileHandler(const winrt::guid profileGuid);

        void _SetupProfileEventHandling(const winrt::Microsoft::Terminal::Settings::Editor::ProfileViewModel profile);
        void _SetupColorSchemesEventHandling();
        void _SetupActionsEventHandling();
        void _SetupProfilesPageEventHandling();
        void _NavigateToProfileSubPage(const Editor::ProfileViewModel& profile, ProfileSubPage page, const IInspectable& breadcrumbTag, const hstring& elementToFocus);

        void _PreNavigateHelper();
        void _LazyLoadProfileDefaultsViewModel();
        void _Navigate(const IInspectable& vm, BreadcrumbSubPage subPage = BreadcrumbSubPage::None, hstring elementToFocus = {});
        void _NavigateToSearchResult(const IInspectable& result);
        void _NavigateToProfileHandler(const IInspectable& sender, winrt::guid profileGuid);
        void _NavigateToColorSchemeHandler(const IInspectable& sender, const IInspectable& args);
        Editor::ProfileViewModel _FindProfileViewModelByGuid(winrt::guid profileGuid) const;

        void _AppendProfilesRootCrumb();
        void _SelectNavItemByTag(std::wstring_view tag);

        void _AnnounceNavPaneState(bool opened);

        void _UpdateBackgroundForMica();
        void _ApplySettingsUiStyle(Model::SettingsUiStyle style);
        Model::SettingsUiStyle _settingsUiStyle{ Model::SettingsUiStyle::Default };
        void _MoveXamlParsedNavItemsIntoItemSource();

        safe_void_coroutine _UpdateSearchIndex();

        winrt::Microsoft::Terminal::Settings::Editor::ProfileViewModel _profileDefaultsVM{ nullptr };
        winrt::Microsoft::Terminal::Settings::Editor::ColorSchemesPageViewModel _colorSchemesPageVM{ nullptr };
        winrt::Microsoft::Terminal::Settings::Editor::ActionsViewModel _actionsVM{ nullptr };
        winrt::Microsoft::Terminal::Settings::Editor::NewTabMenuViewModel _newTabMenuPageVM{ nullptr };
        winrt::Microsoft::Terminal::Settings::Editor::ExtensionsViewModel _extensionsVM{ nullptr };
        winrt::Microsoft::Terminal::Settings::Editor::ProfilesPageViewModel _profilesPageVM{ nullptr };

        winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::Foundation::Collections::IObservableVector<winrt::Windows::Foundation::IInspectable>> _currentSearch{ nullptr };
        winrt::Windows::Foundation::IInspectable _highlightedSearchResult{ nullptr };

        Microsoft::UI::Xaml::Data::INotifyPropertyChanged::PropertyChanged_revoker _profileViewModelChangedRevoker;
        Microsoft::UI::Xaml::Data::INotifyPropertyChanged::PropertyChanged_revoker _colorSchemesPageViewModelChangedRevoker;
        Microsoft::UI::Xaml::Data::INotifyPropertyChanged::PropertyChanged_revoker _actionsViewModelChangedRevoker;
        Microsoft::UI::Xaml::Data::INotifyPropertyChanged::PropertyChanged_revoker _ntmViewModelChangedRevoker;
        Microsoft::UI::Xaml::Data::INotifyPropertyChanged::PropertyChanged_revoker _extensionsViewModelChangedRevoker;

        void _HookEscapeToClose();
        winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox _FocusedAutoSuggestBox();
    };
}

namespace winrt::Microsoft::Terminal::Settings::Editor::factory_implementation
{
    BASIC_FACTORY(MainPage);
}
