// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

// Fast path for C++/WinRT activation in the packaged Terminal.
//
// A runtime class's factory is normally looked up through combase (RoGetActivationFactory): the package
// catalog, registration and refresh checks. On a cold start that was ~0.3-0.7 ms per class and module, ~45 ms
// on the UI thread before the window is shown, even for classes that had been looked up before. For classes
// whose DLL is known and already loaded (our own namespaces, and the Windows App SDK classes startup uses),
// this calls that DLL's DllGetActivationFactory export directly, which is what combase ends up calling too.
// Any other class, and any failure, takes exactly C++/WinRT's own path (see regularPath).
//
// C++/WinRT's winrt_activation_handler is a separate variable in every module, so each module calls
// Install() once at load (its DllMain, or a static initializer in the exe). Packaged processes only;
// WT_ACTIVATION_FAST_PATH=0 turns it off. With WT_STARTUP_TRACE and WT_STARTUP_TRACE_ACT=1 set, every class is
// marked with the path it took (actFast/actUnmapped/actNotLoaded/actMiss:<class>).
#pragma once

#include <algorithm>
#include <atomic>
#include <iterator>
#include <string>
#include <string_view>

#include <appmodel.h>
#include <StartupTrace.h>

namespace Microsoft::Terminal::ActivationFastPath
{
    namespace details
    {
        enum class Dll : uint8_t
        {
            TerminalApp,
            Microsoft_Terminal_Control,
            Microsoft_Terminal_Settings_Model,
            Microsoft_Terminal_Settings_Editor,
            TerminalConnection,
            Microsoft_Terminal_UI,
            Microsoft_Terminal_UI_Markdown,
            Microsoft_UI_Xaml,
            Microsoft_UI_Xaml_Controls,
            CoreMessagingXP,
            Microsoft_UI,
            Microsoft_UI_Input,
            dcompi,
            Microsoft_Windows_ApplicationModel_Resources,
            Count,
        };

        inline constexpr const wchar_t* dllNames[]{
            L"TerminalApp.dll",
            L"Microsoft.Terminal.Control.dll",
            L"Microsoft.Terminal.Settings.Model.dll",
            L"Microsoft.Terminal.Settings.Editor.dll",
            L"TerminalConnection.dll",
            L"Microsoft.Terminal.UI.dll",
            L"Microsoft.Terminal.UI.Markdown.dll",
            L"Microsoft.UI.Xaml.dll",
            L"Microsoft.UI.Xaml.Controls.dll",
            L"CoreMessagingXP.dll",
            L"Microsoft.UI.dll",
            L"Microsoft.UI.Input.dll",
            L"dcompi.dll",
            L"Microsoft.Windows.ApplicationModel.Resources.dll",
        };
        static_assert(std::size(dllNames) == static_cast<size_t>(Dll::Count));

        struct Entry
        {
            std::wstring_view name;
            Dll dll;
        };

        // Our package's classes by namespace: per AppxManifest.xml each namespace is implemented by exactly one DLL.
        inline constexpr Entry namespaces[]{
            { L"TerminalApp", Dll::TerminalApp },
            { L"Microsoft.Terminal.Control", Dll::Microsoft_Terminal_Control },
            { L"Microsoft.Terminal.Settings.Model", Dll::Microsoft_Terminal_Settings_Model },
            { L"Microsoft.Terminal.Settings.Editor", Dll::Microsoft_Terminal_Settings_Editor },
            { L"Microsoft.Terminal.TerminalConnection", Dll::TerminalConnection },
            { L"Microsoft.Terminal.UI", Dll::Microsoft_Terminal_UI },
            { L"Microsoft.Terminal.UI.Markdown", Dll::Microsoft_Terminal_UI_Markdown },
        };

        // The Windows App SDK classes our modules activate during startup (from cold-start profiles), with the DLL the
        // Microsoft.WindowsAppRuntime.2 framework package registers each in. In ordinal order, for binary search.
        // Should a later Windows App SDK move a class, the old DLL's DllGetActivationFactory fails and the class
        // takes the regular path.
        inline constexpr Entry classes[]{
            { L"Microsoft.UI.Composition.CompositionPath", Dll::dcompi },
            { L"Microsoft.UI.Content.ContentCoordinateConverter", Dll::Microsoft_UI_Input },
            { L"Microsoft.UI.Dispatching.DispatcherQueue", Dll::CoreMessagingXP },
            { L"Microsoft.UI.Dispatching.DispatcherQueueController", Dll::CoreMessagingXP },
            { L"Microsoft.UI.Input.InputNonClientPointerSource", Dll::Microsoft_UI_Input },
            { L"Microsoft.UI.System.ThemeSettings", Dll::Microsoft_UI },
            { L"Microsoft.UI.Xaml.Application", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Automation.AutomationProperties", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.Border", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.CommandBarFlyout", Dll::Microsoft_UI_Xaml_Controls },
            { L"Microsoft.UI.Xaml.Controls.ContentPresenter", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.FontIcon", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.FontIconSource", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.Grid", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.MenuFlyout", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.MenuFlyoutItem", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.MenuFlyoutSeparator", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.MenuFlyoutSubItem", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.Page", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.Panel", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.Primitives.TabViewListView", Dll::Microsoft_UI_Xaml_Controls },
            { L"Microsoft.UI.Xaml.Controls.RowDefinition", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.SplitButton", Dll::Microsoft_UI_Xaml_Controls },
            { L"Microsoft.UI.Xaml.Controls.StackPanel", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.TabView", Dll::Microsoft_UI_Xaml_Controls },
            { L"Microsoft.UI.Xaml.Controls.TabViewItem", Dll::Microsoft_UI_Xaml_Controls },
            { L"Microsoft.UI.Xaml.Controls.TextBlock", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.ToolTip", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.ToolTipService", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.UserControl", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Controls.XamlControlsResources", Dll::Microsoft_UI_Xaml_Controls },
            { L"Microsoft.UI.Xaml.Data.PropertyChangedEventArgs", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.DependencyProperty", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Documents.LineBreak", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Documents.Run", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.GridLengthHelper", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Hosting.DesktopWindowXamlSource", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Hosting.ElementCompositionPreview", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Hosting.WindowsXamlManager", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Media.Animation.Timeline", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Media.CompositionTarget", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Media.FontFamily", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Media.Imaging.WriteableBitmap", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Media.ScaleTransform", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Media.SolidColorBrush", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Media.VisualTreeHelper", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.Media.XamlLight", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.PropertyMetadata", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.ResourceDictionary", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.VisualStateManager", Dll::Microsoft_UI_Xaml },
            { L"Microsoft.UI.Xaml.XamlTypeInfo.XamlControlsXamlMetaDataProvider", Dll::Microsoft_UI_Xaml_Controls },
            { L"Microsoft.Windows.ApplicationModel.Resources.ResourceManager", Dll::Microsoft_Windows_ApplicationModel_Resources },
        };

        inline Dll find(const std::wstring_view cls) noexcept
        {
            const auto dot = cls.rfind(L'.');
            if (dot == std::wstring_view::npos)
            {
                return Dll::Count;
            }
            const auto ns = cls.substr(0, dot);
            for (const auto& e : namespaces)
            {
                if (e.name == ns)
                {
                    return e.dll;
                }
            }
            const auto it = std::lower_bound(std::begin(classes), std::end(classes), cls, [](const Entry& e, const std::wstring_view v) noexcept { return e.name < v; });
            return it != std::end(classes) && it->name == cls ? it->dll : Dll::Count;
        }

        using DllGetActivationFactoryFn = std::int32_t(__stdcall*)(void* classId, void** factory);

        // The DLL's DllGetActivationFactory, if the DLL is loaded. A DLL that isn't loaded yet is left to combase, so
        // which file gets loaded is always decided the regular way. The reference taken here keeps it loaded.
        inline DllGetActivationFactoryFn entryPoint(const Dll dll) noexcept
        {
            static std::atomic<DllGetActivationFactoryFn> cache[static_cast<size_t>(Dll::Count)]{};
            auto& slot = cache[static_cast<size_t>(dll)];
            if (const auto fn = slot.load(std::memory_order_acquire))
            {
                return fn;
            }
            HMODULE module = nullptr;
            if (!GetModuleHandleExW(0, dllNames[static_cast<size_t>(dll)], &module))
            {
                return nullptr;
            }
            const auto fn = reinterpret_cast<DllGetActivationFactoryFn>(GetProcAddress(module, "DllGetActivationFactory"));
            DllGetActivationFactoryFn expected = nullptr;
            if (!fn || !slot.compare_exchange_strong(expected, fn, std::memory_order_acq_rel))
            {
                // No export, or another thread got there first (its reference keeps the DLL loaded).
                FreeLibrary(module);
                return fn ? expected : nullptr;
            }
            return fn;
        }

        inline bool traceAct() noexcept
        {
            static const bool on = [] {
                wchar_t v[4]{};
                return GetEnvironmentVariableW(L"WT_STARTUP_TRACE_ACT", &v[0], 4) == 1 && v[0] == L'1';
            }();
            return on;
        }

        inline void mark(const char* what, const std::wstring_view cls) noexcept
        {
            if (!traceAct() || ::Microsoft::Console::Utils::StartupTrace::File() == INVALID_HANDLE_VALUE)
            {
                return;
            }
            char buf[128];
            size_t n = 0;
            for (auto p = what; *p && n < sizeof(buf) - 1; ++p)
            {
                buf[n++] = *p;
            }
            for (const auto ch : cls)
            {
                if (n >= sizeof(buf) - 1)
                {
                    break;
                }
                buf[n++] = ch < 0x80 ? static_cast<char>(ch) : '?';
            }
            buf[n] = 0;
            WT_STARTUP_MARK(&buf[0]);
        }

        // What C++/WinRT does when no handler is set (winrt::impl::get_runtime_activation_factory_impl), unchanged:
        // RoGetActivationFactory, retried once in the MTA if COM isn't initialized, then the namespace DLL fallback.
        inline std::int32_t regularPath(void* classId, const winrt::guid& iid, void** factory) noexcept
        {
            const auto& name = *reinterpret_cast<const winrt::hstring*>(&classId);
            winrt::hresult hr = WINRT_IMPL_RoGetActivationFactory(classId, iid, factory);

            if (hr == winrt::impl::error_not_initialized)
            {
                const auto usage = reinterpret_cast<std::int32_t(__stdcall*)(void** cookie) noexcept>(WINRT_IMPL_GetProcAddress(winrt::impl::load_library(L"combase.dll"), "CoIncrementMTAUsage"));
                if (!usage)
                {
                    return hr;
                }
                void* cookie;
                usage(&cookie);
                hr = WINRT_IMPL_RoGetActivationFactory(classId, iid, factory);
            }

            if (hr == 0)
            {
                return 0;
            }

            winrt::com_ptr<winrt::impl::IErrorInfo> error_info;
            WINRT_IMPL_GetErrorInfo(0, error_info.put_void());

            std::wstring path{ static_cast<std::wstring_view>(name) };
            std::size_t count{};
            const auto sameAsIActivationFactory = iid == winrt::guid_of<winrt::Windows::Foundation::IActivationFactory>();

            while (std::wstring::npos != (count = path.rfind('.')))
            {
                path.resize(count);
                path += L".dll";
                winrt::impl::library_handle library(winrt::impl::load_library(path.c_str()));
                path.resize(path.size() - 4);

                if (!library)
                {
                    continue;
                }

                const auto library_call = reinterpret_cast<std::int32_t(__stdcall*)(void* classId, void** factory)>(WINRT_IMPL_GetProcAddress(library.get(), "DllGetActivationFactory"));

                if (!library_call)
                {
                    continue;
                }

                winrt::com_ptr<winrt::impl::abi_t<winrt::Windows::Foundation::IActivationFactory>> library_factory;

                if (0 != library_call(classId, library_factory.put_void()))
                {
                    continue;
                }

                if (sameAsIActivationFactory)
                {
                    *factory = library_factory.detach();
                    library.detach();
                    return 0;
                }
                else if (0 == library_factory.as(iid, factory))
                {
                    library.detach();
                    return 0;
                }
            }

            WINRT_IMPL_SetErrorInfo(0, error_info.get());
            return hr;
        }

        inline std::int32_t __stdcall handler(void* classId, const winrt::guid& iid, void** factory) noexcept
        {
            const std::wstring_view cls{ *reinterpret_cast<const winrt::hstring*>(&classId) };
            if (const auto dll = find(cls); dll != Dll::Count)
            {
                if (const auto get = entryPoint(dll))
                {
                    void* raw = nullptr;
                    if (get(classId, &raw) == 0 && raw)
                    {
                        const auto unknown = static_cast<::IUnknown*>(raw);
                        const auto hr = unknown->QueryInterface(reinterpret_cast<const GUID&>(iid), factory);
                        unknown->Release();
                        if (hr == S_OK)
                        {
                            mark("actFast:", cls);
                            return 0;
                        }
                    }
                    mark("actMiss:", cls);
                }
                else
                {
                    mark("actNotLoaded:", cls);
                }
            }
            else
            {
                mark("actUnmapped:", cls);
            }
            return regularPath(classId, iid, factory);
        }
    }

    // Installs the fast path for the calling module. Call once, before the module activates any class.
    inline void Install() noexcept
    {
        UINT32 length = 0;
        if (GetCurrentPackageFullName(&length, nullptr) != ERROR_INSUFFICIENT_BUFFER)
        {
            return;
        }
        wchar_t v[4]{};
        if (GetEnvironmentVariableW(L"WT_ACTIVATION_FAST_PATH", &v[0], 4) == 1 && v[0] == L'0')
        {
            return;
        }
        winrt_activation_handler = &details::handler;
    }
}
