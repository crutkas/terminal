/*++
Copyright (c) Microsoft Corporation
Licensed under the MIT license.

Module Name:
- globals.h

Abstract:
- This module contains the global variables used by the console server DLL.

Author:
- Jerry Shea (jerrysh) 21-Sep-1993

Revision History:
- Modified to reduce globals over Console V2 project (MiNiksa/PaulCam, 2014)
--*/

#pragma once

#include "AccessibilityNotifier.h"
#include "ApiRoutines.h"
#include "ConsoleArguments.hpp"
#include "selection.hpp"
#include "server.h"

#include "../propslib/DelegationConfig.hpp"
#include "../renderer/base/Renderer.hpp"
#include "../server/DeviceComm.h"
#include "../tsf/Handle.h"

#include <TraceLoggingProvider.h>
TRACELOGGING_DECLARE_PROVIDER(g_hConhostV2EventTraceProvider);

class Globals
{
public:
    Globals();

    UINT uiOEMCP = GetOEMCP();
    UINT uiWindowsCP = GetACP();
    HINSTANCE hInstance;
    UINT uiDialogBoxCount;

    ConsoleArguments launchArgs;

    CONSOLE_INFORMATION& getConsoleInformation();

    IDeviceComm* pDeviceComm{ nullptr };

    wil::unique_event_nothrow hInputEvent;

    int sVerticalScrollSize;
    int sHorizontalScrollSize;

    int dpi = USER_DEFAULT_SCREEN_DPI;
    ULONG cursorPixelWidth = 1;

    NTSTATUS ntstatusConsoleInputInitStatus;
    wil::unique_event_nothrow hConsoleInputInitEvent;
    DWORD dwInputThreadId;

    std::vector<wchar_t> WordDelimiters;
    Microsoft::Console::Render::Renderer* pRender;
    Microsoft::Console::TSF::Handle tsf;
    Microsoft::Console::AccessibilityNotifier accessibilityNotifier;

    bool IsHeadless() const;

    IApiRoutines* api;

    bool handoffTarget = false;

    DelegationConfig::DelegationPair delegationPair;
    wil::unique_hfile handoffInboxConsoleHandle;
    wil::unique_threadpool_wait handoffInboxConsoleExitWait;
    bool defaultTerminalMarkerCheckRequired = false;

    // In-process ConPTY (GH#14000 prototype). When the host runs as a DLL inside the terminal,
    // RundownAndExit must not call ExitProcess. inprocRundown replaces it (and never returns).
    void (*inprocRundown)(HRESULT) = nullptr;
    std::atomic<bool> inprocExiting{ false };
    DWORD ioThreadId = 0;

    // In-process direct-write prototype: when set, VT output goes straight to the terminal through
    // these callbacks (no pipe), and WriteCharsVT skips conhost's own parse (see _stream.cpp).
    void* inprocSinkContext = nullptr;
    void(CALLBACK* inprocSinkUtf16)(void* context, const wchar_t* text, size_t length) = nullptr;
    void(CALLBACK* inprocSinkUtf8)(void* context, const char* text, size_t length) = nullptr;

private:
    CONSOLE_INFORMATION ciConsoleInformation;
    ApiRoutines defaultApiRoutines;
};
