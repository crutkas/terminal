// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.
//
// In-process ConPTY (GH#14000, milestone 1 prototype). See InprocConpty.h.

#include "precomp.h"

#include "InprocConpty.h"

#include "../ConsoleArguments.hpp"
#include "../srvinit.h"
#include "../_stream.h"
#include "../../server/Entrypoints.h"
#include "../../server/DeviceHandle.h"
#include "../../interactivity/inc/ServiceLocator.hpp"

using namespace Microsoft::Console::Interactivity;

#ifndef PSEUDOCONSOLE_INHERIT_CURSOR
#define PSEUDOCONSOLE_INHERIT_CURSOR 0x1
#endif
#define INPROC_PSEUDOCONSOLE_GLYPH_WIDTH__MASK 0x18
#define INPROC_PSEUDOCONSOLE_GLYPH_WIDTH_GRAPHEMES 0x08
#define INPROC_PSEUDOCONSOLE_GLYPH_WIDTH_WCSWIDTH 0x10
#define INPROC_PSEUDOCONSOLE_GLYPH_WIDTH_CONSOLE 0x18
#define INPROC_PSEUDOCONSOLE_AMBIGUOUS_IS_WIDE 0x20

namespace
{
    HINSTANCE g_module = nullptr;
    std::atomic<bool> g_started{ false };
    std::atomic<bool> g_rundown{ false };

    // conhost owns g_server (ConDrvDeviceComm) but never destroys it, because RundownAndExit no longer
    // exits the process. We close it at rundown, which makes condrv disconnect any remaining clients.
    HANDLE g_server = nullptr;
    // Duplicates used only to cancel I/O that conhost threads have pending on the originals.
    HANDLE g_serverCancel = nullptr;
    HANDLE g_vtInCancel = nullptr;
    HANDLE g_exited = nullptr;

    // Replaces ExitProcess() in ServiceLocator::RundownAndExit. The calling thread exits after this returns.
    void InprocRundown(HRESULT) noexcept
    {
        if (g_rundown.exchange(true))
        {
            // Another thread is already running down this session.
            return;
        }

        auto& g = ServiceLocator::LocateGlobals();
        auto& gci = g.getConsoleInformation();

        // A pending or running idle release would take the console lock below and park forever. RundownAndExit
        // has released every console lock this thread held, so this quiesces the idle timer (or fails fast).
        InprocDirectWriteStopIdleRelease();

        // Lock the console and never unlock it: every other conhost thread of this session parks
        // on the lock and never touches the server, pipes, or buffers again.
        gci.LockConsole();
        if (const auto vtIo = gci.GetVtIo())
        {
            vtIo->Shutdown();
            vtIo->DetachOutput();
        }
        g.inprocExiting.store(true);

        // Pull the I/O thread out of its blocking IOCTL_CONDRV_READ_IO, so it sees inprocExiting and exits.
        // If it's parked on the console lock instead, it never touches the server handle again either.
        if (g.ioThreadId != 0 && g.ioThreadId != GetCurrentThreadId())
        {
            const wil::unique_handle ioThread{ OpenThread(SYNCHRONIZE, FALSE, g.ioThreadId) };
            for (auto i = 0; i < 50; ++i)
            {
                CancelIoEx(g_serverCancel, nullptr);
                if (!ioThread || WaitForSingleObject(ioThread.get(), 20) == WAIT_OBJECT_0)
                {
                    break;
                }
            }
        }

        CloseHandle(g_serverCancel);
        CloseHandle(g_server);

        // Unblock the VT input thread's pending ReadFile, so it closes its end of the input pipe.
        CancelIoEx(g_vtInCancel, nullptr);
        CloseHandle(g_vtInCancel);

        SetEvent(g_exited);
    }

    HRESULT StartImpl(COORD size, HANDLE hInput, HANDLE hOutput, DWORD dwFlags, HANDLE* phReference, HANDLE* phSignal, HANDLE* phExited)
    {
        RETURN_HR_IF(E_INVALIDARG, !phReference || !phSignal || !phExited);
        *phReference = *phSignal = *phExited = nullptr;
        RETURN_HR_IF(E_INVALIDARG, !hInput || hInput == INVALID_HANDLE_VALUE || !hOutput || hOutput == INVALID_HANDLE_VALUE);
        RETURN_HR_IF(HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED), g_started.exchange(true));

        const auto self = GetCurrentProcess();

        wil::unique_handle server;
        RETURN_IF_NTSTATUS_FAILED(DeviceHandle::CreateServerHandle(server.addressof(), FALSE));

        wil::unique_handle reference;
        RETURN_IF_NTSTATUS_FAILED(DeviceHandle::CreateClientHandle(reference.addressof(), server.get(), L"\\Reference", FALSE));

        wil::unique_handle signalRead, signalWrite;
        RETURN_IF_WIN32_BOOL_FALSE(CreatePipe(signalRead.addressof(), signalWrite.addressof(), nullptr, 0));

        wil::unique_handle vtIn, vtOut, vtInCancel, serverCancel;
        RETURN_IF_WIN32_BOOL_FALSE(DuplicateHandle(self, hInput, self, vtIn.addressof(), 0, FALSE, DUPLICATE_SAME_ACCESS));
        RETURN_IF_WIN32_BOOL_FALSE(DuplicateHandle(self, hOutput, self, vtOut.addressof(), 0, FALSE, DUPLICATE_SAME_ACCESS));
        RETURN_IF_WIN32_BOOL_FALSE(DuplicateHandle(self, hInput, self, vtInCancel.addressof(), 0, FALSE, DUPLICATE_SAME_ACCESS));
        RETURN_IF_WIN32_BOOL_FALSE(DuplicateHandle(self, server.get(), self, serverCancel.addressof(), 0, FALSE, DUPLICATE_SAME_ACCESS));

        wil::unique_event exited{ wil::EventOptions::ManualReset };
        wil::unique_handle exitedForCaller;
        RETURN_IF_WIN32_BOOL_FALSE(DuplicateHandle(self, exited.get(), self, exitedForCaller.addressof(), 0, FALSE, DUPLICATE_SAME_ACCESS));

        const auto inheritCursor = (dwFlags & PSEUDOCONSOLE_INHERIT_CURSOR) ? L"--inheritcursor " : L"";
        const auto ambiguousIsWide = (dwFlags & INPROC_PSEUDOCONSOLE_AMBIGUOUS_IS_WIDE) ? L"--ambiguousIsWide " : L"";
        const wchar_t* textMeasurement = L"";
        switch (dwFlags & INPROC_PSEUDOCONSOLE_GLYPH_WIDTH__MASK)
        {
        case INPROC_PSEUDOCONSOLE_GLYPH_WIDTH_GRAPHEMES:
            textMeasurement = L"--textMeasurement graphemes ";
            break;
        case INPROC_PSEUDOCONSOLE_GLYPH_WIDTH_WCSWIDTH:
            textMeasurement = L"--textMeasurement wcswidth ";
            break;
        case INPROC_PSEUDOCONSOLE_GLYPH_WIDTH_CONSOLE:
            textMeasurement = L"--textMeasurement console ";
            break;
        default:
            break;
        }

        wchar_t cmd[512];
        RETURN_IF_FAILED(StringCchPrintfW(cmd,
                                          ARRAYSIZE(cmd),
                                          L"OpenConsoleInproc --headless %s%s%s--width %hd --height %hd --signal 0x%tx --server 0x%tx",
                                          inheritCursor,
                                          ambiguousIsWide,
                                          textMeasurement,
                                          size.X,
                                          size.Y,
                                          std::bit_cast<uintptr_t>(signalRead.get()),
                                          std::bit_cast<uintptr_t>(server.get())));

        ConsoleArguments args{ cmd, vtIn.get(), vtOut.get() };
        RETURN_IF_FAILED(args.ParseCommandline());

        TraceLoggingRegister(g_hConhostV2EventTraceProvider);

        auto& g = ServiceLocator::LocateGlobals();
        g.hInstance = g_module;
        g.inprocRundown = &InprocRundown;
        // Give an idle session's direct-write log buffer back (it's sized for a whole compaction cycle).
        InprocDirectWriteGetLimits().idleReleaseMs = 1000;

        g_serverCancel = serverCancel.get();
        g_vtInCancel = vtInCancel.get();
        g_exited = exited.get();

        RETURN_IF_FAILED(Entrypoints::StartConsoleForServerHandle(server.get(), &args));

        // conhost now owns the server handle, both VT pipe handles and the signal read end.
        g_server = server.release();
        vtIn.release();
        vtOut.release();
        signalRead.release();
        serverCancel.release();
        vtInCancel.release();
        exited.release();

        *phReference = reference.release();
        *phSignal = signalWrite.release();
        *phExited = exitedForCaller.release();
        return S_OK;
    }
}

extern "C" HRESULT WINAPI InprocConptyStart(COORD size, HANDLE hInput, HANDLE hOutput, DWORD dwFlags, HANDLE* phReference, HANDLE* phSignal, HANDLE* phExited) noexcept
try
{
    return StartImpl(size, hInput, hOutput, dwFlags, phReference, phSignal, phExited);
}
CATCH_RETURN()

extern "C" HRESULT WINAPI InprocConptySetOutputSink(void* context, PFN_InprocConptySinkUtf16 utf16, PFN_InprocConptySinkUtf8 utf8) noexcept
{
    RETURN_HR_IF(E_INVALIDARG, !utf16 || !utf8);
    RETURN_HR_IF(HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED), g_started.load());
    auto& g = ServiceLocator::LocateGlobals();
    g.inprocSinkContext = context;
    g.inprocSinkUtf16 = utf16;
    g.inprocSinkUtf8 = utf8;
    return S_OK;
}

// Optional, lazy readback coherence (v4): lets conhost ask the terminal for its screen instead of parsing the
// direct-write log. The provider is called on conhost's IO thread without the console lock and must call the sink
// at most once, synchronously, before returning. context must stay valid until the session's threads are gone.
extern "C" HRESULT WINAPI InprocConptySetSnapshotProvider(void* context, PFN_InprocConptySnapshotProvider provider) noexcept
{
    RETURN_HR_IF(HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED), g_started.load());
    auto& g = ServiceLocator::LocateGlobals();
    g.inprocSnapshotContext = context;
    g.inprocSnapshotProvider = provider;
    return S_OK;
}

// Diagnostics: lets a benchmark prove which coherence path ran (see InprocDirectWriteStats).
extern "C" HRESULT WINAPI InprocConptySetStatsBlock(volatile LONG64* block, UINT32 count) noexcept
{
    RETURN_HR_IF(HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED), g_started.load());
    RETURN_HR_IF(E_INVALIDARG, count && !block);
    auto& g = ServiceLocator::LocateGlobals();
    g.inprocStatsBlock = block;
    g.inprocStatsCount = count;
    return S_OK;
}

extern "C" BOOL WINAPI _DllMainCRTStartup(HINSTANCE, DWORD, LPVOID);

// The session's threads may still be parked inside this module when the host process exits.
// Skip CRT/static teardown in that case: running conhost's global destructors under the loader
// lock with those threads half-alive is what would crash or hang the terminal on exit.
extern "C" BOOL WINAPI InprocDllEntry(HINSTANCE hinst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_module = hinst;
    }
    else if (reason == DLL_PROCESS_DETACH && reserved != nullptr)
    {
        return TRUE;
    }
    return _DllMainCRTStartup(hinst, reason, reserved);
}
