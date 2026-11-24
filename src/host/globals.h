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
#include "inproc/InprocConpty.h"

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

    // In-process direct-write prototype: when set, client WriteConsole text goes straight to the terminal through
    // these callbacks (no pipe), and conhost parses it only later, when replaying its log (see _stream.cpp).
    void* inprocSinkContext = nullptr;
    void(CALLBACK* inprocSinkUtf16)(void* context, const wchar_t* text, size_t length) = nullptr;
    void(CALLBACK* inprocSinkUtf8)(void* context, const char* text, size_t length) = nullptr;
    // Set by the first direct write: replays pending direct text into conhost (callable from libs without host code).
    void (*inprocCoherenceSync)() noexcept = nullptr;
    // True while that replay runs: conhost must not repeat side effects the terminal already performed.
    bool inprocReplaying = false;
    // Lazy coherence (v4). Called WITHOUT the console lock at the top of IoSorter/ApiSorter: makes conhost coherent
    // (needsCoherence) or bounds the log, preferably from a terminal snapshot instead of parsing (see _stream.cpp).
    void (*inprocCoherenceCompact)(bool needsCoherence) noexcept = nullptr;
    // Marks conhost's buffer as possibly different from the terminal's (conhost is about to mutate it on its own).
    void (*inprocCoherenceInvalidate)() noexcept = nullptr;
    // Bumped (under the console lock) by everything that can change conhost's buffer or send output to the terminal.
    // Lazy coherence compares it across its unlocked snapshot request, to never apply a stale snapshot.
    uint64_t inprocGeneration = 0;
    // Set by InprocConptySetSnapshotProvider, before the console starts.
    void* inprocSnapshotContext = nullptr;
    PFN_InprocConptySnapshotProvider inprocSnapshotProvider = nullptr;
    // Set by InprocConptySetStatsBlock, before the console starts.
    volatile LONG64* inprocStatsBlock = nullptr;
    UINT32 inprocStatsCount = 0;

private:
    CONSOLE_INFORMATION ciConsoleInformation;
    ApiRoutines defaultApiRoutines;
};
