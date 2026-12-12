// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "MainPage.h"
#include "MainPage.g.cpp"
#include "Launch.h"
#include "Interaction.h"
#include "Compatibility.h"
#include "Extensions.h"
#include "Actions.h"
#include "ProfileViewModel.h"
#include "GlobalAppearance.h"
#include "GlobalAppearanceViewModel.h"
#include "ColorSchemes.h"
#include "EditColorScheme.h"
#include "Profiles.h"
#include "InteractionViewModel.h"
#include "LaunchViewModel.h"
#include "NewTabMenuViewModel.h"
#include "NewTabMenu.h"
#include "NavConstants.h"
#include "SettingsStyleResources.h"
#include "..\types\inc\utils.hpp"
#include <..\WinRTUtils\inc\Utils.h>

#include <dwmapi.h>
#include <fmt/compile.h>

namespace winrt
{
    namespace MUX = Microsoft::UI::Xaml;
    namespace WUX = Microsoft::UI::Xaml;
}

using namespace winrt::Windows::Foundation;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::Terminal::Settings::Model;
using namespace winrt::Windows::UI::Core;
using namespace winrt::Windows::System;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Windows::Foundation::Collections;

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    // GH#19927 - Walk the visual tree of the given element to find any
    // Popups and set the theme on their Child element. In XAML Islands,
    // popup children render in the PopupRoot (separate from the content
    // tree), so they don't inherit our page's RequestedTheme
    static void _setThemeOnPopups(const winrt::Microsoft::UI::Xaml::DependencyObject& element,
                                  const winrt::Microsoft::UI::Xaml::ElementTheme theme)
    {
        const auto childCount = winrt::Microsoft::UI::Xaml::Media::VisualTreeHelper::GetChildrenCount(element);
        for (int32_t i = 0; i < childCount; i++)
        {
            const auto child = winrt::Microsoft::UI::Xaml::Media::VisualTreeHelper::GetChild(element, i);
            if (const auto popup = child.try_as<winrt::Microsoft::UI::Xaml::Controls::Primitives::Popup>())
            {
                if (const auto popupChild = popup.Child().try_as<winrt::Microsoft::UI::Xaml::FrameworkElement>())
                {
                    popupChild.RequestedTheme(theme);
                }
            }
            _setThemeOnPopups(child, theme);
        }
    }

    // Finds a theme-specific resource in a dictionary or in the dictionaries it merges.
    static IInspectable _findThemeResource(const ResourceDictionary& dictionary, const std::wstring_view themeName, const IInspectable& key)
    {
        for (const auto& [dictionaryKey, dict] : dictionary.ThemeDictionaries())
        {
            if (std::wstring_view{ winrt::unbox_value_or<winrt::hstring>(dictionaryKey, winrt::hstring{}) } == themeName)
            {
                if (const auto themeDictionary = dict.try_as<ResourceDictionary>(); themeDictionary && themeDictionary.HasKey(key))
                {
                    return themeDictionary.Lookup(key);
                }
            }
        }
        for (const auto& merged : dictionary.MergedDictionaries())
        {
            if (auto value = _findThemeResource(merged, themeName, key))
            {
                return value;
            }
        }
        return nullptr;
    }

    static WUX::Controls::FontIcon _fontIconForNavTag(const std::wstring_view navTag)
    {
        WUX::Controls::FontIcon icon{};
        icon.Glyph(NavTagIconMap[navTag]);
        icon.FontFamily(Media::FontFamily{ L"Segoe Fluent Icons, Segoe MDL2 Assets" });
        icon.FontSize(16);
        return icon;
    }

    static Editor::ProfileViewModel _viewModelForProfile(const Model::Profile& profile, const Model::CascadiaSettings& appSettings, const Model::WindowSettings& windowSettings, const winrt::Microsoft::UI::Dispatching::DispatcherQueue& dispatcher)
    {
        return winrt::make<implementation::ProfileViewModel>(profile, appSettings, windowSettings, dispatcher);
    }

    static ProfileSubPage ProfileSubPageFromBreadcrumb(BreadcrumbSubPage subPage, const Editor::ProfileViewModel& profile)
    {
        switch (subPage)
        {
        case BreadcrumbSubPage::None:
            return ProfileSubPage::Base;
        case BreadcrumbSubPage::Profile_Appearance:
            return ProfileSubPage::Appearance;
        case BreadcrumbSubPage::Profile_UnfocusedAppearance:
            // If the profile has no unfocused appearance, fall back to the base page.
            return profile.HasUnfocusedAppearance() ? ProfileSubPage::UnfocusedAppearance : ProfileSubPage::Base;
        case BreadcrumbSubPage::Profile_Terminal:
            return ProfileSubPage::Terminal;
        case BreadcrumbSubPage::Profile_Advanced:
            return ProfileSubPage::Advanced;
        default:
            // This should never happen
            assert(false);
            return ProfileSubPage::Base;
        }
    }

    MainPage::MainPage(const CascadiaSettings& settings, const Model::WindowSettings& windowSettings) :
        _settingsSource{ settings },
        _settingsClone{ _TakeStashedSave(settings) },
        _windowSettingsSource{ windowSettings },
        _windowSettingsClone{ _settingsClone.WindowSettingsDefaults() },
        _profilesPageVM{ winrt::make<ProfilesPageViewModel>() }
    {
        WT_STARTUP_MARK("sui.ctor.begin");
        // Every page reads the style when its XAML loads, so set it before any XAML loads.
        _settingsUiStyle = settings.GlobalSettings().SettingsUiStyle();
        SettingsStyleResources::CurrentStyle(_settingsUiStyle);
        InitializeComponent();
        WT_STARTUP_MARK("sui.ctor.initComponent");
        SheetRoot().SizeChanged([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto self = weakThis.get())
            {
                self->_UpdateSheetMargins();
            }
        });
        _ApplySheetChrome();
        _UpdateBackgroundForMica();

        _HookEscapeToClose(); // Esc works like X unless a control owns it (_HookEscapeToClose); this KeyDown closes when none did.
        KeyDown([weakThis = get_weak()](auto&&, const Input::KeyRoutedEventArgs& args) {
            if (const auto self = weakThis.get(); self && !args.Handled() && args.Key() == VirtualKey::Escape &&
                                                  self->_settingsUiStyle == Model::SettingsUiStyle::GitHub)
            {
                args.Handled(true);
                self->_RequestClose();
            }
        });
        // GitHub style: don't lose a change made in the last instant before the sheet or tab goes away.
        Unloaded([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto self = weakThis.get())
            {
                self->_FlushOrStashUnsaved();
            }
        });

        // The save bar only appears when there is something to save.
        _dirtyTimer = DispatcherQueue().CreateTimer();
        _dirtyTimer.Interval(std::chrono::milliseconds{ 500 });
        _dirtyTimer.Tick([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto self = weakThis.get())
            {
                self->_updateSaveBar();
            }
        });
        _dirtyTimer.Start();

        _newTabMenuPageVM = winrt::make<NewTabMenuViewModel>(_settingsClone);
        _ntmViewModelChangedRevoker = _newTabMenuPageVM.PropertyChanged(winrt::auto_revoke, [this](auto&&, const PropertyChangedEventArgs& args) {
            const auto settingName{ args.PropertyName() };
            if (settingName == L"CurrentFolder")
            {
                if (const auto& currentFolder = _newTabMenuPageVM.CurrentFolder())
                {
                    _breadcrumbs.Append(winrt::make<Breadcrumb>(box_value(currentFolder), currentFolder.Name(), BreadcrumbSubPage::NewTabMenu_Folder));
                    SettingsMainPage_ScrollViewer().ScrollToVerticalOffset(0);
                }
                else
                {
                    // If we don't have a current folder, we're at the root of the NTM
                    _breadcrumbs.Clear();
                    _breadcrumbs.Append(winrt::make<Breadcrumb>(box_value(newTabMenuTag), RS_(L"Nav_NewTabMenu/Content"), BreadcrumbSubPage::None));
                }
                contentFrame().Navigate(xaml_typename<Editor::NewTabMenu>(), winrt::make<NavigateToPageArgs>(_newTabMenuPageVM, *this));
            }
        });

        _colorSchemesPageVM = winrt::make<ColorSchemesPageViewModel>(_settingsClone);
        _SetupColorSchemesEventHandling();

        _actionsVM = winrt::make<ActionsViewModel>(_settingsClone);
        _SetupActionsEventHandling();

        auto extensionsVMImpl = winrt::make_self<ExtensionsViewModel>(_settingsClone, _colorSchemesPageVM);
        extensionsVMImpl->NavigateToProfileRequested({ this, &MainPage::_NavigateToProfileHandler });
        extensionsVMImpl->NavigateToColorSchemeRequested({ this, &MainPage::_NavigateToColorSchemeHandler });
        _extensionsVM = *extensionsVMImpl;
        _extensionsViewModelChangedRevoker = _extensionsVM.PropertyChanged(winrt::auto_revoke, [=](auto&&, const PropertyChangedEventArgs& args) {
            const auto settingName{ args.PropertyName() };
            if (settingName == L"CurrentExtensionPackage")
            {
                if (const auto& currentExtensionPackage = _extensionsVM.CurrentExtensionPackage())
                {
                    _breadcrumbs.Append(winrt::make<Breadcrumb>(box_value(currentExtensionPackage), currentExtensionPackage.DisplayName(), BreadcrumbSubPage::Extensions_Extension));
                    SettingsMainPage_ScrollViewer().ScrollToVerticalOffset(0);
                }
                else
                {
                    // If we don't have a current extension package, we're at the root of the Extensions page
                    _breadcrumbs.Clear();
                    _breadcrumbs.Append(winrt::make<Breadcrumb>(box_value(extensionsTag), RS_(L"Nav_Extensions/Content"), BreadcrumbSubPage::None));
                }
                contentFrame().Navigate(xaml_typename<Editor::Extensions>(), winrt::make<NavigateToPageArgs>(_extensionsVM, *this));
            }
        });

        WT_STARTUP_MARK("sui.ctor.pageVMs");
        _SetupProfilesPageEventHandling();

        // Make sure to initialize the profiles _after_ we have initialized the color schemes page VM, because we pass
        // that VM into the appearance VMs within the profiles. The Profiles VM owns the per-profile list itself.
        _InitializeProfilesList();
        WT_STARTUP_MARK("sui.ctor.profiles");

        // Apply icons and tooltips (GH#19688, long names may be truncated) to static nav items
        for (const auto& item : SettingsNav().MenuItems())
        {
            const auto navItem = item.try_as<MUX::Controls::NavigationViewItem>();
            if (!navItem)
            {
                continue;
            }

            const auto stringTag = navItem.Tag().try_as<hstring>();
            if (!stringTag)
            {
                continue;
            }

            navItem.Icon(_fontIconForNavTag(*stringTag));
            if (const auto navItemContentString = navItem.Content().try_as<hstring>())
            {
                WUX::Controls::ToolTipService::SetToolTip(navItem, box_value(*navItemContentString));
            }
        }
        OpenJsonNavItem().Icon(_fontIconForNavTag(openJsonTag));
        WUX::Controls::ToolTipService::SetToolTip(OpenJsonNavItem(), box_value(RS_(L"Nav_OpenJSON/Content")));
        _UpdateSheetNavIcons();
        _savedJson = _stashedSavedJson.empty() ? _settingsClone.SerializeToJson() : _stashedSavedJson; // What's on disk, before any edit (_updateSaveBar compares against it).
        Automation::AutomationProperties::SetHelpText(SaveButton(), RS_(L"Settings_SaveSettingsButton/[using:Microsoft.UI.Xaml.Controls]ToolTipService/ToolTip"));
        Automation::AutomationProperties::SetHelpText(ResetButton(), RS_(L"Settings_ResetSettingsButton/[using:Microsoft.UI.Xaml.Controls]ToolTipService/ToolTip"));
        Automation::AutomationProperties::SetHelpText(OpenJsonNavItem(), RS_(L"Nav_OpenJSON/[using:Microsoft.UI.Xaml.Controls]ToolTipService/ToolTip"));

        _breadcrumbs = single_threaded_observable_vector<IInspectable>();
        _UpdateSearchIndex();
        if (::Microsoft::Console::Utils::StartupTrace::File() != INVALID_HANDLE_VALUE)
        {
            LayoutUpdated([fired = false](auto&&, auto&&) mutable {
                if (!std::exchange(fired, true))
                {
                    WT_STARTUP_MARK("sui.main.firstLayout");
                }
            });
            SizeChanged([fired = false](auto&&, auto&&) mutable {
                if (!std::exchange(fired, true))
                {
                    WT_STARTUP_MARK("sui.main.sizeChanged");
                }
            });
        }
        WT_STARTUP_MARK("sui.ctor.end");
    }

    // Method Description:
    // - Update the Settings UI with a new CascadiaSettings to bind to
    // Arguments:
    // - settings - the new settings source
    // - windowSettings - the new window settings source
    // Return value:
    // - <none>
    static std::wstring _readStartPageOverride();

    void MainPage::UpdateSettings(const Model::CascadiaSettings& settings, const Model::WindowSettings& windowSettings)
    {
        // Instant apply (GitHub style) saves as you go. When the app reloads the file we
        // just wrote, keep the page and its view models as they are, so focus, scroll
        // position and any newer edit survive. A style change or an edit made elsewhere
        // (e.g. in settings.json) still takes the full path below.
        if (_settingsUiStyle == Model::SettingsUiStyle::GitHub &&
            settings.GlobalSettings().SettingsUiStyle() == Model::SettingsUiStyle::GitHub &&
            !_lastWrittenJson.empty() &&
            settings.SerializeToJson() == _lastWrittenJson)
        {
            _settingsSource = settings;
            _windowSettingsSource = windowSettings;
            _UpdateBackgroundForMica();
            return;
        }

        _settingsSource = settings;
        _settingsClone = settings.Copy();
        _savedJson = _settingsClone.SerializeToJson();
        _windowSettingsSource = windowSettings;
        // NOTE: explicitly using the default window settings for the settings editor.
        // The settings editor isn't really per-window-name aware currently. We can fix that in the future.
        _windowSettingsClone = _settingsClone.WindowSettingsDefaults();

        _ApplySettingsUiStyle(settings.GlobalSettings().SettingsUiStyle());
        _UpdateBackgroundForMica();

        // Capture data about where we are right now, so we can re-navigate to the same
        // place after we rebuild all the settings.
        IInspectable destination{ nullptr };
        auto subPage = BreadcrumbSubPage::None;
        if (const auto size = _breadcrumbs.Size(); size > 0)
        {
            const auto& crumb = _breadcrumbs.GetAt(size - 1).as<Breadcrumb>();
            destination = crumb->Tag();
            subPage = crumb->SubPage();
        }

        _InitializeProfilesList();

        // Update the Nav State with the new version of the settings
        _colorSchemesPageVM.UpdateSettings(_settingsClone);
        _actionsVM.UpdateSettings(_settingsClone);
        _newTabMenuPageVM.UpdateSettings(_settingsClone);
        _extensionsVM.UpdateSettings(_settingsClone, _colorSchemesPageVM);
        _profileDefaultsVM = nullptr; // Lazy-loaded upon navigation

        if (const auto& profileTag{ destination.try_as<Editor::ProfileViewModel>() })
        {
            // Find the new profile VM by guid
            if (const auto newProfileVM = _FindProfileViewModelByGuid(profileTag.OriginalProfileGuid()))
            {
                destination = newProfileVM;
            }
            else
            {
                // Fall back to the Profiles landing page
                destination = box_value(profilesTag);
                subPage = BreadcrumbSubPage::None;
            }
        }
        else if (destination.try_as<Editor::FolderEntryViewModel>())
        {
            destination = box_value(newTabMenuTag);
            subPage = BreadcrumbSubPage::NewTabMenu_Folder;
        }
        else if (destination.try_as<Editor::ExtensionPackageViewModel>())
        {
            destination = box_value(extensionsTag);
            subPage = BreadcrumbSubPage::Extensions_Extension;
        }
        else if (!destination.try_as<hstring>())
        {
            // Couldn't find a meaningful previous page. Fall back to the first menu item.
            if (_menuItemSource && _menuItemSource.Size() > 0)
            {
                destination = _menuItemSource.GetAt(0).as<MUX::Controls::NavigationViewItem>().Tag();
                subPage = BreadcrumbSubPage::None;

                // Test hook: a "settings-start-page.txt" file next to settings.json containing a nav tag
                // (i.e. "GlobalAppearance_Nav") opens that page, so screenshots can be taken without driving the UI.
                if (const auto startPage = _readStartPageOverride(); !startPage.empty())
                {
                    destination = box_value(winrt::hstring{ startPage });
                }
            }
        }

        _Navigate(destination, subPage);

        _UpdateSearchIndex();
    }

    void MainPage::SetHostingWindow(uint64_t hostingWindow) noexcept
    {
        _hostingHwnd.emplace(reinterpret_cast<HWND>(hostingWindow));
        // Now that we have a HWND, update our own BG to account for if that
        // window is using mica or not.
        _UpdateBackgroundForMica();
    }

    bool MainPage::TryPropagateHostingWindow(IInspectable object) noexcept
    {
        if (_hostingHwnd)
        {
            if (auto initializeWithWindow{ object.try_as<IInitializeWithWindow>() })
            {
                return SUCCEEDED(initializeWithWindow->Initialize(*_hostingHwnd));
            }
        }
        return false;
    }

    // Method Description:
    // - Creates a new profile and navigates to it in the Settings UI
    // Arguments:
    // - profileGuid: the guid of the profile we want to duplicate,
    //                can be empty to indicate that we should create a fresh profile
    void MainPage::_AddProfileHandler(winrt::guid profileGuid)
    {
        if (profileGuid != winrt::guid{})
        {
            // if we were given a non-empty guid, we want to duplicate the corresponding profile
            const auto profile = _settingsClone.FindProfile(profileGuid);
            if (profile)
            {
                const auto duplicated = _settingsClone.DuplicateProfile(profile);
                _CreateAndNavigateToNewProfile(duplicated);
            }
        }
        else
        {
            // we were given an empty guid, create a new profile
            _CreateAndNavigateToNewProfile(nullptr);
        }
    }

    uint64_t MainPage::GetHostingWindow() const noexcept
    {
        return reinterpret_cast<uint64_t>(_hostingHwnd.value_or(nullptr));
    }

    // Function Description:
    // - Called when the NavigationView is loaded. Navigates to the first item in the NavigationView, if no item is selected
    // Arguments:
    // - <unused>
    // Return Value:
    // - <none>
    // When focus enters the settings UI from outside (opening the Settings tab,
    // Ctrl+,), start in the search box like Windows Settings does, instead of
    // drawing a keyboard focus rectangle around the selected nav item.
    void MainPage::Page_GettingFocus(const IInspectable&, const Input::GettingFocusEventArgs& args)
    {
        if (args.FocusState() != FocusState::Programmatic || !args.NewFocusedElement().try_as<NavigationViewItem>())
        {
            return;
        }
        const DependencyObject page = *this;
        for (auto old = args.OldFocusedElement(); old; old = Media::VisualTreeHelper::GetParent(old))
        {
            if (old == page)
            {
                return;
            }
        }
        if (args.TryCancel())
        {
            args.Handled(true);
            DispatcherQueue().TryEnqueue([weak = get_weak()]() {
                if (const auto self = weak.get())
                {
                    self->SettingsSearchBox().Focus(FocusState::Programmatic);
                }
            });
        }
    }

    void MainPage::SettingsNav_Loaded(const IInspectable&, const RoutedEventArgs&)
    {
        WT_STARTUP_MARK("sui.nav.loaded");
        if (SettingsNav().SelectedItem() == nullptr)
        {
            auto initialItem = SettingsNav().MenuItems().GetAt(0);
            if (const auto startPage = _readStartPageOverride(); !startPage.empty())
            {
                for (const auto& item : SettingsNav().MenuItems())
                {
                    const auto navItem = item.try_as<MUX::Controls::NavigationViewItem>();
                    const auto tag = navItem ? navItem.Tag().try_as<winrt::hstring>() : std::nullopt;
                    if (tag && std::wstring_view{ *tag } == startPage)
                    {
                        initialItem = item;
                        break;
                    }
                }
            }
            SettingsNav().SelectedItem(initialItem);

            // Manually navigate because setting the selected item programmatically doesn't trigger ItemInvoked.
            if (const auto tag = initialItem.as<MUX::Controls::NavigationViewItem>().Tag())
            {
                _Navigate(tag, BreadcrumbSubPage::None);
            }
        }

        // GH#19927 - Theme the search box's internal popup now that the
        // visual tree is ready and control templates are applied
        const auto theme = _settingsSource.GlobalSettings().CurrentTheme(_windowSettingsSource);
        const auto hasThemeForSettings{ theme.Settings() != nullptr };
        const auto requestedTheme = hasThemeForSettings ? theme.Settings().RequestedTheme() : theme.RequestedTheme();
        _setThemeOnPopups(SettingsSearchBox(), requestedTheme);
    }

    void MainPage::_AnnounceNavPaneState(bool opened)
    {
        if (const auto automationPeer{ Automation::Peers::FrameworkElementAutomationPeer::FromElement(SettingsNav()) })
        {
            automationPeer.RaiseNotificationEvent(
                Automation::Peers::AutomationNotificationKind::ActionCompleted,
                Automation::Peers::AutomationNotificationProcessing::MostRecent,
                opened ? RS_(L"Nav_PaneOpenedAnnouncement") : RS_(L"Nav_PaneClosedAnnouncement"),
                L"SettingsNavPaneState");
        }
    }

    void MainPage::SettingsNav_PaneOpened(const MUX::Controls::NavigationView&, const IInspectable&)
    {
        _AnnounceNavPaneState(true);
    }

    void MainPage::SettingsNav_PaneClosed(const MUX::Controls::NavigationView&, const IInspectable&)
    {
        _AnnounceNavPaneState(false);
    }

    // Function Description:
    // - Called when NavigationView items are invoked. Navigates to the corresponding page.
    // Arguments:
    // - args - additional event info from invoking the NavViewItem
    // Return Value:
    // - <none>
    void MainPage::SettingsNav_ItemInvoked(const MUX::Controls::NavigationView&, const MUX::Controls::NavigationViewItemInvokedEventArgs& args)
    {
        if (const auto clickedItemContainer = args.InvokedItemContainer())
        {
            if (clickedItemContainer.IsSelected())
            {
                // Clicked on the selected item.
                // Don't navigate to the same page again.
                return;
            }
            else
            {
                // If we are navigating to a new page, scroll to the top
                SettingsMainPage_ScrollViewer().ScrollToVerticalOffset(0);
            }

            if (const auto navString = clickedItemContainer.Tag().try_as<hstring>())
            {
                if (*navString == openJsonTag)
                {
                    const auto rAltState = winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::RightMenu);
                    const auto lAltState = winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::LeftMenu);
                    const auto altPressed = WI_IsFlagSet(lAltState, CoreVirtualKeyStates::Down) ||
                                            WI_IsFlagSet(rAltState, CoreVirtualKeyStates::Down);
                    const auto target = altPressed ? SettingsTarget::DefaultsFile : SettingsTarget::SettingsFile;

                    TraceLoggingWrite(
                        g_hTerminalSettingsEditorProvider,
                        "OpenJson",
                        TraceLoggingDescription("Event emitted when the user clicks the Open JSON button in the settings UI"),
                        TraceLoggingValue(target == SettingsTarget::DefaultsFile ? "DefaultsFile" : "SettingsFile", "SettingsTarget", "The target settings file"),
                        TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
                        TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));

                    OpenJson.raise(nullptr, target);
                    return;
                }
            }
            _Navigate(clickedItemContainer.Tag(), BreadcrumbSubPage::None);
        }
    }

    void MainPage::_PreNavigateHelper()
    {
        _profileViewModelChangedRevoker.revoke();
        _breadcrumbs.Clear();
    }

    void MainPage::_SetupColorSchemesEventHandling()
    {
        _colorSchemesPageViewModelChangedRevoker = _colorSchemesPageVM.PropertyChanged(winrt::auto_revoke, [=](auto&&, const PropertyChangedEventArgs& args) {
            const auto settingName{ args.PropertyName() };
            const auto boxedTag = box_value(colorSchemesTag);
            if (settingName == L"CurrentPage")
            {
                const auto currentScheme = _colorSchemesPageVM.CurrentScheme();
                if (_colorSchemesPageVM.CurrentPage() == ColorSchemesSubPage::EditColorScheme && currentScheme)
                {
                    contentFrame().Navigate(xaml_typename<Editor::EditColorScheme>(), winrt::make<NavigateToPageArgs>(currentScheme, *this));
                    _breadcrumbs.Append(winrt::make<Breadcrumb>(boxedTag, currentScheme.Name(), BreadcrumbSubPage::ColorSchemes_Edit));
                }
                else if (_colorSchemesPageVM.CurrentPage() == ColorSchemesSubPage::Base)
                {
                    _Navigate(boxedTag, BreadcrumbSubPage::None);
                }
            }
            else if (settingName == L"CurrentSchemeName")
            {
                _breadcrumbs.RemoveAtEnd();
                _breadcrumbs.Append(winrt::make<Breadcrumb>(boxedTag, _colorSchemesPageVM.CurrentScheme().Name(), BreadcrumbSubPage::ColorSchemes_Edit));
            }
        });
    }

    void MainPage::_SetupActionsEventHandling()
    {
        _actionsViewModelChangedRevoker = _actionsVM.PropertyChanged(winrt::auto_revoke, [=](auto&&, const PropertyChangedEventArgs& args) {
            const auto settingName{ args.PropertyName() };
            if (settingName == L"CurrentPage")
            {
                const auto boxedTag = box_value(actionsTag);
                if (_actionsVM.CurrentPage() == ActionsSubPage::Edit)
                {
                    contentFrame().Navigate(xaml_typename<Editor::EditAction>(), winrt::make<NavigateToPageArgs>(_actionsVM.CurrentCommand(), *this));
                    _breadcrumbs.Append(winrt::make<Breadcrumb>(boxedTag, RS_(L"Nav_EditAction/Content"), BreadcrumbSubPage::Actions_Edit));
                }
                else if (_actionsVM.CurrentPage() == ActionsSubPage::Base)
                {
                    _Navigate(boxedTag, BreadcrumbSubPage::None);
                }
            }
        });
    }

    void MainPage::_NavigateToProfileSubPage(const Editor::ProfileViewModel& profile, ProfileSubPage page, const IInspectable& breadcrumbTag, const hstring& elementToFocus)
    {
        if (page == ProfileSubPage::Base)
        {
            contentFrame().Navigate(xaml_typename<Editor::Profiles_Base>(), winrt::make<NavigateToPageArgs>(profile, *this, elementToFocus));
        }
        else if (page == ProfileSubPage::Appearance)
        {
            contentFrame().Navigate(xaml_typename<Editor::Profiles_Appearance>(), winrt::make<NavigateToPageArgs>(profile, *this, elementToFocus));
            _breadcrumbs.Append(winrt::make<Breadcrumb>(breadcrumbTag, RS_(L"Profile_Appearance/Header"), BreadcrumbSubPage::Profile_Appearance));
        }
        else if (page == ProfileSubPage::UnfocusedAppearance)
        {
            contentFrame().Navigate(xaml_typename<Editor::Profiles_UnfocusedAppearance>(), winrt::make<NavigateToPageArgs>(profile, *this, elementToFocus));
            _breadcrumbs.Append(winrt::make<Breadcrumb>(breadcrumbTag, RS_(L"Profile_UnfocusedAppearanceTextBlock/Text"), BreadcrumbSubPage::Profile_UnfocusedAppearance));
        }
        else if (page == ProfileSubPage::Terminal)
        {
            contentFrame().Navigate(xaml_typename<Editor::Profiles_Terminal>(), winrt::make<NavigateToPageArgs>(profile, *this, elementToFocus));
            _breadcrumbs.Append(winrt::make<Breadcrumb>(breadcrumbTag, RS_(L"Profile_Terminal/Header"), BreadcrumbSubPage::Profile_Terminal));
        }
        else if (page == ProfileSubPage::Advanced)
        {
            contentFrame().Navigate(xaml_typename<Editor::Profiles_Advanced>(), winrt::make<NavigateToPageArgs>(profile, *this, elementToFocus));
            _breadcrumbs.Append(winrt::make<Breadcrumb>(breadcrumbTag, RS_(L"Profile_Advanced/Header"), BreadcrumbSubPage::Profile_Advanced));
        }
        SettingsMainPage_ScrollViewer().ScrollToVerticalOffset(0);
    }

    void MainPage::_SetupProfileEventHandling(const Editor::ProfileViewModel profile)
    {
        // If this is the base layer, the breadcrumb tag should be the globalProfileTag instead of the
        // ProfileViewModel, because the navigation menu item for this profile is the globalProfileTag.
        // See MainPage::UpdateSettings for why this matters
        const auto breadcrumbTag = profile.IsBaseLayer() ? box_value(globalProfileTag) : box_value(profile);
        const auto breadcrumbText = profile.IsBaseLayer() ? RS_(L"Nav_ProfileDefaults/Content") : profile.Name();
        _profileViewModelChangedRevoker = profile.PropertyChanged(winrt::auto_revoke, [=](auto&&, const PropertyChangedEventArgs& args) {
            const auto settingName{ args.PropertyName() };
            if (settingName == L"CurrentPage")
            {
                const auto currentPage = profile.CurrentPage();
                if (currentPage == ProfileSubPage::Base)
                {
                    _breadcrumbs.Clear();
                    _AppendProfilesRootCrumb();
                    _breadcrumbs.Append(winrt::make<Breadcrumb>(breadcrumbTag, breadcrumbText, BreadcrumbSubPage::None));
                }
                _NavigateToProfileSubPage(profile, currentPage, breadcrumbTag, {});
            }
        });
    }

    void MainPage::_LazyLoadProfileDefaultsViewModel()
    {
        if (!_profileDefaultsVM)
        {
            _profileDefaultsVM = _viewModelForProfile(_settingsClone.ProfileDefaults(), _settingsClone, _windowSettingsClone, DispatcherQueue());
            _profileDefaultsVM.SetupAppearances(_colorSchemesPageVM.AllColorSchemes());
            _profileDefaultsVM.IsBaseLayer(true);
        }
    }

    // Method Description:
    // - Navigates to the page corresponding to the given nav tag. Updates the breadcrumb bar and selected nav view item accordingly.
    // Arguments:
    // - vm: the nav tag of the page to navigate to. Can be either the hstring for static pages or
    //         a view model object (i.e. ProfileViewModel, ColorSchemeViewModel, etc.) for dynamic pages
    // - subPage: the sub page to navigate to, used for pages that have multiple sub pages (i.e. Profile > Appearance/Terminal/Advanced)
    // - elementToFocus: the name of the element to focus on the target page
    void MainPage::_Navigate(const IInspectable& vm, BreadcrumbSubPage subPage, hstring elementToFocus)
    {
        _PreNavigateHelper();

        hstring selectedNavTag;

        if (const auto clickedItemTag = vm.try_as<hstring>())
        {
            selectedNavTag = *clickedItemTag;
            if (*clickedItemTag == launchTag)
            {
                contentFrame().Navigate(xaml_typename<Editor::Launch>(), winrt::make<NavigateToPageArgs>(winrt::make<LaunchViewModel>(_settingsClone), *this, elementToFocus));
                _breadcrumbs.Append(winrt::make<Breadcrumb>(vm, RS_(L"Nav_Launch/Content"), BreadcrumbSubPage::None));
            }
            else if (*clickedItemTag == interactionTag)
            {
                contentFrame().Navigate(xaml_typename<Editor::Interaction>(), winrt::make<NavigateToPageArgs>(winrt::make<InteractionViewModel>(_settingsClone.GlobalSettings(), _windowSettingsClone), *this, elementToFocus));
                _breadcrumbs.Append(winrt::make<Breadcrumb>(vm, RS_(L"Nav_Interaction/Content"), BreadcrumbSubPage::None));
            }
            else if (*clickedItemTag == compatibilityTag)
            {
                contentFrame().Navigate(xaml_typename<Editor::Compatibility>(), winrt::make<NavigateToPageArgs>(winrt::make<CompatibilityViewModel>(_settingsClone), *this, elementToFocus));
                _breadcrumbs.Append(winrt::make<Breadcrumb>(vm, RS_(L"Nav_Compatibility/Content"), BreadcrumbSubPage::None));
            }
            else if (*clickedItemTag == actionsTag)
            {
                _breadcrumbs.Append(winrt::make<Breadcrumb>(vm, RS_(L"Nav_Actions/Content"), BreadcrumbSubPage::None));
                if (subPage == BreadcrumbSubPage::Actions_Edit && _actionsVM.CurrentCommand() != nullptr)
                {
                    // Suppress the handler to avoid double-navigation
                    _actionsViewModelChangedRevoker.revoke();

                    // Navigate directly to EditAction instead of relying on PropertyChanged,
                    // which won't fire if CurrentPage is already Edit
                    _actionsVM.CurrentPage(ActionsSubPage::Edit);
                    contentFrame().Navigate(xaml_typename<Editor::EditAction>(), winrt::make<NavigateToPageArgs>(_actionsVM.CurrentCommand(), *this, elementToFocus));
                    _breadcrumbs.Append(winrt::make<Breadcrumb>(vm, RS_(L"Nav_EditAction/Content"), BreadcrumbSubPage::Actions_Edit));

                    // Re-register the handler for future user-driven changes
                    _SetupActionsEventHandling();
                }
                else
                {
                    contentFrame().Navigate(xaml_typename<Editor::Actions>(), winrt::make<NavigateToPageArgs>(_actionsVM, *this, elementToFocus));
                    _actionsVM.CurrentPage(ActionsSubPage::Base);
                }
            }
            else if (*clickedItemTag == newTabMenuTag)
            {
                if (_newTabMenuPageVM.CurrentFolder())
                {
                    // Setting CurrentFolder triggers the PropertyChanged event,
                    // which will navigate to the correct page and update the breadcrumbs appropriately
                    _newTabMenuPageVM.CurrentFolder(nullptr);
                }
                else
                {
                    // Navigate to the NewTabMenu page
                    contentFrame().Navigate(xaml_typename<Editor::NewTabMenu>(), winrt::make<NavigateToPageArgs>(_newTabMenuPageVM, *this, elementToFocus));
                    _breadcrumbs.Append(winrt::make<Breadcrumb>(vm, RS_(L"Nav_NewTabMenu/Content"), BreadcrumbSubPage::None));
                }
            }
            else if (*clickedItemTag == extensionsTag)
            {
                if (_extensionsVM.CurrentExtensionPackage())
                {
                    // Setting CurrentExtensionPackage triggers the PropertyChanged event,
                    // which will navigate to the correct page and update the breadcrumbs appropriately
                    _extensionsVM.CurrentExtensionPackage(nullptr);
                }
                else
                {
                    contentFrame().Navigate(xaml_typename<Editor::Extensions>(), winrt::make<NavigateToPageArgs>(_extensionsVM, *this, elementToFocus));
                    _breadcrumbs.Append(winrt::make<Breadcrumb>(vm, RS_(L"Nav_Extensions/Content"), BreadcrumbSubPage::None));
                }
            }
            else if (*clickedItemTag == profilesTag)
            {
                contentFrame().Navigate(xaml_typename<Editor::Profiles>(), winrt::make<NavigateToPageArgs>(_profilesPageVM, *this, elementToFocus));
                _breadcrumbs.Append(winrt::make<Breadcrumb>(vm, RS_(L"Nav_Profiles/Content"), BreadcrumbSubPage::None));
            }
            else if (*clickedItemTag == globalProfileTag)
            {
                _AppendProfilesRootCrumb();

                _LazyLoadProfileDefaultsViewModel();

                // Set CurrentPage before registering the handler to avoid double-navigation
                const ProfileSubPage profileSubPage = ProfileSubPageFromBreadcrumb(subPage, _profileDefaultsVM);
                _profileDefaultsVM.CurrentPage(profileSubPage);

                // Navigate directly to the correct sub-page
                _breadcrumbs.Append(winrt::make<Breadcrumb>(vm, RS_(L"Nav_ProfileDefaults/Content"), BreadcrumbSubPage::None));
                _NavigateToProfileSubPage(_profileDefaultsVM, profileSubPage, vm, elementToFocus);

                // Register handler for future user-driven sub-page changes
                _SetupProfileEventHandling(_profileDefaultsVM);

                // Keep the Profiles nav item selected.
                selectedNavTag = profilesTag;
            }
            else if (*clickedItemTag == colorSchemesTag)
            {
                // The GitHub sheet lists Color schemes as its own nav item, so it has no Profiles parent.
                if (_settingsUiStyle != Model::SettingsUiStyle::GitHub)
                {
                    _AppendProfilesRootCrumb();
                }
                selectedNavTag = profilesTag;

                _breadcrumbs.Append(winrt::make<Breadcrumb>(vm, RS_(L"Nav_ColorSchemes/Content"), BreadcrumbSubPage::None));
                contentFrame().Navigate(xaml_typename<Editor::ColorSchemes>(), winrt::make<NavigateToPageArgs>(_colorSchemesPageVM, *this, elementToFocus));

                if (subPage == BreadcrumbSubPage::ColorSchemes_Edit)
                {
                    _colorSchemesPageVM.CurrentPage(ColorSchemesSubPage::EditColorScheme);
                }
            }
            else if (*clickedItemTag == globalAppearanceTag)
            {
                contentFrame().Navigate(xaml_typename<Editor::GlobalAppearance>(), winrt::make<NavigateToPageArgs>(winrt::make<GlobalAppearanceViewModel>(_settingsClone.GlobalSettings(), _windowSettingsClone), *this, elementToFocus));
                _breadcrumbs.Append(winrt::make<Breadcrumb>(vm, RS_(L"Nav_Appearance/Content"), BreadcrumbSubPage::None));
            }
        }
        else if (const auto& profile = vm.try_as<Editor::ProfileViewModel>())
        {
            _AppendProfilesRootCrumb();
            selectedNavTag = profilesTag;

            if (profile.Orphaned())
            {
                contentFrame().Navigate(xaml_typename<Editor::Profiles_Base_Orphaned>(), winrt::make<NavigateToPageArgs>(profile, *this, elementToFocus));
                _breadcrumbs.Append(winrt::make<Breadcrumb>(vm, profile.Name(), BreadcrumbSubPage::None));
                profile.CurrentPage(ProfileSubPage::Base);
                _SetupProfileEventHandling(profile);
            }
            else
            {
                // Set CurrentPage before registering the handler to avoid double-navigation
                const ProfileSubPage profileSubPage = ProfileSubPageFromBreadcrumb(subPage, profile);
                profile.CurrentPage(profileSubPage);

                // Navigate directly to the correct sub-page
                _breadcrumbs.Append(winrt::make<Breadcrumb>(vm, profile.Name(), BreadcrumbSubPage::None));
                _NavigateToProfileSubPage(profile, profileSubPage, vm, elementToFocus);

                // Register handler for future user-driven sub-page changes
                _SetupProfileEventHandling(profile);
            }
        }
        else if (const auto& colorSchemeVM = vm.try_as<Editor::ColorSchemeViewModel>())
        {
            const auto boxedColorSchemesTag = box_value(colorSchemesTag);

            // Suppress the handler to avoid double-navigation
            _colorSchemesPageViewModelChangedRevoker.revoke();

            if (_settingsUiStyle != Model::SettingsUiStyle::GitHub)
            {
                _AppendProfilesRootCrumb();
            }
            selectedNavTag = profilesTag;

            _breadcrumbs.Append(winrt::make<Breadcrumb>(boxedColorSchemesTag, RS_(L"Nav_ColorSchemes/Content"), BreadcrumbSubPage::None));

            if (subPage == BreadcrumbSubPage::None)
            {
                contentFrame().Navigate(xaml_typename<Editor::ColorSchemes>(), winrt::make<NavigateToPageArgs>(_colorSchemesPageVM, *this, elementToFocus));
                _colorSchemesPageVM.CurrentScheme(nullptr);
                _colorSchemesPageVM.CurrentPage(ColorSchemesSubPage::Base);
            }
            else
            {
                _colorSchemesPageVM.CurrentScheme(colorSchemeVM);
                _colorSchemesPageVM.CurrentPage(ColorSchemesSubPage::EditColorScheme);
                contentFrame().Navigate(xaml_typename<Editor::EditColorScheme>(), winrt::make<NavigateToPageArgs>(colorSchemeVM, *this, elementToFocus));
                _breadcrumbs.Append(winrt::make<Breadcrumb>(boxedColorSchemesTag, colorSchemeVM.Name(), BreadcrumbSubPage::ColorSchemes_Edit));
            }

            // Re-register the handler for future user-driven changes
            _SetupColorSchemesEventHandling();
        }
        else if (const auto& ntmEntryVM = vm.try_as<Editor::NewTabMenuEntryViewModel>())
        {
            selectedNavTag = newTabMenuTag;

            contentFrame().Navigate(xaml_typename<Editor::NewTabMenu>(), winrt::make<NavigateToPageArgs>(_newTabMenuPageVM, *this, elementToFocus));
            _breadcrumbs.Append(winrt::make<Breadcrumb>(box_value(newTabMenuTag), RS_(L"Nav_NewTabMenu/Content"), BreadcrumbSubPage::None));

            if (subPage == BreadcrumbSubPage::None)
            {
                _newTabMenuPageVM.CurrentFolder(nullptr);
            }
            else if (const auto& folderEntryVM = ntmEntryVM.try_as<Editor::FolderEntryViewModel>(); subPage == BreadcrumbSubPage::NewTabMenu_Folder && folderEntryVM)
            {
                // The given ntmEntryVM doesn't exist anymore since the whole tree had to be recreated.
                // Instead, let's look for a match by name and navigate to it.
                if (const auto& folderPath = _newTabMenuPageVM.FindFolderPathByName(folderEntryVM.Name()); folderPath.Size() > 0)
                {
                    for (const auto& step : folderPath)
                    {
                        // Take advantage of the PropertyChanged event to navigate
                        // to the correct folder and build the breadcrumbs as we go
                        _newTabMenuPageVM.CurrentFolder(step);
                    }
                }
                else
                {
                    // If we couldn't find a reasonable match, just go back to the root
                    _newTabMenuPageVM.CurrentFolder(nullptr);
                }
            }
        }
        else if (const auto& extPkgVM = vm.try_as<Editor::ExtensionPackageViewModel>())
        {
            selectedNavTag = extensionsTag;

            contentFrame().Navigate(xaml_typename<Editor::Extensions>(), winrt::make<NavigateToPageArgs>(_extensionsVM, *this, elementToFocus));
            _breadcrumbs.Append(winrt::make<Breadcrumb>(box_value(extensionsTag), RS_(L"Nav_Extensions/Content"), BreadcrumbSubPage::None));

            if (subPage == BreadcrumbSubPage::None)
            {
                _extensionsVM.CurrentExtensionPackage(nullptr);
            }
            else
            {
                bool found = false;
                for (const auto& pkgVM : _extensionsVM.ExtensionPackages())
                {
                    if (pkgVM.Package().Source() == extPkgVM.Package().Source())
                    {
                        // Take advantage of the PropertyChanged event to navigate
                        // to the correct extension package and build the breadcrumbs as we go.
                        const auto wasAlreadyOnExtension = (_extensionsVM.CurrentExtensionPackage() == pkgVM);
                        _extensionsVM.CurrentExtensionPackage(pkgVM);
                        found = true;

                        // If CurrentExtensionPackage was already this extension, PropertyChanged won't fire,
                        // so we add the breadcrumb manually.
                        if (wasAlreadyOnExtension)
                        {
                            _breadcrumbs.Append(winrt::make<Breadcrumb>(box_value(pkgVM), pkgVM.DisplayName(), BreadcrumbSubPage::Extensions_Extension));
                        }
                        break;
                    }
                }
                if (!found)
                {
                    // If we couldn't find a reasonable match, just go back to the root
                    _extensionsVM.CurrentExtensionPackage(nullptr);
                }
            }
        }
        else if (const auto& commandVM = vm.try_as<Editor::CommandViewModel>())
        {
            selectedNavTag = actionsTag;
            const auto boxedActionsTag = box_value(actionsTag);

            _breadcrumbs.Append(winrt::make<Breadcrumb>(boxedActionsTag, RS_(L"Nav_Actions/Content"), BreadcrumbSubPage::None));

            if (subPage == BreadcrumbSubPage::None || !commandVM)
            {
                contentFrame().Navigate(xaml_typename<Editor::Actions>(), winrt::make<NavigateToPageArgs>(_actionsVM, *this, elementToFocus));
                _actionsVM.CurrentCommand(nullptr);
            }
            else
            {
                // Suppress the handler to avoid double-navigation
                _actionsViewModelChangedRevoker.revoke();

                _actionsVM.CurrentCommand(commandVM);
                _actionsVM.CurrentPage(ActionsSubPage::Edit);
                contentFrame().Navigate(xaml_typename<Editor::EditAction>(), winrt::make<NavigateToPageArgs>(commandVM, *this, elementToFocus));
                _breadcrumbs.Append(winrt::make<Breadcrumb>(boxedActionsTag, RS_(L"Nav_EditAction/Content"), BreadcrumbSubPage::Actions_Edit));

                // Re-register the handler for future user-driven changes
                _SetupActionsEventHandling();
            }
        }

        // Select the appropriate nav item
        if (!selectedNavTag.empty())
        {
            _SelectNavItemByTag(selectedNavTag);
        }

        // GitHub style: select this page's own item in the left column (each profile,
        // Defaults and Color schemes have one). The Profiles landing page has none.
        if (_menuItemSource && _settingsUiStyle == Model::SettingsUiStyle::GitHub)
        {
            std::optional<winrt::guid> profileGuid;
            hstring tag;
            if (const auto profile = vm.try_as<Editor::ProfileViewModel>())
            {
                if (profile.IsBaseLayer())
                {
                    tag = globalProfileTag;
                }
                else
                {
                    profileGuid = profile.OriginalProfileGuid();
                }
            }
            else if (vm.try_as<Editor::ColorSchemeViewModel>())
            {
                tag = colorSchemesTag;
            }
            else if (const auto stringTag = vm.try_as<hstring>())
            {
                tag = *stringTag;
            }

            IInspectable match{ nullptr };
            for (const auto& menuItem : _menuItemSource)
            {
                const auto item{ menuItem.try_as<MUX::Controls::NavigationViewItem>() };
                if (!item || item.Visibility() != Visibility::Visible)
                {
                    continue;
                }
                if (profileGuid)
                {
                    if (const auto itemProfile = item.Tag().try_as<Editor::ProfileViewModel>(); itemProfile && itemProfile.OriginalProfileGuid() == *profileGuid)
                    {
                        match = item;
                        break;
                    }
                }
                else if (const auto itemTag = item.Tag().try_as<hstring>(); itemTag && !tag.empty() && *itemTag == tag)
                {
                    match = item;
                    break;
                }
            }
            SettingsNav().SelectedItem(match);
        }
    }

    static std::wstring _readStartPageOverride()
    {
        std::wstring startPage;
        const auto hookFile = std::wstring{ CascadiaSettings::SettingsDirectory() } + L"\\settings-start-page.txt";
        wil::unique_hfile file{ CreateFileW(hookFile.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr) };
        char buffer[64]{};
        DWORD read = 0;
        if (file && ReadFile(file.get(), buffer, sizeof(buffer) - 1, &read, nullptr))
        {
            startPage = til::u8u16(std::string_view{ buffer, read });
            while (!startPage.empty() && iswspace(startPage.back()))
            {
                startPage.pop_back();
            }
        }
        return startPage;
    }

    void MainPage::_updateSaveBar()
    {
        const auto json = _settingsClone.SerializeToJson();
        if (_savedJson.empty())
        {
            _savedJson = json;
        }

        // GitHub style: no Save bar. Save once the settings have stayed the same for one
        // tick of this timer, so a burst of changes (e.g. a NumberBox spin) is one write.
        if (_settingsUiStyle == Model::SettingsUiStyle::GitHub)
        {
            SaveBar().Visibility(Visibility::Collapsed);
            if (json == _savedJson)
            {
                _ClearPendingSave();
            }
            else if (json == _pendingJson && json != _failedJson)
            {
                _saveNow(json);
            }
            else
            {
                _pendingJson = json;
            }
            return;
        }

        SaveBar().Visibility(json == _savedJson ? Visibility::Collapsed : Visibility::Visible);
    }

    // The same write the Save button does (WriteSettingsToDisk replaces settings.json atomically).
    void MainPage::_saveNow(const winrt::hstring& json)
    {
        _settingsClone.LogSettingChanges(false);
        if (!_settingsClone.WriteSettingsToDisk())
        {
            return _SaveFailed(json);
        }
        _DismissSaveFailed();
        _savedJson = json;
        _lastWrittenJson = json;
        _pendingJson = {};
    }

    void MainPage::_flushPendingChanges()
    {
        if (_settingsUiStyle != Model::SettingsUiStyle::GitHub || !_settingsClone)
        {
            return;
        }
        if (const auto json = _settingsClone.SerializeToJson(); !_savedJson.empty() && json != _savedJson)
        {
            _saveNow(json);
        }
    }

    // X button or Esc. Move focus first so a text box commits its value (they bind on
    // LostFocus), then save what's pending and let the host close the sheet.
    void MainPage::_RequestClose()
    {
        SheetCloseButton().Focus(FocusState::Programmatic);
        DispatcherQueue().TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weakThis = get_weak()]() {
            if (const auto self = weakThis.get())
            {
                self->_flushPendingChanges();
                self->_CloseUnlessSaveFailed();
            }
        });
    }

    void MainPage::SheetCloseButton_Click(const IInspectable& /*sender*/, const RoutedEventArgs& /*args*/)
    {
        _RequestClose();
    }

    void MainPage::SaveButton_Click(const IInspectable& /*sender*/, const RoutedEventArgs& /*args*/)
    {
        _settingsClone.LogSettingChanges(false);
        if (!_settingsClone.WriteSettingsToDisk())
        {
            ShowLoadWarningsDialog.raise(*this, _settingsClone.Warnings());
        }
        else
        {
            _savedJson = _settingsClone.SerializeToJson();
            SaveBar().Visibility(Visibility::Collapsed);
        }
    }

    void MainPage::ResetButton_Click(const IInspectable& /*sender*/, const RoutedEventArgs& /*args*/)
    {
        UpdateSettings(_settingsSource, _windowSettingsSource);
    }

    void MainPage::BreadcrumbBar_ItemClicked(const Microsoft::UI::Xaml::Controls::BreadcrumbBar& /*sender*/, const Microsoft::UI::Xaml::Controls::BreadcrumbBarItemClickedEventArgs& args)
    {
        if (gsl::narrow_cast<uint32_t>(args.Index()) < (_breadcrumbs.Size() - 1))
        {
            const auto crumb = args.Item().as<Breadcrumb>();
            _Navigate(crumb->Tag(), crumb->SubPage());
        }
    }

    void MainPage::_InitializeProfilesList()
    {
        const auto& itemSource{ SettingsNav().MenuItemsSource() };
        if (!itemSource)
        {
            // There wasn't a MenuItemsSource set yet? The only way that's
            // possible is if we haven't used
            // _MoveXamlParsedNavItemsIntoItemSource to move the hardcoded menu
            // entries from XAML into our runtime menu item source. Do that now.

            _MoveXamlParsedNavItemsIntoItemSource();
        }

        // Populate the per-profile view models on the Profiles VM. The Profiles landing
        // page (and the search index) read this same list back through the VM.
        const auto& profileVMs = _profilesPageVM.Profiles();
        profileVMs.Clear();
        for (const auto& profile : _settingsClone.AllProfiles())
        {
            if (!profile.Deleted())
            {
                auto profileVM = _viewModelForProfile(profile, _settingsClone, _windowSettingsClone, DispatcherQueue());
                profileVM.SetupAppearances(_colorSchemesPageVM.AllColorSchemes());
                profileVM.DeleteProfileRequested({ this, &MainPage::_DeleteProfile });
                profileVMs.Append(profileVM);
            }
        }

        _UpdateSheetNavItems();
    }

    // GitHub style: the left column follows the Copilot app's settings. Color schemes joins
    // the top group, and Profiles becomes a section label (with an add button) over
    // Defaults and one item per profile, each with its own icon.
    void MainPage::_UpdateSheetNavItems()
    {
        if (!_menuItemSource)
        {
            return;
        }
        static constexpr std::wstring_view sheetItemName{ L"SettingsSheetNavItem" };
        for (auto i = static_cast<int32_t>(_menuItemSource.Size()) - 1; i >= 0; --i)
        {
            if (const auto element{ _menuItemSource.GetAt(i).try_as<FrameworkElement>() }; element && element.Name() == sheetItemName)
            {
                _menuItemSource.RemoveAt(i);
            }
        }

        const auto sheet = _settingsUiStyle == Model::SettingsUiStyle::GitHub;
        ProfilesNavItem().Visibility(sheet ? Visibility::Collapsed : Visibility::Visible);
        if (!sheet)
        {
            _UpdateSheetNavIcons();
            return;
        }

        const auto indexOfTag = [&](const std::wstring_view tag) {
            for (uint32_t i = 0; i < _menuItemSource.Size(); ++i)
            {
                if (const auto item{ _menuItemSource.GetAt(i).try_as<MUX::Controls::NavigationViewItem>() })
                {
                    if (const auto itemTag{ item.Tag().try_as<hstring>() }; itemTag && *itemTag == tag)
                    {
                        return i;
                    }
                }
            }
            return _menuItemSource.Size();
        };
        const auto makeItem = [](const hstring& label, const IInspectable& tag, const MUX::Controls::IconElement& icon) {
            MUX::Controls::NavigationViewItem item;
            item.Name(sheetItemName);
            item.Content(box_value(label));
            item.Tag(tag);
            item.Icon(icon);
            WUX::Controls::ToolTipService::SetToolTip(item, box_value(label));
            return item;
        };

        if (const auto at = indexOfTag(globalAppearanceTag); at < _menuItemSource.Size())
        {
            _menuItemSource.InsertAt(at + 1, makeItem(RS_(L"Nav_ColorSchemes/Content"), box_value(colorSchemesTag), _fontIconForNavTag(colorSchemesTag)));
        }

        auto index = indexOfTag(profilesTag);
        if (index == _menuItemSource.Size())
        {
            _UpdateSheetNavIcons();
            return;
        }

        MUX::Controls::NavigationViewItemHeader header;
        header.Name(sheetItemName);
        header.Style(Resources().Lookup(box_value(L"GitHubNavigationViewItemHeaderStyle")).as<WUX::Style>());
        header.Content(_MakeSheetProfilesHeader());
        _menuItemSource.InsertAt(++index, header);
        _menuItemSource.InsertAt(++index, makeItem(RS_(L"Nav_ProfileDefaults/Content"), box_value(globalProfileTag), _fontIconForNavTag(globalProfileTag)));

        for (const auto& profile : _profilesPageVM.Profiles())
        {
            auto item = makeItem(profile.Name(), profile, profile.IconPreview());
            profile.PropertyChanged([weakItem = winrt::make_weak(item)](const IInspectable& sender, const PropertyChangedEventArgs& args) {
                if (const auto navItem = weakItem.get(); navItem && args.PropertyName() == L"Name")
                {
                    const auto name = sender.as<Editor::ProfileViewModel>().Name();
                    navItem.Content(box_value(name));
                    WUX::Controls::ToolTipService::SetToolTip(navItem, box_value(name));
                }
            });
            _menuItemSource.InsertAt(++index, item);
        }
        _UpdateSheetNavIcons();
    }

    // The "Profiles" section label, with a button that adds a profile.
    FrameworkElement MainPage::_MakeSheetProfilesHeader()
    {
        WUX::Controls::Grid grid;
        grid.Margin(ThicknessHelper::FromLengths(0, 12, 0, 2));
        WUX::Controls::ColumnDefinition labelColumn;
        WUX::Controls::ColumnDefinition buttonColumn;
        buttonColumn.Width(GridLengthHelper::Auto());
        grid.ColumnDefinitions().Append(labelColumn);
        grid.ColumnDefinitions().Append(buttonColumn);

        WUX::Controls::TextBlock label;
        label.Text(RS_(L"Nav_Profiles/Content"));
        label.FontSize(12);
        label.Foreground(_sheetNavIconBrush);
        label.VerticalAlignment(VerticalAlignment::Center);
        grid.Children().Append(label);

        WUX::Controls::FontIcon plus;
        plus.Glyph(L"\xE710");
        plus.FontSize(12);
        plus.Foreground(_sheetNavIconBrush);
        WUX::Controls::Button add;
        add.Content(plus);
        add.Width(24);
        add.Height(24);
        add.Padding(ThicknessHelper::FromUniformLength(0));
        add.BorderThickness(ThicknessHelper::FromUniformLength(0));
        add.Background(Media::SolidColorBrush{ winrt::Windows::UI::Color{} });
        add.VerticalAlignment(VerticalAlignment::Center);
        const auto addName = RS_(L"Settings_SheetAddProfile");
        Automation::AutomationProperties::SetName(add, addName);
        Automation::AutomationProperties::SetAutomationId(add, L"SettingsSheetAddProfileButton");
        WUX::Controls::ToolTipService::SetToolTip(add, box_value(addName));
        add.Click([weakThis = get_weak()](auto&&, auto&&) {
            if (const auto self = weakThis.get())
            {
                self->_AddProfileHandler(winrt::guid{});
            }
        });
        WUX::Controls::Grid::SetColumn(add, 1);
        grid.Children().Append(add);
        return grid;
    }

    // GitHub style: nav icons use the secondary text color, like the Copilot app's.
    void MainPage::_UpdateSheetNavIcons()
    {
        const auto sheet = _settingsUiStyle == Model::SettingsUiStyle::GitHub;
        const auto apply = [&](const IInspectable& entry) {
            if (const auto item{ entry.try_as<MUX::Controls::NavigationViewItem>() })
            {
                if (const auto icon{ item.Icon().try_as<WUX::Controls::FontIcon>() })
                {
                    if (sheet)
                    {
                        icon.Foreground(_sheetNavIconBrush);
                    }
                    else
                    {
                        icon.ClearValue(WUX::Controls::IconElement::ForegroundProperty());
                    }
                }
            }
        };
        if (_menuItemSource)
        {
            for (const auto& entry : _menuItemSource)
            {
                apply(entry);
            }
        }
        for (const auto& entry : SettingsNav().FooterMenuItems())
        {
            apply(entry);
        }
    }

    // GitHub style: keep the sheet centered and inside the window at any size. It's at most
    // SettingsSheetMaxWidth wide; the margins around it shrink to 12px in small windows, and
    // a narrow sheet gets a narrower left column so the page keeps room for its rows.
    void MainPage::_UpdateSheetMargins()
    {
        const auto paneLength = winrt::unbox_value_or<double>(Resources().TryLookup(box_value(L"SettingsNavOpenPaneLength")), 280.0);
        if (_settingsUiStyle != Model::SettingsUiStyle::GitHub)
        {
            SheetCard().ClearValue(FrameworkElement::MarginProperty());
            if (SettingsNav().OpenPaneLength() != paneLength)
            {
                SettingsNav().OpenPaneLength(paneLength);
            }
            return;
        }
        static constexpr double minMargin{ 12 };
        const auto maxSheetWidth = SheetCard().MaxWidth();
        const auto width = SheetRoot().ActualWidth();
        const auto height = SheetRoot().ActualHeight();
        const auto horizontal = std::clamp((width - maxSheetWidth) / 2, minMargin, 60.0);
        const auto vertical = height >= 600 ? 40.0 : minMargin;
        SheetCard().Margin(ThicknessHelper::FromLengths(horizontal, vertical, horizontal, vertical));

        const auto sheetWidth = std::min(width - 2 * horizontal, maxSheetWidth);
        const auto sheetPaneLength = sheetWidth > 0 && sheetWidth < 760 ? 220.0 : paneLength;
        if (SettingsNav().OpenPaneLength() != sheetPaneLength)
        {
            SettingsNav().OpenPaneLength(sheetPaneLength);
        }
    }

    // "1.2.3.4", or "Development build" for a build without a version stamp, plus "· Portable".
    hstring MainPage::_SheetVersionText()
    {
        const auto version = CascadiaSettings::ApplicationVersion();
        hstring text = !version.empty() && iswdigit(version[0]) ? version : RS_(L"Settings_SheetDevBuild");
        if (CascadiaSettings::IsPortableMode())
        {
            text = hstring{ RS_fmt(L"Settings_SheetVersionPortable", std::wstring_view{ text }) };
        }
        return text;
    }

    // The GitHub style shows Settings as a sheet: an app header above a compact search box,
    // a Preview pill on Extensions, a close button, and no NEW badge.
    void MainPage::_ApplySheetChrome()
    {
        if (!_defaultSearchTextBoxStyle)
        {
            _defaultSearchTextBoxStyle = SettingsSearchBox().TextBoxStyle();
            _defaultSearchQueryIcon = SettingsSearchBox().QueryIcon();
            _defaultActionsBadge = ActionsNavItem().InfoBadge();
            _defaultCompactPaneLength = SettingsNav().CompactPaneLength();
        }

        const auto sheet = _settingsUiStyle == Model::SettingsUiStyle::GitHub;
        SheetCloseButton().Visibility(sheet ? Visibility::Visible : Visibility::Collapsed);
        _UpdateSheetMargins();
        if (!sheet)
        {
            SettingsNav().PaneHeader(nullptr);
            ExtensionsNavItem().InfoBadge(nullptr);
            ActionsNavItem().InfoBadge(_defaultActionsBadge);
            SettingsSearchBox().TextBoxStyle(_defaultSearchTextBoxStyle);
            SettingsSearchBox().QueryIcon(_defaultSearchQueryIcon);
            SettingsNav().CompactPaneLength(_defaultCompactPaneLength);
            _UpdateSheetNavIcons();
            return;
        }

        SheetPaneHeaderHolder().Content(nullptr);
        SheetAppName().Text(RS_(L"Settings_SheetProductName"));
        SheetAppVersion().Text(_SheetVersionText());
        SettingsNav().PaneHeader(SheetPaneHeader());

        MUX::Controls::InfoBadge previewBadge;
        previewBadge.Style(Resources().Lookup(box_value(L"SettingsSheetPreviewBadgeStyle")).as<WUX::Style>());
        ExtensionsNavItem().InfoBadge(previewBadge);
        ActionsNavItem().InfoBadge(nullptr);

        SettingsSearchBox().TextBoxStyle(Resources().Lookup(box_value(L"GitHubSearchTextBoxStyle")).as<WUX::Style>());
        SettingsSearchBox().QueryIcon(nullptr);
        // A 32px icon column: 16px icons 10px in from the row's left edge.
        SettingsNav().CompactPaneLength(40);
        SaveBar().Visibility(Visibility::Collapsed);
        _UpdateSheetNavIcons();
    }

    // BODGY
    // Does the very wacky business of moving all our MenuItems that we
    // hardcoded in XAML into a runtime MenuItemsSource. We'll then use _that_
    // MenuItemsSource as the source for our nav view entries instead. This
    // lets us hardcode the initial entries in precompiled XAML, but then adjust
    // the items at runtime. Without using a MenuItemsSource, the NavView just
    // crashes when items are removed (see GH#13673)
    void MainPage::_MoveXamlParsedNavItemsIntoItemSource()
    {
        if (SettingsNav().MenuItemsSource())
        {
            // We've already copied over the original items to a source. We can
            // just skip this now.
            return;
        }

        auto menuItems{ SettingsNav().MenuItems() };
        _originalNumItems = menuItems.Size();
        // Remove all the existing items, and move them to a separate vector
        // that we'll use as a MenuItemsSource. By doing this, we avoid a WinUI
        // bug (MUX#6302) where modifying the NavView.Items() directly causes a
        // crash. By leaving these static entries in XAML, we maintain the
        // benefit of instantiating them from the XBF, rather than at runtime.
        //
        // --> Copy it into an STL vector to simplify our code and reduce COM overhead.
        auto original = std::vector<IInspectable>{ _originalNumItems, nullptr };
        menuItems.GetMany(0, original);

        _menuItemSource = winrt::single_threaded_observable_vector<IInspectable>(std::move(original));

        SettingsNav().MenuItemsSource(_menuItemSource);
    }

    void MainPage::_CreateAndNavigateToNewProfile(const Model::Profile& profile)
    {
        const auto newProfile{ profile ? profile : _settingsClone.CreateNewProfile() };
        const auto profileViewModel{ _viewModelForProfile(newProfile, _settingsClone, _windowSettingsClone, DispatcherQueue()) };
        profileViewModel.SetupAppearances(_colorSchemesPageVM.AllColorSchemes());
        profileViewModel.DeleteProfileRequested({ this, &MainPage::_DeleteProfile });

        _profilesPageVM.Profiles().Append(profileViewModel);
        _UpdateSheetNavItems();

        // Select and navigate to the new profile
        _Navigate(profileViewModel);
    }

    void MainPage::_DeleteProfile(const IInspectable /*sender*/, const Editor::DeleteProfileEventArgs& args)
    {
        // Delete profile from settings model
        const auto guid{ args.ProfileGuid() };
        auto profileList{ _settingsClone.AllProfiles() };
        for (uint32_t i = 0; i < profileList.Size(); ++i)
        {
            if (profileList.GetAt(i).Guid() == guid)
            {
                profileList.RemoveAt(i);
                break;
            }
        }

        // Remove the profile VM
        const auto& profileVMs = _profilesPageVM.Profiles();
        for (uint32_t i = 0; i < profileVMs.Size(); ++i)
        {
            if (profileVMs.GetAt(i).OriginalProfileGuid() == guid)
            {
                profileVMs.RemoveAt(i);
                break;
            }
        }

        _UpdateSheetNavItems();

        // Go back to the Profiles landing page
        _Navigate(box_value(profilesTag));
        SettingsMainPage_ScrollViewer().ChangeView(nullptr, 0.0, nullptr);
    }

    IObservableVector<IInspectable> MainPage::Breadcrumbs() noexcept
    {
        return _breadcrumbs;
    }

    void MainPage::_NavigateToProfileHandler(const IInspectable& /*sender*/, winrt::guid profileGuid)
    {
        if (const auto profileVM = _FindProfileViewModelByGuid(profileGuid))
        {
            _Navigate(profileVM);
        }
        // Silently fail if the profile wasn't found
    }

    Editor::ProfileViewModel MainPage::_FindProfileViewModelByGuid(winrt::guid profileGuid) const
    {
        for (const auto& profileVM : _profilesPageVM.Profiles())
        {
            if (profileVM.OriginalProfileGuid() == profileGuid)
            {
                return profileVM;
            }
        }
        return nullptr;
    }

    void MainPage::_NavigateToColorSchemeHandler(const IInspectable& /*sender*/, const IInspectable& /*args*/)
    {
        _Navigate(box_value(hstring{ colorSchemesTag }), BreadcrumbSubPage::ColorSchemes_Edit);
    }

    void MainPage::_AppendProfilesRootCrumb()
    {
        _breadcrumbs.Append(winrt::make<Breadcrumb>(box_value(profilesTag), RS_(L"Nav_Profiles/Content"), BreadcrumbSubPage::None));
    }

    void MainPage::_SelectNavItemByTag(std::wstring_view tag)
    {
        if (!_menuItemSource)
        {
            return;
        }
        for (auto&& menuItem : _menuItemSource)
        {
            if (const auto& navViewItem{ menuItem.try_as<MUX::Controls::NavigationViewItem>() })
            {
                if (const auto& itemTag{ navViewItem.Tag() })
                {
                    if (const auto& stringTag{ itemTag.try_as<hstring>() })
                    {
                        if (*stringTag == tag)
                        {
                            SettingsNav().SelectedItem(navViewItem);
                            return;
                        }
                    }
                }
            }
        }
    }

    void MainPage::_SetupProfilesPageEventHandling()
    {
        _profilesPageVM.OpenDefaultsRequested([this](const auto&, const auto&) {
            _Navigate(box_value(globalProfileTag));
        });
        _profilesPageVM.OpenColorSchemesRequested([this](const auto&, const auto&) {
            _Navigate(box_value(colorSchemesTag));
        });
        _profilesPageVM.AddProfileRequested([this](const auto&, const winrt::guid& sourceProfile) {
            _AddProfileHandler(sourceProfile);
        });
        _profilesPageVM.OpenProfileRequested([this](const auto&, const Editor::ProfileViewModel& profile) {
            _Navigate(profile);
        });
    }

    winrt::Microsoft::UI::Xaml::Media::Brush MainPage::BackgroundBrush()
    {
        if (const auto cardBackground = SheetCard().Background())
        {
            return cardBackground;
        }
        return SettingsNav().Background();
    }

    // If the theme asks for Mica, then drop out our background, so that we
    // can have mica too.
    void MainPage::_UpdateBackgroundForMica()
    {
        // If we're in high contrast mode, don't override the theme.
        if (winrt::Windows::UI::ViewManagement::AccessibilitySettings accessibilitySettings; accessibilitySettings.HighContrast())
        {
            // The GitHub style's nav icons and Profiles label use the system text color.
            _sheetNavIconBrush.Color(winrt::Windows::UI::ViewManagement::UISettings{}.UIElementColor(winrt::Windows::UI::ViewManagement::UIElementType::WindowText));
            return;
        }

        bool isMicaAvailable = false;

        // Check to see if our hosting window supports Mica at all. We'll check
        // to see if the window has Mica enabled - if it does, then we can
        // assume that it supports Mica.
        //
        // We're doing this instead of checking if we're on Windows build 22621
        // or higher.
        if (_hostingHwnd.has_value())
        {
            int attribute = DWMSBT_NONE;
            const auto hr = DwmGetWindowAttribute(*_hostingHwnd, DWMWA_SYSTEMBACKDROP_TYPE, &attribute, sizeof(attribute));
            if (SUCCEEDED(hr))
            {
                isMicaAvailable = attribute == DWMSBT_MAINWINDOW;
            }
        }

        const auto theme = _settingsSource.GlobalSettings().CurrentTheme(_windowSettingsSource);
        const auto hasThemeForSettings{ theme.Settings() != nullptr };
        const auto appTheme = theme.RequestedTheme();
        const auto requestedTheme = (hasThemeForSettings) ? theme.Settings().RequestedTheme() : appTheme;

        RequestedTheme(requestedTheme);

        // GH#19927 - Theme the search box's internal popup so its
        // dropdown matches the app theme instead of the system theme
        _setThemeOnPopups(SettingsSearchBox(), requestedTheme);

        // The GitHub style uses its own solid page color, with or without Mica. It
        // goes on the rounded card, so the nav view itself stays transparent.
        SheetCard().Background(nullptr);
        if (_settingsUiStyle == Model::SettingsUiStyle::GitHub)
        {
            const std::wstring_view themeName{ ActualTheme() == ElementTheme::Light ? L"Light" : L"Dark" };
            for (const auto& dictionary : Resources().MergedDictionaries())
            {
                if (!dictionary.try_as<Editor::SettingsStyleResources>())
                {
                    continue;
                }
                if (const auto iconBrush = _findThemeResource(dictionary, themeName, winrt::box_value(L"GitHubForegroundMutedBrush")).try_as<Media::SolidColorBrush>())
                {
                    _sheetNavIconBrush.Color(iconBrush.Color());
                }
                if (const auto bgColor = _findThemeResource(dictionary, themeName, winrt::box_value(L"SettingsPageBackground")))
                {
                    SheetCard().Background(winrt::WUX::Media::SolidColorBrush(winrt::unbox_value<winrt::Windows::UI::Color>(bgColor)));
                    SettingsNav().Background(winrt::WUX::Media::SolidColorBrush(winrt::Windows::UI::Color{}));
                    return;
                }
            }
        }

        // Mica gets it's appearance from the app's theme, not necessarily the
        // Page's theme. In the case of dark app, light settings, mica will be a
        // dark color, and the text will also be dark, making the UI _very_ hard
        // to read. (and similarly in the inverse situation).
        //
        // To mitigate this, don't set the transparent background in the case
        // that our theme is different than the app's.
        const bool actuallyUseMica = isMicaAvailable && (appTheme == requestedTheme);

        const auto bgKey = (theme.Window() != nullptr && theme.Window().UseMica()) && actuallyUseMica ?
                               L"SettingsPageMicaBackground" :
                               L"SettingsPageBackground";

        // remember to use ThemeLookup to get the actual correct color for the
        // currently requested theme.
        if (const auto bgColor = ThemeLookup(Resources(), requestedTheme, winrt::box_value(bgKey)))
        {
            SettingsNav().Background(winrt::WUX::Media::SolidColorBrush(winrt::unbox_value<winrt::Windows::UI::Color>(bgColor)));
        }
    }

    // Swaps this page's style dictionary when settingsUiStyle changes. Pages are
    // rebuilt by the next navigation, but the nav pane, header and save bar stay
    // alive. A theme round trip makes their {ThemeResource} references look up
    // the tree again, so they pick up the new dictionary without a restart.
    void MainPage::_ApplySettingsUiStyle(Model::SettingsUiStyle style)
    {
        SettingsStyleResources::CurrentStyle(style);
        if (style == _settingsUiStyle)
        {
            return;
        }
        _settingsUiStyle = style;

        const auto merged = Resources().MergedDictionaries();
        for (uint32_t i = 0; i < merged.Size(); ++i)
        {
            if (merged.GetAt(i).try_as<Editor::SettingsStyleResources>())
            {
                merged.SetAt(i, Editor::SettingsStyleResources{});
                break;
            }
        }

        const auto requestedTheme = RequestedTheme();
        RequestedTheme(ActualTheme() == ElementTheme::Dark ? ElementTheme::Light : ElementTheme::Dark);
        RequestedTheme(requestedTheme);

        _ApplySheetChrome();
        _pendingJson = {};
    }

    safe_void_coroutine MainPage::SettingsSearchBox_TextChanged(const AutoSuggestBox& sender, const AutoSuggestBoxTextChangedEventArgs& args)
    {
        if (args.Reason() != AutoSuggestionBoxTextChangeReason::UserInput)
        {
            // Only respond to user input, not programmatic text changes
            co_return;
        }

        // remove leading spaces
        std::wstring queryW{ sender.Text() };
        const auto firstNonSpace{ queryW.find_first_not_of(L' ') };
        if (firstNonSpace == std::wstring::npos)
        {
            // only spaces
            const auto& searchBox = SettingsSearchBox();
            searchBox.ItemsSource(nullptr);
            searchBox.IsSuggestionListOpen(false);
            _highlightedSearchResult = nullptr;
            co_return;
        }

        const hstring sanitizedQuery{ queryW.substr(firstNonSpace) };
        if (sanitizedQuery.empty())
        {
            // empty query
            const auto& searchBox = SettingsSearchBox();
            searchBox.ItemsSource(nullptr);
            searchBox.IsSuggestionListOpen(false);
            _highlightedSearchResult = nullptr;
            co_return;
        }

        if (_currentSearch)
        {
            // a newer search has started, abandon this one
            _currentSearch.Cancel();
            co_return;
        }
        _currentSearch = SearchIndex::Instance().SearchAsync(sanitizedQuery,
                                                             _profilesPageVM.Profiles().GetView(),
                                                             get_self<implementation::NewTabMenuViewModel>(_newTabMenuPageVM)->FolderTreeFlatList().GetView(),
                                                             _colorSchemesPageVM.AllColorSchemes().GetView(),
                                                             _extensionsVM.ExtensionPackages().GetView(),
                                                             _actionsVM.CommandList().GetView());
        const auto results = co_await _currentSearch;
        _currentSearch = nullptr;

        // Update the UI with the results
        const auto& searchBox = SettingsSearchBox();
        _highlightedSearchResult = nullptr;
        searchBox.ItemsSource(results);
        searchBox.IsSuggestionListOpen(true);
    }

    void MainPage::_NavigateToSearchResult(const IInspectable& result)
    {
        const auto searchResult{ result.try_as<Editor::FilteredSearchResult>() };
        if (!searchResult)
        {
            return;
        }

        const auto searchResultImpl{ get_self<implementation::FilteredSearchResult>(searchResult) };
        if (searchResultImpl->IsNoResultsPlaceholder())
        {
            // don't navigate anywhere
            return;
        }

        // Navigate to the target page
        const auto& indexEntry{ searchResultImpl->SearchIndexEntry() };
        const auto navigationArg{ searchResultImpl->NavigationArg() };
        const auto subpage{ indexEntry.Entry->SubPage };
        const hstring elementToFocus{ indexEntry.Entry->ElementName };

        // User explicitly wants to see the unfocused appearance, so create it if it doesn't exist yet.
        if (subpage == BreadcrumbSubPage::Profile_UnfocusedAppearance)
        {
            if (const auto& profileVM{ navigationArg.try_as<Editor::ProfileViewModel>() })
            {
                profileVM.CreateUnfocusedAppearance();
            }
            else if (const auto& navTag{ navigationArg.try_as<hstring>() }; navTag && *navTag == globalProfileTag)
            {
                _LazyLoadProfileDefaultsViewModel();
                _profileDefaultsVM.CreateUnfocusedAppearance();
            }
        }

        // Reset the search box before navigating
        // LOAD-BEARING: closing the suggestion list moves focus back to the search box,
        // which would fight elementToFocus if we navigated first. Since Text() raises
        // TextChanged as a ProgrammaticChange (which is ignored), we have to drop the stale
        // results ourselves. Otherwise, the query button would reuse them on the next click.
        const auto& searchBox{ SettingsSearchBox() };
        searchBox.Text(L"");
        searchBox.ItemsSource(nullptr);
        searchBox.IsSuggestionListOpen(false);
        _highlightedSearchResult = nullptr;

        _Navigate(navigationArg, subpage, elementToFocus);
    }

    void MainPage::SettingsSearchBox_QuerySubmitted(const AutoSuggestBox& sender, const AutoSuggestBoxQuerySubmittedEventArgs& args)
    {
        if (const auto& chosenSuggestion{ args.ChosenSuggestion() })
        {
            _NavigateToSearchResult(chosenSuggestion);
            return;
        }
        else if (_currentSearch)
        {
            // a search for the current query is still running, so the results are stale
            return;
        }
        else if (_highlightedSearchResult)
        {
            // navigate to the suggestion the user highlighted with the arrow keys
            _NavigateToSearchResult(_highlightedSearchResult);
            return;
        }
        else if (const auto& itemsSource{ sender.ItemsSource() })
        {
            if (const auto& results{ itemsSource.try_as<IObservableVector<IInspectable>>() }; results && results.Size() > 0)
            {
                // otherwise, navigate to the top result
                _NavigateToSearchResult(results.GetAt(0));
            }
        }
    }

    void MainPage::SettingsSearchBox_SuggestionChosen(const AutoSuggestBox&, const AutoSuggestBoxSuggestionChosenEventArgs& args)
    {
        // Don't navigate on arrow keys
        // Handle Enter/Click with QuerySubmitted() to instead
        // AutoSuggestBox will pass the chosen item to QuerySubmitted() via args.ChosenSuggestion().
        // Just record the highlighted suggestion so that the query button can navigate to it.
        _highlightedSearchResult = args.SelectedItem();
    }

    safe_void_coroutine MainPage::_UpdateSearchIndex()
    {
        auto weakThis = get_weak();

        co_await winrt::resume_background();

        if (auto strongThis = weakThis.get())
        {
            if (strongThis->_currentSearch && strongThis->_currentSearch.Status() == AsyncStatus::Started)
            {
                strongThis->_currentSearch.Cancel();
            }
            SearchIndex::Instance().Reset();
        }
    }

    // GitHub style: Esc works like X (it saves, then closes the sheet), except
    // where a control owns it. A control owns Esc by handling it: the scheme
    // NameBox reverts the name, KeyChordListener records Esc as a key, an
    // open ComboBox closes its dropdown. So the sheet closes from the
    // constructor's KeyDown handler, after the focused control had its turn,
    // and only if nothing handled the key. An IME composition keeps Esc too:
    // the IME takes the key, so it never arrives here as Escape.
    // The exception is AutoSuggestBox: it marks Esc handled even with its
    // suggestion list closed, when it does nothing with it. With focus in one
    // and its list closed, the page takes Esc first, here in PreviewKeyDown.
    // Only the box's own list counts, not any popup that happens to be open:
    // a stale one would leave Esc doing nothing.
    void MainPage::_HookEscapeToClose()
    {
        PreviewKeyDown([weakThis = get_weak()](auto&&, const Input::KeyRoutedEventArgs& args) {
            const auto self = weakThis.get();
            if (!self || args.Key() != VirtualKey::Escape || self->_settingsUiStyle != Model::SettingsUiStyle::GitHub)
            {
                return;
            }
            if (const auto box = self->_FocusedAutoSuggestBox(); box && !box.IsSuggestionListOpen() && !SuggestBoxHasDraft(box)) // a box holding typed text takes Esc to drop it (#46)
            {
                args.Handled(true);
                self->_RequestClose();
            }
        });
    }

    // The AutoSuggestBox on this page that has keyboard focus (in its text
    // box, usually), if any: the search box, font face, icon and shortcut
    // action boxes.
    winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox MainPage::_FocusedAutoSuggestBox()
    {
        const auto root = XamlRoot();
        if (!root)
        {
            return nullptr;
        }
        const IInspectable page{ *this };
        for (auto node = Input::FocusManager::GetFocusedElement(root).try_as<DependencyObject>(); node;
             node = winrt::Microsoft::UI::Xaml::Media::VisualTreeHelper::GetParent(node))
        {
            if (const auto box = node.try_as<winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox>())
            {
                return box;
            }
            if (node == page)
            {
                break;
            }
        }
        return nullptr;
    }

    // #34: the save didn't land (another program kept settings.json open through the model's
    // retries). Keep the change pending and say so without blocking. The timer doesn't retry
    // this same state on every tick: Retry, the next change, or closing the sheet tries again.
    void MainPage::_SaveFailed(const winrt::hstring& json)
    {
        _failedJson = json;
        _pendingJson = {};
        SaveFailedBar().IsOpen(true);
    }

    void MainPage::_DismissSaveFailed()
    {
        _failedJson = {};
        _closeDespiteFailedSave = false;
        SaveFailedBar().IsOpen(false);
    }

    // Nothing left to save: the settings match what's on disk (again).
    void MainPage::_ClearPendingSave()
    {
        _pendingJson = {};
        if (!_failedJson.empty())
        {
            _DismissSaveFailed();
        }
    }

    void MainPage::SaveFailedRetry_Click(const IInspectable& /*sender*/, const RoutedEventArgs& /*args*/)
    {
        _saveNow(_settingsClone.SerializeToJson());
    }

    // While the last save has failed, the first X or Esc keeps the sheet open on its message;
    // closing again closes anyway, and the change waits for the next sheet (#38, file end).
    void MainPage::_CloseUnlessSaveFailed()
    {
        if (SaveFailedBar().IsOpen() && !_closeDespiteFailedSave)
        {
            _closeDespiteFailedSave = true;
            return;
        }
        CloseRequested.raise(*this, nullptr);
    }

    // #38: a GitHub-style change whose save still hadn't landed when the sheet closed. It waits
    // for the next sheet (in any window), which opens with the change and saves it the usual way;
    // if the file is still held, that shows "Couldn't save settings" again. If settings.json was
    // changed in the meantime (by anyone), the newer file wins and the waiting change is dropped.
    namespace
    {
        struct StashedSave
        {
            Model::CascadiaSettings settings{ nullptr };
            winrt::hstring sourceJson; // the loaded settings it was edited from
            winrt::hstring savedJson; // the sheet's _savedJson: the change is everything since
        };
        std::mutex s_stashLock;
        // Never destroyed: releasing a WinRT object while the process unloads its DLLs isn't safe.
        StashedSave& s_stash = *new StashedSave{};
    }

    void MainPage::_FlushOrStashUnsaved()
    {
        _flushPendingChanges();
        if (_failedJson.empty() || !_settingsClone || !_settingsSource || _settingsClone.SerializeToJson() == _savedJson)
        {
            return;
        }
        StashedSave stash{ _settingsClone.Copy(), _settingsSource.SerializeToJson(), _savedJson };
        const std::scoped_lock lock{ s_stashLock };
        s_stash = std::move(stash);
    }

    // Runs in the constructor's initializer list, before anything uses _settingsClone.
    Model::CascadiaSettings MainPage::_TakeStashedSave(const Model::CascadiaSettings& settings)
    {
        StashedSave stash;
        {
            const std::scoped_lock lock{ s_stashLock };
            stash = std::exchange(s_stash, {});
        }
        if (stash.settings && stash.sourceJson == settings.SerializeToJson())
        {
            _stashedSavedJson = stash.savedJson;
            return stash.settings;
        }
        return settings.Copy();
    }
}
