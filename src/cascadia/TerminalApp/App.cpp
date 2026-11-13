// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "App.h"
#include "App.g.cpp"
#include "AppLogic.h"

using namespace winrt;
using namespace winrt::Windows::ApplicationModel::Activation;
using namespace winrt::Windows::Foundation;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml::Navigation;

namespace xaml = ::winrt::Microsoft::UI::Xaml;

namespace winrt::TerminalApp::implementation
{
    App::App()
    {
        // Parse settings on a background thread while XAML initializes below.
        implementation::AppLogic::StartSettingsPrefetch();

        Initialize();

        // WinUI 3 does not auto-load App.xaml (which merges XamlControlsResources
        // and our app-wide styles); every page's StaticResource lookups depend on it.
        InitializeComponent();
        // Disable XAML's automatic backplating of text when in High Contrast
        // mode: we want full control of and responsibility for the foreground
        // and background colors that we draw in XAML.
        HighContrastAdjustment(::winrt::Microsoft::UI::Xaml::ApplicationHighContrastAdjustment::None);
    }

    void App::Initialize()
    {
        // LOAD BEARING
        AddOtherProvider(winrt::Microsoft::Terminal::Control::XamlMetaDataProvider{});
        AddOtherProvider(winrt::Microsoft::UI::Xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider{});

        // The host (WindowEmperor) creates the WinAppSDK and system
        // DispatcherQueues on this thread before constructing App.
        _windowsXamlManager = xaml::Hosting::WindowsXamlManager::InitializeForCurrentThread();
    }

    winrt::TerminalApp::AppLogic App::Logic()
    {
        static winrt::TerminalApp::AppLogic logic;
        return logic;
    }

    /// <summary>
    /// Invoked when the application is launched normally by the end user.  Other entry points
    /// will be used such as when the application is launched to open a specific file.
    /// </summary>
    /// <param name="e">Details about the launch request and process.</param>
    void App::OnLaunched(const winrt::Microsoft::UI::Xaml::LaunchActivatedEventArgs& /*e*/)
    {
        // We used to support a pure UWP version of the Terminal. This method
        // was only ever used to do UWP-specific setup of our App.
    }

    void App::PrepareForSettingsUI()
    {
        if (!std::exchange(_preparedForSettingsUI, true))
        {
            AddOtherProvider(winrt::Microsoft::Terminal::Settings::Editor::XamlMetaDataProvider{});
        }
    }
}
