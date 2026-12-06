// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "WindowEmperor.h"

// Self-contained portable builds only (WTSelfContained, see common.nugetversions.props): the Windows App SDK runtime ships
// next to WindowsTerminal.exe and this exe's manifest declares its WinRT classes (reg-free WinRT), so there is no framework
// package to bootstrap. Loading Microsoft.WindowsAppRuntime.dll before the first activation installs the runtime's undocked
// reg-free WinRT support, which Windows 10 1809 (Server 2019) needs because it can't activate classes from a manifest itself.
// Same call site and fail-closed behavior as the framework-dependent bootstrap in WindowEmperor.cpp.
void ensureWindowsAppRuntimeForUnpackagedRun()
{
    const auto self = wil::GetModuleFileNameW<std::wstring>(nullptr);
    const auto path = self.substr(0, self.find_last_of(L'\\') + 1) + L"Microsoft.WindowsAppRuntime.dll";
    if (!LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH))
    {
        const auto hr = HRESULT_FROM_WIN32(GetLastError());
        LOG_HR_MSG(hr, "The app-local Windows App SDK runtime failed to load");
        ExitProcess(static_cast<UINT>(hr));
    }
}
