// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include "ConptyConnection.g.h"
#include "BaseTerminalConnection.h"
#include "ITerminalHandoff.h"
#include "InprocOutputQueue.h"
#include "../../host/inproc/InprocConpty.h"

#include <til/env.h>
#include <til/ticket_lock.h>

namespace winrt::Microsoft::Terminal::TerminalConnection::implementation
{
    struct ConptyConnection : ConptyConnectionT<ConptyConnection>, BaseTerminalConnection<ConptyConnection>
    {
        explicit ConptyConnection();
        void Initialize(const Windows::Foundation::Collections::ValueSet& settings);
        void InitializeFromHandoff(HANDLE* in, HANDLE* out, HANDLE signal, HANDLE reference, HANDLE server, HANDLE client, const TERMINAL_STARTUP_INFO* startupInfo);

        static safe_void_coroutine final_release(std::unique_ptr<ConptyConnection> connection);

        void Start();
        void Prestart();
        void WriteInput(const winrt::array_view<const char16_t> buffer);
        void Resize(uint32_t rows, uint32_t columns);
        void ResetSize();
        void Close() noexcept;
        void ClearBuffer(bool keepCursorRow);

        void ShowHide(const bool show);

        void ReparentWindow(const uint64_t newParent);
        void SetInprocSnapshotHandler(const InprocSnapshotHandler& handler);
        uint64_t RootProcessHandle() noexcept;

        winrt::hstring Commandline() const;
        winrt::hstring StartingTitle() const;
        WORD ShowWindow() const noexcept;

        static void StartInboundListener();

        static winrt::event_token NewConnection(const NewConnectionHandler& handler);
        static void NewConnection(const winrt::event_token& token);

        static Windows::Foundation::Collections::ValueSet CreateSettings(const winrt::hstring& cmdline,
                                                                         const winrt::hstring& startingDirectory,
                                                                         const winrt::hstring& startingTitle,
                                                                         bool reloadEnvironmentVariables,
                                                                         const winrt::hstring& initialEnvironment,
                                                                         const Windows::Foundation::Collections::IMapView<hstring, hstring>& environmentOverrides,
                                                                         uint32_t rows,
                                                                         uint32_t columns,
                                                                         const winrt::guid& guid,
                                                                         const winrt::guid& profileGuid);

        til::event<TerminalOutputHandler> TerminalOutput;

    private:
        static void closePseudoConsoleAsync(HPCON hPC) noexcept;
        static HRESULT NewHandoff(HANDLE* in, HANDLE* out, HANDLE signal, HANDLE reference, HANDLE server, HANDLE client, const TERMINAL_STARTUP_INFO* startupInfo) noexcept;
        static winrt::hstring _commandlineFromProcess(HANDLE process);

        void _LaunchAttachedClient();
        void _indicateExitWithStatus(unsigned int status) noexcept;
        static std::wstring _formatStatus(uint32_t status);
        void _LastConPtyClientDisconnected() noexcept;

        til::CoordType _rows = 120;
        til::CoordType _cols = 30;
        uint64_t _initialParentHwnd{ 0 };
        hstring _commandline{};
        hstring _startingDirectory{};
        hstring _startingTitle{};
        bool _initialVisibility{ true };
        bool _prestarted{ false };
        bool _closeRequested{ false };
        til::CoordType _prestartRows{ 0 };
        til::CoordType _prestartCols{ 0 };
        Windows::Foundation::Collections::ValueSet _environment{ nullptr };
        hstring _clientName{}; // The name of the process hosted by this ConPTY connection (as of launch).

        bool _receivedFirstByte{ false };
        int _traceOutputs{ 0 };
        std::chrono::high_resolution_clock::time_point _startTime{};

        wil::unique_hfile _pipe;
        wil::unique_handle _hOutputThread;
        wil::unique_process_information _piClient;
        wil::unique_any<HPCON, decltype(closePseudoConsoleAsync), closePseudoConsoleAsync> _hPC;
        // Start() may run off the UI thread; serializes it against the methods that touch _hPC.
        std::recursive_mutex _startMutex;

        // In-process ConPTY (GH#14000 prototype, on by default; opt out via WT_INPROC_CONPTY=0).
        bool _StartInprocPseudoConsole(til::size dimensions, HANDLE clientPipe) noexcept;
        static void CALLBACK _InprocExited(PTP_CALLBACK_INSTANCE, PVOID context, PTP_WAIT, TP_WAIT_RESULT) noexcept;
        wil::unique_event_nothrow _inprocExited;
        wil::unique_threadpool_wait _inprocExitWait;

        // Direct-write prototype (on by default; opt out via WT_INPROC_DIRECT_WRITE=0): conhost hands output to us through
        // callbacks instead of the pipe. Intentionally leaked: the DLL's threads may outlive us.
        struct InprocSink
        {
            // Guards u8State/wstr; ordering across both callbacks is kept by `queue`.
            std::mutex lock;
            // Delivers to TerminalOutput on its own thread, never under the console lock (see InprocOutputQueue.h).
            InprocOutputQueue queue;
            til::u8state u8State;
            std::wstring wstr;
            // Engagement evidence for benchmarks: Local\WtInprocDirectWrite-<pid> = { utf16 units direct, utf8 writer bytes,
            // stats count N, then N of conhost's lazy-coherence counters in InprocDirectWriteStats order }.
            LONG64* counters = nullptr;
            // Lazy readback coherence: held for the whole provider call, so clearing it waits for an in-flight capture.
            std::mutex handlerLock;
            InprocSnapshotHandler handler{ nullptr };
        };
        InprocSnapshotHandler _inprocSnapshotHandler{ nullptr };
        InprocSink* _inprocSink = nullptr;
        static void CALLBACK _InprocSinkUtf16(void* context, const wchar_t* text, size_t length) noexcept;
        static void CALLBACK _InprocSinkUtf8(void* context, const char* text, size_t length) noexcept;
        static HRESULT CALLBACK _InprocSnapshotProvider(void* context, UINT32 timeoutMs, PFN_InprocConptySnapshotSink sink, void* sinkContext) noexcept;
        void _RaiseOutput(std::wstring_view text);

        til::ticket_lock _writeLock;
        wil::unique_event _writeOverlappedEvent;
        OVERLAPPED _writeOverlapped{};
        std::string _writeBuffer;
        bool _writePending = false;

        DWORD _flags{ 0 };

        til::env _initialEnv{};
        guid _profileGuid{};

        struct StartupInfoFromDefTerm
        {
            winrt::hstring title{};
            winrt::hstring iconPath{};
            int32_t iconIndex{};
            WORD showWindow{};

        } _startupInfo{};

        DWORD _OutputThread();
    };
}

namespace winrt::Microsoft::Terminal::TerminalConnection::factory_implementation
{
    BASIC_FACTORY(ConptyConnection);
}
