// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.
//
// InprocConptyProto - throwaway feasibility prototype for GH#14000 ("The long road to an In-process ConPTY").
//
// It compares two ways of getting a console client's output into Windows Terminal's own
// VT parser + TextBuffer (Microsoft::Terminal::Core::Terminal):
//
//   conpty : the shipping path. The client talks to OpenConsole.exe (ConPTY) over condrv, OpenConsole
//            parses the output into its own buffer, re-emits VT over a pipe, and we read that pipe
//            and feed it to Terminal::Write (exactly what ConptyConnection + ControlCore do).
//   inproc : this process *is* the console server. It opens \Device\ConDrv\Server itself, runs the
//            condrv I/O loop, and hands WriteFile/WriteConsole payloads directly to Terminal::Write.
//            No conhost process, no second parse, no pipe.
//
// NOTE: the inproc path uses the console driver's (condrv) IOCTL protocol, which is NOT a documented
// public Windows API. It's the same protocol conhost/OpenConsole (open source) use.
//
// Usage:
//   InprocConptyProto bench <conpty|inproc> <terminal|null> <ascii|sgr> <mib> [file|wcw]
//   InprocConptyProto probe <commandline...>       (inproc; prints API histogram + buffer contents)
//   InprocConptyProto write <ascii|sgr> <mib> <file|wcw>   (internal: the client/writer process)

#include "pch.h"

#include <fstream>

#include "../../cascadia/TerminalCore/Terminal.hpp"
#include "../../renderer/inc/DummyRenderer.hpp"
#include "../../server/DeviceHandle.h"
#define CONPTY_IMPEXP
#include <conpty-static.h>

using Microsoft::Terminal::Core::Terminal;

namespace
{
    constexpr til::CoordType kCols = 120;
    constexpr til::CoordType kRows = 30;

    // Layout of the HPCON produced by winconpty (see src/winconpty/winconpty.h).
    struct PseudoConsoleLayout
    {
        HANDLE hSignal;
        HANDLE hPtyReference;
        HANDLE hConPtyProcess;
    };

    double FileTimeMs(const FILETIME& ft) noexcept
    {
        ULARGE_INTEGER u{ ft.dwLowDateTime, ft.dwHighDateTime };
        return static_cast<double>(u.QuadPart) / 10000.0;
    }

    double ProcessCpuMs(HANDLE process) noexcept
    {
        FILETIME c{}, e{}, k{}, u{};
        if (!process || !GetProcessTimes(process, &c, &e, &k, &u))
        {
            return 0;
        }
        return FileTimeMs(k) + FileTimeMs(u);
    }

    // Identity of the PTY server process, taken from the handle ConPTY gave us (not from sampling), so
    // short-lived servers are still attributable. Written to stderr to keep stdout formats unchanged.
    void ReportPtyServer(HANDLE process) noexcept
    {
        FILETIME c{}, e{}, k{}, u{};
        wchar_t image[MAX_PATH * 2]{};
        DWORD size = ARRAYSIZE(image);
        const auto pid = GetProcessId(process);
        if (!pid || !GetProcessTimes(process, &c, &e, &k, &u) || !QueryFullProcessImageNameW(process, 0, image, &size))
        {
            fwprintf(stderr, L"ptyServer unavailable error=%lu\n", GetLastError());
            return;
        }
        const auto created = (static_cast<uint64_t>(c.dwHighDateTime) << 32) | c.dwLowDateTime;
        fwprintf(stderr, L"ptyServer pid=%lu created=%llu image=%s\n", pid, created, image);
    }

    double NowMs() noexcept
    {
        static const auto freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart; }();
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return static_cast<double>(t.QuadPart) * 1000.0 / static_cast<double>(freq);
    }

    // Deterministic payloads, equivalent to tools\bench\tbench.cs "ascii" and "sgr".
    std::string MakePayload(std::string_view kind, size_t mib)
    {
        static constexpr std::string_view ascii = "The quick brown fox jumps over the lazy dog 0123456789 ~!@#$%^&*()_+ abcdefghijklmnopqrstuvwxyz ABCDEFG";
        const size_t target = mib << 20;
        std::string out;
        out.reserve(target + 4096);
        uint32_t rng = 1234;
        auto next = [&]() { rng = rng * 1103515245u + 12345u; return (rng >> 16) & 0xff; };
        for (size_t line = 0; out.size() < target; ++line)
        {
            if (kind == "sgr")
            {
                for (int i = 0; i < 12; ++i)
                {
                    out += "\x1b[38;5;" + std::to_string(next()) + ";48;5;" + std::to_string(next()) + "m";
                    out += ascii.substr(i * 8, 8);
                }
                out += "\x1b[0m\r\n";
            }
            else
            {
                out += ascii.substr(0, 60 + (line % 40));
                out += "\r\n";
            }
        }
        return out;
    }

    int RunWriter(std::string_view kind, size_t mib, std::wstring_view api)
    {
        const auto data = MakePayload(kind, mib);
        const auto out = GetStdHandle(STD_OUTPUT_HANDLE);
        constexpr size_t chunk = 64 * 1024;
        if (api == L"wcw")
        {
            const auto wide = til::u8u16(data);
            for (size_t off = 0; off < wide.size(); off += chunk / 2)
            {
                const auto n = static_cast<DWORD>(std::min(chunk / 2, wide.size() - off));
                DWORD written = 0;
                if (!WriteConsoleW(out, wide.data() + off, n, &written, nullptr))
                {
                    return static_cast<int>(GetLastError());
                }
            }
        }
        else
        {
            for (size_t off = 0; off < data.size(); off += chunk)
            {
                const auto n = static_cast<DWORD>(std::min(chunk, data.size() - off));
                DWORD written = 0;
                if (!WriteFile(out, data.data() + off, n, &written, nullptr))
                {
                    return static_cast<int>(GetLastError());
                }
            }
        }
        return 0;
    }

    // The "Terminal side": Windows Terminal's own parser + buffer, without a render engine.
    struct Sink
    {
        bool null = false;
        Terminal term{ Terminal::TestDummyMarker{} };
        DummyRenderer renderer{ &term };
        til::u8state state;
        std::wstring wide;
        uint64_t bytes = 0;
        double firstDataMs = 0;
        double lastDataMs = 0;

        Sink(bool isNull)
        {
            null = isNull;
            term.Create({ kCols, kRows }, 9001, renderer);
            // Like ControlCore: the terminal's replies (DA1, DSR-CPR, win32-input-mode keys) go back over the input pipe.
            term.SetWriteInputCallback([this](std::wstring_view s) {
                if (input)
                {
                    const auto u8 = til::u16u8(s);
                    DWORD written = 0;
                    WriteFile(input, u8.data(), static_cast<DWORD>(u8.size()), &written, nullptr);
                }
            });
        }

        HANDLE input = nullptr;

        void Resize(til::CoordType cols, til::CoordType rows)
        {
            const auto lock = term.LockForWriting();
            LOG_IF_FAILED(term.UserResize({ cols, rows }));
        }

        void Mark() noexcept
        {
            const auto now = NowMs();
            if (firstDataMs == 0)
            {
                firstDataMs = now;
            }
            lastDataMs = now;
        }

        void Utf8(std::string_view s)
        {
            Mark();
            bytes += s.size();
            if (null)
            {
                return;
            }
            THROW_IF_FAILED(til::u8u16(s, wide, state));
            const auto lock = term.LockForWriting();
            term.Write(wide);
        }

        void Utf16(std::wstring_view s)
        {
            Mark();
            bytes += s.size() * sizeof(wchar_t);
            if (null)
            {
                return;
            }
            const auto lock = term.LockForWriting();
            term.Write(s);
        }

        std::vector<std::wstring> Rows()
        {
            std::vector<std::wstring> rows;
            const auto lock = term.LockForReading();
            auto& buffer = term.GetTextBuffer();
            const auto cursorY = buffer.GetCursor().GetPosition().y;
            for (til::CoordType y = 0; y <= cursorY; ++y)
            {
                std::wstring text{ buffer.GetRowByOffset(y).GetText() };
                while (!text.empty() && text.back() == L' ')
                {
                    text.pop_back();
                }
                rows.emplace_back(std::move(text));
            }
            return rows;
        }

        uint64_t Hash()
        {
            uint64_t h = 1469598103934665603ull;
            for (auto& row : Rows())
            {
                for (auto ch : row)
                {
                    h = (h ^ ch) * 1099511628211ull;
                }
                h = (h ^ L'\n') * 1099511628211ull;
            }
            return h;
        }
    };

    // ---------------------------------------------------------------------------------------------
    // In-process console server: a minimal condrv I/O loop + IApiRoutines-style handling.
    // ---------------------------------------------------------------------------------------------
    struct ServerMsg
    {
        CD_IO_COMPLETE Complete{};
        // From here down is the driver packet (must stay last; layout mirrors CONSOLE_API_MSG).
        CD_IO_DESCRIPTOR Descriptor;
        union
        {
            struct
            {
                CD_CREATE_OBJECT_INFORMATION CreateObject;
                CONSOLE_CREATESCREENBUFFER_MSG CreateScreenBuffer;
            };
            struct
            {
                CONSOLE_MSG_HEADER msgHeader;
                union
                {
                    CONSOLE_MSG_BODY_L1 l1;
                    CONSOLE_MSG_BODY_L2 l2;
                    CONSOLE_MSG_BODY_L3 l3;
                } u;
            };
        };
    };

    constexpr ULONG_PTR kInputObject = 1;
    constexpr ULONG_PTR kOutputObject = 2;

    const char* ApiName(ULONG api)
    {
        static const char* l1[] = { "GetConsoleCP", "GetConsoleMode", "SetConsoleMode", "GetNumberOfConsoleInputEvents", "GetConsoleInput", "ReadConsole", "WriteConsole", "NotifyLastClose", "GetConsoleLangId", "MapBitmap" };
        static const char* l2[] = { "FillConsoleOutput", "GenerateConsoleCtrlEvent", "SetConsoleActiveScreenBuffer", "FlushConsoleInputBuffer", "SetConsoleCP", "GetConsoleCursorInfo", "SetConsoleCursorInfo", "GetConsoleScreenBufferInfo", "SetConsoleScreenBufferInfo", "SetConsoleScreenBufferSize", "SetConsoleCursorPosition", "GetLargestConsoleWindowSize", "ScrollConsoleScreenBuffer", "SetConsoleTextAttribute", "SetConsoleWindowInfo", "ReadConsoleOutputString", "WriteConsoleInput", "WriteConsoleOutput", "WriteConsoleOutputString", "ReadConsoleOutput", "GetConsoleTitle", "SetConsoleTitle" };
        static const char* l3[] = { "GetNumberOfFonts", "GetConsoleMouseInfo", "GetFontInfo", "GetConsoleFontSize", "GetCurrentConsoleFont", "SetFont", "SetIcon", "InvalidateBitmapRect", "VDMOperation", "SetCursor", "ShowCursor", "MenuControl", "SetPalette", "SetConsoleDisplayMode", "RegisterVDM", "GetHardwareState", "SetHardwareState", "GetConsoleDisplayMode", "AddConsoleAlias", "GetConsoleAlias", "GetConsoleAliasesLength", "GetConsoleAliasExesLength", "GetConsoleAliases", "GetConsoleAliasExes", "ExpungeConsoleCommandHistory", "SetConsoleNumberOfCommands", "GetConsoleCommandHistoryLength", "GetConsoleCommandHistory", "SetKeyShortcuts", "SetMenuClose", "GetKeyboardLayoutName", "GetConsoleCharType", "SetLocalEUDC", "SetCursorMode", "GetCursorMode", "RegisterOS2", "SetOS2OemFormat", "GetNLSMode", "SetNLSMode", "GetConsoleSelectionInfo", "GetConsoleProcessList", "GetConsoleHistory", "SetConsoleHistory", "SetConsoleCurrentFont" };
        const auto layer = (api >> 24);
        const auto idx = api & 0xffffff;
        if (layer == 1 && idx < std::size(l1)) return l1[idx];
        if (layer == 2 && idx < std::size(l2)) return l2[idx];
        if (layer == 3 && idx < std::size(l3)) return l3[idx];
        return "?";
    }

    struct InprocServer
    {
        HANDLE server = nullptr;
        Sink& sink;
        int clients = 0;
        bool sawClient = false;
        double lastDisconnectMs = 0;
        std::map<std::string, std::pair<uint64_t, uint64_t>> apiCounts; // name -> {handled, unimplemented}
        std::map<ULONG_PTR, ULONG> modes{ { kInputObject, ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_EXTENDED_FLAGS | ENABLE_INSERT_MODE | ENABLE_QUICK_EDIT_MODE },
                                          { kOutputObject, ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING } };
        std::vector<BYTE> input;
        std::vector<BYTE> output;
        std::wstring title;

        InprocServer(Sink& s) :
            sink{ s } {}

        bool Ioctl(DWORD code, void* in, DWORD inSize, void* out, DWORD outSize)
        {
            DWORD written = 0;
            return DeviceIoControl(server, code, in, inSize, out, outSize, &written, nullptr) || GetLastError() == ERROR_IO_PENDING;
        }

        bool ReadInput(const ServerMsg& m, ULONG offset, ULONG size)
        {
            input.resize(size);
            if (size == 0)
            {
                return true;
            }
            CD_IO_OPERATION op{};
            op.Identifier = m.Descriptor.Identifier;
            op.Buffer.Offset = offset;
            op.Buffer.Data = input.data();
            op.Buffer.Size = size;
            return Ioctl(IOCTL_CONDRV_READ_INPUT, &op, sizeof(op), nullptr, 0);
        }

        void WriteOutput(const ServerMsg& m, ULONG offset, const void* data, ULONG size)
        {
            CD_IO_OPERATION op{};
            op.Identifier = m.Descriptor.Identifier;
            op.Buffer.Offset = offset;
            op.Buffer.Data = const_cast<void*>(data);
            op.Buffer.Size = size;
            Ioctl(IOCTL_CONDRV_WRITE_OUTPUT, &op, sizeof(op), nullptr, 0);
        }

        void Count(const char* name, bool implemented)
        {
            auto& c = apiCounts[name];
            (implemented ? c.first : c.second)++;
        }

        // Returns false if the message was completed out of band (no reply via READ_IO).
        bool Service(ServerMsg& m)
        {
            m.Complete = {};
            m.Complete.Identifier = m.Descriptor.Identifier;
            auto& status = m.Complete.IoStatus;
            status.Status = STATUS_SUCCESS;

            switch (m.Descriptor.Function)
            {
            case CONSOLE_IO_CONNECT:
            {
                Count("<connect>", true);
                clients++;
                sawClient = true;
                // Descriptor.Process holds the client PID; we echo it back as our opaque process handle.
                CD_CONNECTION_INFORMATION ci{ m.Descriptor.Process, kInputObject, kOutputObject };
                status.Information = sizeof(ci);
                m.Complete.Write.Data = &ci;
                m.Complete.Write.Size = sizeof(ci);
                Ioctl(IOCTL_CONDRV_COMPLETE_IO, &m.Complete, sizeof(m.Complete), nullptr, 0);
                return false;
            }
            case CONSOLE_IO_DISCONNECT:
                Count("<disconnect>", true);
                clients--;
                lastDisconnectMs = NowMs();
                return true;
            case CONSOLE_IO_CREATE_OBJECT:
            {
                const auto type = m.CreateObject.ObjectType;
                ULONG_PTR obj = kOutputObject;
                if (type == CD_IO_OBJECT_TYPE_CURRENT_INPUT || (type == CD_IO_OBJECT_TYPE_GENERIC && (m.CreateObject.DesiredAccess & GENERIC_READ) && !(m.CreateObject.DesiredAccess & GENERIC_WRITE)))
                {
                    obj = kInputObject;
                }
                if (type == CD_IO_OBJECT_TYPE_NEW_OUTPUT)
                {
                    Count("<create-new-screen-buffer>", false); // alt screen buffers via API: aliased to the main one
                }
                else
                {
                    Count("<create-object>", true);
                }
                status.Information = obj;
                return true;
            }
            case CONSOLE_IO_CLOSE_OBJECT:
                Count("<close-object>", true);
                return true;
            case CONSOLE_IO_RAW_WRITE:
                Count("<raw-write>", true);
                if (!ReadInput(m, 0, m.Descriptor.InputSize))
                {
                    status.Status = STATUS_UNSUCCESSFUL;
                    return true;
                }
                sink.Utf8({ reinterpret_cast<const char*>(input.data()), input.size() });
                status.Information = m.Descriptor.InputSize;
                return true;
            case CONSOLE_IO_RAW_READ:
                Count("<raw-read>(EOF)", false);
                status.Information = 0;
                return true;
            case CONSOLE_IO_RAW_FLUSH:
                Count("<raw-flush>", true);
                return true;
            case CONSOLE_IO_USER_DEFINED:
                return UserDefined(m);
            default:
                Count("<unknown-io>", false);
                status.Status = STATUS_UNSUCCESSFUL;
                return true;
            }
        }

        bool UserDefined(ServerMsg& m)
        {
            auto& status = m.Complete.IoStatus;
            const auto api = m.msgHeader.ApiNumber;
            const auto descSize = m.msgHeader.ApiDescriptorSize;
            if (m.Descriptor.InputSize < sizeof(CONSOLE_MSG_HEADER) || descSize > sizeof(m.u) || descSize > m.Descriptor.InputSize - sizeof(CONSOLE_MSG_HEADER))
            {
                status.Status = STATUS_ILLEGAL_FUNCTION;
                return true;
            }
            m.Complete.Write.Data = &m.u;
            m.Complete.Write.Size = descSize;
            const ULONG readOffset = descSize + sizeof(CONSOLE_MSG_HEADER);
            const ULONG writeOffset = descSize;
            const auto name = ApiName(api);
            const auto obj = m.Descriptor.Object;

            switch (api)
            {
            case ConsolepWriteConsole:
            {
                auto& a = m.u.l1.WriteConsole;
                const auto size = m.Descriptor.InputSize - readOffset;
                if (!ReadInput(m, readOffset, size))
                {
                    status.Status = STATUS_UNSUCCESSFUL;
                    break;
                }
                if (a.Unicode)
                {
                    sink.Utf16({ reinterpret_cast<const wchar_t*>(input.data()), size / sizeof(wchar_t) });
                }
                else
                {
                    sink.Utf8({ reinterpret_cast<const char*>(input.data()), size });
                }
                a.NumBytes = size;
                status.Information = size;
                Count(name, true);
                break;
            }
            case ConsolepGetMode:
                m.u.l1.GetConsoleMode.Mode = modes[obj];
                Count(name, true);
                break;
            case ConsolepSetMode:
                modes[obj] = m.u.l1.SetConsoleMode.Mode;
                Count(name, true);
                break;
            case ConsolepGetCP:
                m.u.l1.GetConsoleCP.CodePage = CP_UTF8;
                Count(name, true);
                break;
            case ConsolepSetCP:
                Count(name, true);
                break;
            case ConsolepGetLangId:
                m.u.l1.GetConsoleLangId.LangId = MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
                Count(name, true);
                break;
            case ConsolepGetNumberOfInputEvents:
                m.u.l1.GetNumberOfConsoleInputEvents.ReadyEvents = 0;
                Count(name, true);
                break;
            case ConsolepGetScreenBufferInfo:
            {
                auto& a = m.u.l2.GetConsoleScreenBufferInfo;
                til::point cursor;
                {
                    const auto lock = sink.term.LockForReading();
                    cursor = sink.term.GetTextBuffer().GetCursor().GetPosition();
                }
                a.Size = { static_cast<SHORT>(kCols), static_cast<SHORT>(kRows) };
                a.CursorPosition = { static_cast<SHORT>(cursor.x), static_cast<SHORT>(std::min(cursor.y, kRows - 1)) };
                a.ScrollPosition = { 0, 0 };
                a.Attributes = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
                a.CurrentWindowSize = a.Size;
                a.MaximumWindowSize = a.Size;
                // Not supported: real viewport/scroll position, legacy attributes, color table.
                Count(name, true);
                break;
            }
            case ConsolepGetCursorInfo:
                m.u.l2.GetConsoleCursorInfo.CursorSize = 25;
                m.u.l2.GetConsoleCursorInfo.Visible = TRUE;
                Count(name, true);
                break;
            case ConsolepGetLargestWindowSize:
                m.u.l2.GetLargestConsoleWindowSize.Size = { static_cast<SHORT>(kCols), static_cast<SHORT>(kRows) };
                Count(name, true);
                break;
            case ConsolepGetConsoleWindow:
                m.u.l3.GetConsoleWindow.hwnd = nullptr;
                Count(name, true);
                break;
            case ConsolepSetTitle:
            {
                const auto size = m.Descriptor.InputSize - readOffset;
                if (ReadInput(m, readOffset, size))
                {
                    if (m.u.l2.SetConsoleTitle.Unicode)
                    {
                        title.assign(reinterpret_cast<const wchar_t*>(input.data()), size / sizeof(wchar_t));
                    }
                    else
                    {
                        title = til::u8u16({ reinterpret_cast<const char*>(input.data()), size });
                    }
                }
                Count(name, true);
                break;
            }
            case ConsolepGetTitle:
            {
                auto& a = m.u.l2.GetConsoleTitle;
                if (a.Unicode)
                {
                    const auto cap = (m.Descriptor.OutputSize - writeOffset) / sizeof(wchar_t);
                    const auto n = std::min<size_t>(cap ? cap - 1 : 0, title.size());
                    std::wstring tmp{ title.substr(0, n) };
                    tmp.push_back(L'\0');
                    WriteOutput(m, writeOffset, tmp.data(), static_cast<ULONG>(tmp.size() * sizeof(wchar_t)));
                    a.TitleLength = static_cast<ULONG>(n);
                    status.Information = tmp.size() * sizeof(wchar_t);
                }
                else
                {
                    a.TitleLength = 0;
                }
                Count(name, true);
                break;
            }
            case ConsolepGetConsoleProcessList:
            {
                auto& a = m.u.l3.GetConsoleProcessList;
                const DWORD pid = static_cast<DWORD>(GetCurrentProcessId());
                if (m.Descriptor.OutputSize - writeOffset >= sizeof(DWORD))
                {
                    WriteOutput(m, writeOffset, &pid, sizeof(pid));
                    status.Information = sizeof(pid);
                }
                a.dwProcessCount = 1;
                Count(name, true);
                break;
            }
            case ConsolepGetDisplayMode:
                m.u.l3.GetConsoleDisplayMode.ModeFlags = 0;
                Count(name, true);
                break;
            default:
                // Everything else (ReadConsole/input, ReadConsoleOutput*, WriteConsoleOutput*, FillConsoleOutput,
                // ScrollConsoleScreenBuffer, SetConsoleCursorPosition, SetConsoleTextAttribute, aliases, history,
                // fonts, ctrl events, ...) is not implemented in this prototype.
                status.Status = STATUS_NOT_IMPLEMENTED;
                Count(name, false);
                break;
            }
            return true;
        }

        // Runs until the driver reports the pipe is gone (all clients disconnected and all references closed).
        void Run()
        {
            auto m = std::make_unique<ServerMsg>();
            ServerMsg* reply = nullptr;
            for (;;)
            {
                const auto ok = DeviceIoControl(server,
                                                IOCTL_CONDRV_READ_IO,
                                                reply ? &reply->Complete : nullptr,
                                                reply ? sizeof(reply->Complete) : 0,
                                                &m->Descriptor,
                                                sizeof(ServerMsg) - FIELD_OFFSET(ServerMsg, Descriptor),
                                                nullptr,
                                                nullptr);
                if (!ok && GetLastError() != ERROR_IO_PENDING)
                {
                    break;
                }
                reply = Service(*m) ? m.get() : nullptr;
                if (sawClient && clients == 0)
                {
                    // Flush the final reply (the disconnect) and stop; we don't keep the session alive.
                    if (reply)
                    {
                        Ioctl(IOCTL_CONDRV_COMPLETE_IO, &reply->Complete, sizeof(reply->Complete), nullptr, 0);
                    }
                    break;
                }
            }
        }
    };

    std::wstring SelfPath()
    {
        return wil::GetModuleFileNameW<std::wstring>(nullptr);
    }

    struct ChildProcess
    {
        wil::unique_process_information pi;
    };

    ChildProcess Spawn(HPCON hpc, std::wstring cmdline)
    {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<BYTE> attrBuf(size);
        auto attrs = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
        THROW_IF_WIN32_BOOL_FALSE(InitializeProcThreadAttributeList(attrs, 1, 0, &size));
        auto cleanup = wil::scope_exit([&] { DeleteProcThreadAttributeList(attrs); });
        THROW_IF_WIN32_BOOL_FALSE(UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, hpc, sizeof(hpc), nullptr, nullptr));

        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        // Don't let the child inherit our (possibly redirected) std handles; force it onto the pseudoconsole.
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.lpAttributeList = attrs;
        ChildProcess child;
        THROW_IF_WIN32_BOOL_FALSE(CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, FALSE, EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &si.StartupInfo, &child.pi));
        return child;
    }

    struct Result
    {
        std::wstring path, sink, kind, api;
        size_t mib = 0;
        uint64_t bytes = 0;
        double wallMs = 0, dataMs = 0, hostCpuMs = 0, conhostCpuMs = 0, writerCpuMs = 0;
        uint64_t hash = 0;
        DWORD exitCode = 0;
    };

    void PrintResult(const Result& r)
    {
        const auto total = r.hostCpuMs + r.conhostCpuMs;
        const double mib = static_cast<double>(r.mib);
        wprintf(L"{\"path\":\"%s\",\"sink\":\"%s\",\"kind\":\"%s\",\"api\":\"%s\",\"mib\":%zu,\"bytesIn\":%llu,\"wallMs\":%.1f,\"dataMs\":%.1f,                \"mibps\":%.1f,"
                L"\"terminalCpuMs\":%.1f,\"conhostCpuMs\":%.1f,\"totalCpuMs\":%.1f,\"cpuMsPerMiB\":%.2f,\"writerCpuMs\":%.1f,\"bufferHash\":\"%016llx\",\"exit\":%lu}\n",
                        r.path.c_str(), r.sink.c_str(), r.kind.c_str(), r.api.c_str(), r.mib, r.bytes, r.wallMs, r.dataMs, mib / (r.wallMs / 1000.0),
                r.hostCpuMs, r.conhostCpuMs, total, total / mib, r.writerCpuMs, r.hash, r.exitCode);
    }

    void RunScript(const std::vector<std::wstring>& lines, HANDLE input, HPCON hpc, Sink& sink);
    void WaitChild(ChildProcess& child, bool scripted);

    Result BenchConpty(Sink& sink, const std::wstring& cmdline, const std::vector<std::wstring>* script = nullptr)
    {
        Result r;
        wil::unique_handle inRead, inWrite, outRead, outWrite;
        THROW_IF_WIN32_BOOL_FALSE(CreatePipe(inRead.addressof(), inWrite.addressof(), nullptr, 0));
        THROW_IF_WIN32_BOOL_FALSE(CreatePipe(outRead.addressof(), outWrite.addressof(), nullptr, 0));
        sink.input = inWrite.get();

        const auto self = GetCurrentProcess();
        const auto cpu0 = ProcessCpuMs(self);
        const auto t0 = NowMs();

        HPCON hpc{};
        THROW_IF_FAILED(ConptyCreatePseudoConsole({ static_cast<SHORT>(kCols), static_cast<SHORT>(kRows) }, inRead.get(), outWrite.get(), 0, &hpc));
        inRead.reset();
        outWrite.reset();
        wil::unique_handle conhost;
        THROW_IF_WIN32_BOOL_FALSE(DuplicateHandle(self, reinterpret_cast<PseudoConsoleLayout*>(hpc)->hConPtyProcess, self, conhost.addressof(), PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, 0));
        ReportPtyServer(conhost.get());

        std::thread reader([&] {
            std::vector<char> buf(128 * 1024);
            for (;;)
            {
                DWORD read = 0;
                if (!ReadFile(outRead.get(), buf.data(), static_cast<DWORD>(buf.size()), &read, nullptr) || read == 0)
                {
                    break;
                }
                sink.Utf8({ buf.data(), read });
            }
        });

        auto child = Spawn(hpc, cmdline);
        // Like ConptyConnection: let conhost exit once the last client is gone.
        ConptyReleasePseudoConsole(hpc);
        if (script)
        {
            RunScript(*script, inWrite.get(), hpc, sink);
        }
        WaitChild(child, script != nullptr);
        reader.join();
        sink.input = nullptr;
        WaitForSingleObject(conhost.get(), 5000);
        const auto t1 = NowMs();

        r.wallMs = t1 - t0;
        r.dataMs = sink.lastDataMs - sink.firstDataMs;
        r.hostCpuMs = ProcessCpuMs(self) - cpu0;
        r.conhostCpuMs = ProcessCpuMs(conhost.get());
        r.writerCpuMs = ProcessCpuMs(child.pi.hProcess);
        GetExitCodeProcess(child.pi.hProcess, &r.exitCode);
        ConptyClosePseudoConsole(hpc);
        return r;
    }

    Result BenchInproc(Sink& sink, const std::wstring& cmdline, InprocServer** outServer = nullptr)
    {
        Result r;
        const auto self = GetCurrentProcess();
        const auto cpu0 = ProcessCpuMs(self);
        const auto t0 = NowMs();

        auto server = std::make_unique<InprocServer>(sink);
        THROW_IF_NTSTATUS_FAILED(DeviceHandle::CreateServerHandle(&server->server, FALSE));
        wil::unique_handle serverHandle{ server->server };
        HANDLE ref = nullptr;
        THROW_IF_NTSTATUS_FAILED(DeviceHandle::CreateClientHandle(&ref, server->server, L"\\Reference", FALSE));

        wil::unique_event inputAvailable{ wil::EventOptions::ManualReset };
        CD_IO_SERVER_INFORMATION info{ inputAvailable.get() };
        server->Ioctl(IOCTL_CONDRV_SET_SERVER_INFORMATION, &info, sizeof(info), nullptr, 0);

        // Package our own \Reference into an HPCON so kernelbase connects the child to *this* process.
        wil::unique_handle signalRead, signalWrite;
        THROW_IF_WIN32_BOOL_FALSE(CreatePipe(signalRead.addressof(), signalWrite.addressof(), nullptr, 0));
        HPCON hpc{};
        wil::unique_handle selfReal;
        THROW_IF_WIN32_BOOL_FALSE(DuplicateHandle(self, self, self, selfReal.addressof(), 0, FALSE, DUPLICATE_SAME_ACCESS));
        THROW_IF_FAILED(ConptyPackPseudoConsole(selfReal.get(), ref, signalWrite.get(), &hpc));

        std::thread io([&] { server->Run(); });
        auto child = Spawn(hpc, cmdline);
        ConptyReleasePseudoConsole(hpc); // closes our \Reference
        io.join();
        WaitForSingleObject(child.pi.hProcess, INFINITE);
        const auto t1 = NowMs();

        r.wallMs = t1 - t0;
        r.dataMs = sink.lastDataMs - sink.firstDataMs;
        r.hostCpuMs = ProcessCpuMs(self) - cpu0;
        r.writerCpuMs = ProcessCpuMs(child.pi.hProcess);
        GetExitCodeProcess(child.pi.hProcess, &r.exitCode);
        HeapFree(GetProcessHeap(), 0, hpc); // don't ConptyClosePseudoConsole: its "conhost" is us.

        if (outServer)
        {
            *outServer = server.release();
        }
        return r;
    }

    // Scripted interactive input. One step per line:
    //   sleep <ms> | send <text> (escapes: \r \n \t \e \\ \xHH) | resize <cols> <rows>
    std::string Unescape(std::wstring_view s)
    {
        std::string out;
        for (size_t i = 0; i < s.size(); ++i)
        {
            if (s[i] != L'\\' || i + 1 == s.size())
            {
                const auto u8 = til::u16u8(s.substr(i, 1));
                out += u8;
                continue;
            }
            switch (s[++i])
            {
            case L'r': out += '\r'; break;
            case L'n': out += '\n'; break;
            case L't': out += '\t'; break;
            case L'e': out += '\x1b'; break;
            case L'x':
                out += static_cast<char>(std::wcstoul(std::wstring{ s.substr(i + 1, 2) }.c_str(), nullptr, 16));
                i += 2;
                break;
            default: out += static_cast<char>(s[i]); break;
            }
        }
        return out;
    }

    std::vector<std::wstring> LoadScript(const wchar_t* path)
    {
        std::vector<std::wstring> lines;
        std::wifstream f{ path };
        for (std::wstring line; std::getline(f, line);)
        {
            if (!line.empty() && line.back() == L'\r')
            {
                line.pop_back();
            }
            if (!line.empty() && line[0] != L'#')
            {
                lines.emplace_back(std::move(line));
            }
        }
        return lines;
    }

    void RunScript(const std::vector<std::wstring>& lines, HANDLE input, HPCON hpc, Sink& sink)
    {
        for (const auto& line : lines)
        {
            if (line.starts_with(L"sleep "))
            {
                Sleep(std::wcstoul(line.c_str() + 6, nullptr, 10));
            }
            else if (line.starts_with(L"send "))
            {
                const auto bytes = Unescape(std::wstring_view{ line }.substr(5));
                DWORD written = 0;
                WriteFile(input, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
            }
            else if (line.starts_with(L"resize "))
            {
                wchar_t* end = nullptr;
                const auto cols = static_cast<SHORT>(std::wcstol(line.c_str() + 7, &end, 10));
                const auto rows = static_cast<SHORT>(std::wcstol(end, nullptr, 10));
                sink.Resize(cols, rows);
                LOG_IF_FAILED(ConptyResizePseudoConsole(hpc, { cols, rows }));
            }
        }
    }

    void WaitChild(ChildProcess& child, bool scripted)
    {
        if (WaitForSingleObject(child.pi.hProcess, scripted ? 30000 : INFINITE) != WAIT_OBJECT_0)
        {
            fwprintf(stderr, L"child did not exit within 30s; terminating\n");
            TerminateProcess(child.pi.hProcess, 0xdead);
            WaitForSingleObject(child.pi.hProcess, INFINITE);
        }
    }

    // ---------------------------------------------------------------------------------------------
    // Milestone 1: conhost's real host+server code (OpenConsoleInproc.dll) running inside this process.
    // ---------------------------------------------------------------------------------------------
    using PFN_InprocStart = HRESULT(WINAPI*)(COORD, HANDLE, HANDLE, DWORD, HANDLE*, HANDLE*, HANDLE*);

    PFN_InprocStart LoadInprocDll()
    {
        std::wstring src;
        if (const auto env = wil::TryGetEnvironmentVariableW<std::wstring>(L"INPROC_DLL"); !env.empty())
        {
            src = env;
        }
        else
        {
            auto self = SelfPath();
            src = self.substr(0, self.find_last_of(L'\\') + 1) + L"OpenConsoleInproc.dll";
        }
        // conhost's state is per-module globals, so each session loads its own copy of the DLL.
        std::wstring dir = wil::GetEnvironmentVariableW<std::wstring>(L"TEMP") + L"\\wt-inproc\\";
        CreateDirectoryW(dir.c_str(), nullptr);
        const auto copy = dir + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()) + L".dll";
        THROW_IF_WIN32_BOOL_FALSE(CopyFileW(src.c_str(), copy.c_str(), FALSE));
        const auto mod = LoadLibraryExW(copy.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        THROW_LAST_ERROR_IF_NULL(mod);
        const auto start = reinterpret_cast<PFN_InprocStart>(GetProcAddress(mod, "InprocConptyStart"));
        THROW_LAST_ERROR_IF_NULL(start);
        return start;
    }

    Result BenchHostDll(Sink& sink, const std::wstring& cmdline, const std::vector<std::wstring>* script)
    {
        Result r;
        const auto start = LoadInprocDll();

        wil::unique_handle inRead, inWrite, outRead, outWrite;
        THROW_IF_WIN32_BOOL_FALSE(CreatePipe(inRead.addressof(), inWrite.addressof(), nullptr, 0));
        THROW_IF_WIN32_BOOL_FALSE(CreatePipe(outRead.addressof(), outWrite.addressof(), nullptr, 0));
        sink.input = inWrite.get();

        const auto self = GetCurrentProcess();
        const auto cpu0 = ProcessCpuMs(self);
        const auto t0 = NowMs();

        std::thread reader([&] {
            std::vector<char> buf(128 * 1024);
            for (;;)
            {
                DWORD read = 0;
                if (!ReadFile(outRead.get(), buf.data(), static_cast<DWORD>(buf.size()), &read, nullptr) || read == 0)
                {
                    break;
                }
                sink.Utf8({ buf.data(), read });
            }
        });

        HANDLE ref = nullptr, signal = nullptr, exited = nullptr;
        THROW_IF_FAILED(start({ static_cast<SHORT>(kCols), static_cast<SHORT>(kRows) }, inRead.get(), outWrite.get(), 0, &ref, &signal, &exited));
        inRead.reset();
        outWrite.reset();
        wil::unique_handle exitedWait;
        THROW_IF_WIN32_BOOL_FALSE(DuplicateHandle(self, exited, self, exitedWait.addressof(), 0, FALSE, DUPLICATE_SAME_ACCESS));
        HPCON hpc{};
        THROW_IF_FAILED(ConptyPackPseudoConsole(exited, ref, signal, &hpc));

        auto child = Spawn(hpc, cmdline);
        ConptyReleasePseudoConsole(hpc);
        if (script)
        {
            RunScript(*script, inWrite.get(), hpc, sink);
        }
        WaitChild(child, script != nullptr);
        // The server runs down once its last client is gone; then make sure the reader sees the end.
        const auto rundown = WaitForSingleObject(exitedWait.get(), 5000);
        Sleep(50);
        CancelIoEx(outRead.get(), nullptr);
        reader.join();
        const auto t1 = NowMs();

        r.wallMs = t1 - t0;
        r.dataMs = sink.lastDataMs - sink.firstDataMs;
        r.hostCpuMs = ProcessCpuMs(self) - cpu0;
        r.writerCpuMs = ProcessCpuMs(child.pi.hProcess);
        GetExitCodeProcess(child.pi.hProcess, &r.exitCode);
        if (rundown != WAIT_OBJECT_0)
        {
            fwprintf(stderr, L"warning: in-process server did not run down within 5s\n");
        }
        sink.input = nullptr;
        ConptyClosePseudoConsole(hpc);
        return r;
    }

    void PrintRows(Sink& sink, size_t max)
    {
        const auto rows = sink.Rows();
        const size_t first = rows.size() > max ? rows.size() - max : 0;
        for (size_t i = first; i < rows.size(); ++i)
        {
            wprintf(L"| %s\n", rows[i].c_str());
        }
    }

    std::string Narrow(std::wstring_view w)
    {
        std::string s;
        for (const auto ch : w)
        {
            s.push_back(static_cast<char>(ch));
        }
        return s;
    }
}

int wmain(int argc, wchar_t** argv)
{
    try
    {
        if (argc >= 5 && std::wstring_view{ argv[1] } == L"write")
        {
            return RunWriter(Narrow(argv[2]), std::wcstoul(argv[3], nullptr, 10), argv[4]);
        }
        if (argc >= 6 && std::wstring_view{ argv[1] } == L"bench")
        {
            const std::wstring path = argv[2], sinkName = argv[3], kind = argv[4];
            const size_t mib = std::wcstoul(argv[5], nullptr, 10);
            const std::wstring api = argc >= 7 ? argv[6] : L"file";
            Sink sink{ sinkName == L"null" };
            const auto cmd = L"\"" + SelfPath() + L"\" write " + kind + L" " + std::to_wstring(mib) + L" " + api;
            auto r = path == L"inproc" ? BenchInproc(sink, cmd) : path == L"hostdll" ? BenchHostDll(sink, cmd, nullptr) : BenchConpty(sink, cmd);
            r.path = path;
            r.sink = sinkName;
            r.kind = kind;
            r.api = api;
            r.mib = mib;
            r.bytes = sink.bytes;
            r.hash = sink.null ? 0 : sink.Hash();
            PrintResult(r);
            return 0;
        }
        if (argc >= 5 && std::wstring_view{ argv[1] } == L"run")
        {
            // run <conpty|hostdll> <script|-> <cmdline...>: interactive session driven by a script.
            const std::wstring path = argv[2];
            std::vector<std::wstring> script;
            if (std::wstring_view{ argv[3] } != L"-")
            {
                script = LoadScript(argv[3]);
            }
            std::wstring cmd;
            for (int i = 4; i < argc; ++i)
            {
                cmd += (i > 4 ? L" " : L"") + std::wstring{ argv[i] };
            }
            Sink sink{ false };
            auto r = path == L"hostdll" ? BenchHostDll(sink, cmd, &script) : BenchConpty(sink, cmd, &script);
            wprintf(L"path=%s exit=%lu wallMs=%.1f bytesIn=%llu cpuMs=%.1f+%.1f bufferHash=%016llx\n",
                    path.c_str(),
                    r.exitCode,
                    r.wallMs,
                    sink.bytes,
                    r.hostCpuMs,
                    r.conhostCpuMs,
                    sink.Hash());
            PrintRows(sink, 60);
            return 0;
        }
        if (argc >= 3 && std::wstring_view{ argv[1] } == L"probe")
        {
            std::wstring cmd;
            for (int i = 2; i < argc; ++i)
            {
                cmd += (i > 2 ? L" " : L"") + std::wstring{ argv[i] };
            }
            Sink sink{ false };
            InprocServer* server = nullptr;
            const auto r = BenchInproc(sink, cmd, &server);
            wprintf(L"exit=%lu wallMs=%.1f bytesIn=%llu\n--- API calls (handled / NOT implemented) ---\n", r.exitCode, r.wallMs, sink.bytes);
            for (auto& [name, c] : server->apiCounts)
            {
                wprintf(L"  %-34hs %6llu %6llu%s\n", name.c_str(), c.first, c.second, c.second ? L"   <-- missing" : L"");
            }
            wprintf(L"--- Terminal buffer (rows written by the in-process server) ---\n");
            const auto rows = sink.Rows();
            const size_t start = rows.size() > 40 ? rows.size() - 40 : 0;
            for (size_t i = start; i < rows.size(); ++i)
            {
                wprintf(L"| %s\n", rows[i].c_str());
            }
            return 0;
        }
        fwprintf(stderr, L"usage: bench <conpty|inproc|hostdll> <terminal|null> <ascii|sgr> <mib> [file|wcw] | run <conpty|hostdll> <script|-> <cmdline> | probe <cmdline>\n");
        return 2;
    }
    catch (...)
    {
        fwprintf(stderr, L"error: 0x%08x\n", static_cast<unsigned>(wil::ResultFromCaughtException()));
        return 1;
    }
}
