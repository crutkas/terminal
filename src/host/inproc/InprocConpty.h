// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.
//
// In-process ConPTY (GH#14000, milestone 1 prototype).
//
// OpenConsoleInproc.dll is conhost's real host/server (the same hostlib that OpenConsole.exe links),
// built as a DLL so a terminal can run the console server on its own threads instead of spawning
// OpenConsole.exe. It speaks exactly the ConPTY protocol over the caller's pipes, so the terminal's
// existing ConPTY plumbing (output thread, input writes, resize/clear/show-hide signals) is unchanged.
//
// conhost keeps process-global state, so one loaded module instance hosts exactly ONE session.
// To host more sessions, load a uniquely named copy of the DLL per session (never FreeLibrary it).
//
// NOTE: this talks to the console driver (condrv) directly, which is not a documented public API.

#pragma once

#include <windows.h>

// Starts a console server inside the calling process.
// - size, hInput, hOutput, dwFlags: as for ConptyCreatePseudoConsole (the handles are duplicated).
// - phReference: \Reference handle; close it (ConptyReleasePseudoConsole) once the client is launched.
// - phSignal: write end of the ConPTY signal pipe (resize, clear, show/hide, reparent; close = hang up).
// - phExited: event signaled once the session has fully run down and the DLL's pipe output is detached.
// The three returned handles map 1:1 onto ConptyPackPseudoConsole(hExited, hReference, hSignal, &hpc).
// The client is attached with PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE on that HPCON, like any ConPTY.
typedef HRESULT(WINAPI* PFN_InprocConptyStart)(COORD size, HANDLE hInput, HANDLE hOutput, DWORD dwFlags, HANDLE* phReference, HANDLE* phSignal, HANDLE* phExited);

#define INPROC_CONPTY_DLL_NAME L"OpenConsoleInproc.dll"
#define INPROC_CONPTY_START_EXPORT "InprocConptyStart"

// Direct-write prototype (opt-in): call BEFORE InprocConptyStart. All terminal-bound output is then
// delivered through these callbacks on conhost's threads (with the console lock held) instead of the
// output pipe, and WriteConsole text is handed over as UTF-16 WITHOUT conhost parsing it first.
// conhost's own buffer is no longer updated by WriteConsole, so buffer read-back APIs return stale data.
typedef void(CALLBACK* PFN_InprocConptySinkUtf16)(void* context, const wchar_t* text, size_t length);
typedef void(CALLBACK* PFN_InprocConptySinkUtf8)(void* context, const char* text, size_t length);
typedef HRESULT(WINAPI* PFN_InprocConptySetOutputSink)(void* context, PFN_InprocConptySinkUtf16 utf16, PFN_InprocConptySinkUtf8 utf8);

#define INPROC_CONPTY_SET_OUTPUT_SINK_EXPORT "InprocConptySetOutputSink"