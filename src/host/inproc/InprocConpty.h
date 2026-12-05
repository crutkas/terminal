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

// Lazy readback coherence (direct-write prototype, optional). conhost keeps the text it handed over
// unparsed and only applies it when an API depends on its own buffer. To bound that work for write-only
// workloads it may, at a point where it holds no locks, ask the terminal for its visible viewport and
// adopt it instead of parsing. Everything is plain data; buffer types never cross the module boundary.
// Attribute blobs use the explicit 18-byte .138 TextAttribute legacy encoding, zero-padded to 24 bytes.
// Native TextAttribute storage may differ; conhost refuses snapshots whose attributeSize or version differs.
#define INPROC_CONPTY_SNAPSHOT_VERSION 1u

typedef struct INPROC_CONPTY_SNAPSHOT_CELL
{
    UINT32 textBegin; // into text
    UINT16 textLength; // 0 for the trailing half of a wide glyph
    UINT8 dbcs; // 0 single, 1 leading, 2 trailing
    UINT8 reserved;
} INPROC_CONPTY_SNAPSHOT_CELL;

typedef struct INPROC_CONPTY_SNAPSHOT_RUN
{
    UINT8 attributes[24];
    UINT32 length; // columns
} INPROC_CONPTY_SNAPSHOT_RUN;

typedef struct INPROC_CONPTY_SNAPSHOT_ROW
{
    UINT32 flags; // 1 wrap forced, 2 double-byte padded
    UINT32 runBegin;
    UINT32 runCount;
} INPROC_CONPTY_SNAPSHOT_ROW;

typedef struct INPROC_CONPTY_SNAPSHOT
{
    UINT32 cbSize;
    UINT32 version;
    UINT32 attributeSize;
    INT32 width;
    INT32 height;
    INT32 cursorX; // viewport relative
    INT32 cursorY;
    UINT32 flags; // 1 delayed EOL wrap, 2 alternate buffer, 4 parser in ground state, 8 line feed mode (LNM)
    UINT64 externalWrites; // terminal writes that didn't come from this console session
    UINT64 resizes;
    UINT8 attributes[24]; // current rendition
    INT32 marginTop; // DECSTBM as stored (both 0 = none)
    INT32 marginBottom;
    const wchar_t* state; // adapter state, see ITermDispatch::GetCoherenceState
    UINT32 stateLength;
    UINT32 runCount;
    const INPROC_CONPTY_SNAPSHOT_RUN* runs;
    const INPROC_CONPTY_SNAPSHOT_ROW* rows; // height
    const INPROC_CONPTY_SNAPSHOT_CELL* cells; // width * height
    const wchar_t* text;
    UINT32 textLength;
} INPROC_CONPTY_SNAPSHOT;

// Receives the snapshot; the pointers are only valid during the call.
typedef void(CALLBACK* PFN_InprocConptySnapshotSink)(void* sinkContext, const INPROC_CONPTY_SNAPSHOT* snapshot);
// Called by conhost WITHOUT the console lock. Must wait (up to timeoutMs) until everything handed to the output
// sink so far was applied by the terminal, then call sink exactly once with the visible viewport and return S_OK.
// Any failure (timeout, shutdown, unrepresentable state) returns an error; conhost then parses the text instead.
typedef HRESULT(CALLBACK* PFN_InprocConptySnapshotProvider)(void* context, UINT32 timeoutMs, PFN_InprocConptySnapshotSink sink, void* sinkContext);
typedef HRESULT(WINAPI* PFN_InprocConptySetSnapshotProvider)(void* context, PFN_InprocConptySnapshotProvider provider);

#define INPROC_CONPTY_SET_SNAPSHOT_PROVIDER_EXPORT "InprocConptySetSnapshotProvider"

// Optional, diagnostics only: conhost publishes its lazy-coherence counters into block[0, count) (see
// InprocDirectWriteStats; block[0] = number of counters published). The block must outlive the session.
typedef HRESULT(WINAPI* PFN_InprocConptySetStatsBlock)(volatile LONG64* block, UINT32 count);

#define INPROC_CONPTY_SET_STATS_BLOCK_EXPORT "InprocConptySetStatsBlock"