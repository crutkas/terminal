// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

// Opt-in startup stack sampler, a companion to StartupTrace.h for when kernel
// ETW sampling (which needs elevation) is unavailable. Set
// WT_STARTUP_SAMPLE=<file path> and the thread that calls Start() is suspended
// and unwound about once per millisecond for a few seconds. The raw return
// addresses (with the same QPC clock as WT_STARTUP_MARK) and the module list
// are written to the file for offline symbolization.
// WT_STARTUP_SAMPLE_ALL=1 instead samples, for two seconds, every thread that
// ran since the previous tick, tagging each sample with " t<thread id>".
// When the variable is unset, Start() costs one environment lookup.
#pragma once

#include <Windows.h>
#include <psapi.h>
#include <cstdio>
#include <cstdint>

namespace Microsoft::Console::Utils::StartupSampler
{
    namespace details
    {
        constexpr int MaxSamples = 2000;
        constexpr int MaxDepth = 96;

        constexpr int MaxSamplesAll = 40000;
        constexpr int MaxThreads = 512;

        struct Sample
        {
            int64_t qpc;
            uint32_t depth;
            uint32_t tid;
            uint64_t pcs[MaxDepth];
        };

        struct State
        {
            HANDLE thread;
            bool all;
            wchar_t path[MAX_PATH];
        };

        // RtlLookupFunctionEntry can block on loader locks held by the suspended
        // thread, so modules are tracked here and .pdata is searched lock-free.
        struct Module
        {
            uint64_t base;
            uint64_t end;
            const RUNTIME_FUNCTION* pdata;
            uint32_t count;
        };
        constexpr long MaxModules = 1024;
        inline Module g_modules[MaxModules];
        inline volatile long g_moduleCount = 0;

        // Loader notifications can arrive on several threads: claim a slot,
        // fill it, then publish it by writing base last.
        inline void AddModule(const void* base, uint32_t size) noexcept
        {
            const auto b = static_cast<const uint8_t*>(base);
            const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(b);
            const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(b + dos->e_lfanew);
            const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
            if (!dir.VirtualAddress)
            {
                return;
            }
            const auto slot = InterlockedIncrement(&g_moduleCount) - 1;
            if (slot >= MaxModules)
            {
                return;
            }
            auto& m = g_modules[slot];
            m.end = reinterpret_cast<uint64_t>(b) + size;
            m.pdata = reinterpret_cast<const RUNTIME_FUNCTION*>(b + dir.VirtualAddress);
            m.count = dir.Size / sizeof(RUNTIME_FUNCTION);
            MemoryBarrier();
            *static_cast<volatile uint64_t*>(&m.base) = reinterpret_cast<uint64_t>(b);
        }

        struct DllNotificationData
        {
            ULONG flags;
            const void* fullName;
            const void* baseName;
            void* dllBase;
            ULONG sizeOfImage;
        };

        inline void CALLBACK OnDllNotification(ULONG reason, const DllNotificationData* data, void*) noexcept
        {
            if (reason == 1 /* LDR_DLL_NOTIFICATION_REASON_LOADED */)
            {
                AddModule(data->dllBase, data->sizeOfImage);
            }
        }

        inline const RUNTIME_FUNCTION* Lookup(uint64_t pc, uint64_t& imageBase) noexcept
        {
            const auto count = g_moduleCount < MaxModules ? g_moduleCount : MaxModules;
            for (long i = 0; i < count; ++i)
            {
                const auto& m = g_modules[i];
                const auto base = *static_cast<const volatile uint64_t*>(&m.base);
                if (!base || pc < base || pc >= m.end)
                {
                    continue;
                }
                imageBase = m.base;
                const auto rva = static_cast<uint32_t>(pc - m.base);
                uint32_t lo = 0, hi = m.count;
                while (lo < hi)
                {
                    const auto mid = (lo + hi) / 2;
                    const auto& f = m.pdata[mid];
                    if (rva < f.BeginAddress)
                    {
                        hi = mid;
                    }
                    else if (rva >= f.EndAddress)
                    {
                        lo = mid + 1;
                    }
                    else
                    {
                        auto entry = &f;
                        if (entry->UnwindData & 1)
                        {
                            entry = reinterpret_cast<const RUNTIME_FUNCTION*>(m.base + (entry->UnwindData & ~1u));
                        }
                        return entry;
                    }
                }
                return nullptr;
            }
            return nullptr;
        }

        // Unwinding runs while the target thread is suspended, so it must not
        // allocate or take locks the target might hold. SEH guards bad frames.
        inline uint32_t Unwind(CONTEXT& ctx, uint64_t* pcs) noexcept
        {
            uint32_t depth = 0;
            __try
            {
                while (depth < MaxDepth && ctx.Rip)
                {
                    pcs[depth++] = ctx.Rip;
                    uint64_t imageBase = 0;
                    const auto entry = Lookup(ctx.Rip, imageBase);
                    if (!entry)
                    {
                        ctx.Rip = *reinterpret_cast<const DWORD64*>(ctx.Rsp);
                        ctx.Rsp += 8;
                        continue;
                    }
                    PVOID handlerData = nullptr;
                    DWORD64 establisherFrame = 0;
                    RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, ctx.Rip, const_cast<PRUNTIME_FUNCTION>(entry), &ctx, &handlerData, &establisherFrame, nullptr);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return depth;
        }

        inline void Write(const State& state, const Sample* samples, int count) noexcept
        {
            const auto file = CreateFileW(&state.path[0], GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                return;
            }
            char line[4096];
            DWORD written;
            HMODULE modules[1024];
            DWORD needed = 0;
            if (K32EnumProcessModules(GetCurrentProcess(), &modules[0], sizeof(modules), &needed))
            {
                const DWORD moduleCount = needed / sizeof(HMODULE) < ARRAYSIZE(modules) ? needed / sizeof(HMODULE) : ARRAYSIZE(modules);
                for (DWORD i = 0; i < moduleCount; ++i)
                {
                    MODULEINFO info{};
                    wchar_t name[MAX_PATH];
                    if (K32GetModuleInformation(GetCurrentProcess(), modules[i], &info, sizeof(info)) &&
                        GetModuleFileNameW(modules[i], &name[0], MAX_PATH))
                    {
                        const auto n = sprintf_s(&line[0], sizeof(line), "M %llx %lx %ls\n", reinterpret_cast<uint64_t>(info.lpBaseOfDll), info.SizeOfImage, &name[0]);
                        if (n > 0)
                        {
                            WriteFile(file, &line[0], static_cast<DWORD>(n), &written, nullptr);
                        }
                    }
                }
            }
            for (int i = 0; i < count; ++i)
            {
                auto n = sprintf_s(&line[0], sizeof(line), "S %lld", samples[i].qpc);
                for (uint32_t d = 0; d < samples[i].depth && n > 0 && n < static_cast<int>(sizeof(line)) - 24; ++d)
                {
                    n += sprintf_s(&line[n], sizeof(line) - n, " %llx", samples[i].pcs[d]);
                }
                if (n > 0 && samples[i].tid)
                {
                    n += sprintf_s(&line[n], sizeof(line) - n, " t%u", samples[i].tid);
                }
                if (n > 0)
                {
                    line[n++] = '\n';
                    WriteFile(file, &line[0], static_cast<DWORD>(n), &written, nullptr);
                }
            }
            CloseHandle(file);
        }

        inline bool SampleThread(HANDLE thread, uint32_t tid, Sample& sample) noexcept
        {
            if (SuspendThread(thread) == static_cast<DWORD>(-1))
            {
                return false;
            }
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
            const auto ok = GetThreadContext(thread, &ctx) != FALSE;
            if (ok)
            {
                LARGE_INTEGER qpc;
                QueryPerformanceCounter(&qpc);
                sample.qpc = qpc.QuadPart;
                sample.tid = tid;
                sample.depth = Unwind(ctx, &sample.pcs[0]);
            }
            ResumeThread(thread);
            return ok;
        }

        // All-threads mode: every thread that consumed cycles during the last
        // tick is sampled, and samples carry the thread id. The thread list is
        // refreshed while nothing is suspended, since Toolhelp allocates.
        inline int RunAll(Sample* samples, HANDLE timer) noexcept
        {
            static HANDLE handles[MaxThreads];
            static DWORD tids[MaxThreads];
            static ULONG64 cycles[MaxThreads];
            int threadCount = 0;
            const auto self = GetCurrentThreadId();
            int count = 0;
            LARGE_INTEGER freq, start, now;
            QueryPerformanceFrequency(&freq);
            QueryPerformanceCounter(&start);
            for (int tick = 0; count < MaxSamplesAll - MaxThreads; ++tick)
            {
                QueryPerformanceCounter(&now);
                if (now.QuadPart - start.QuadPart > freq.QuadPart * 2)
                {
                    break;
                }
                if (tick % 5 == 0)
                {
                    // NtGetNextThread walks only this process; a Toolhelp
                    // snapshot of every thread on the system takes milliseconds.
                    using NextThreadFn = LONG(NTAPI*)(HANDLE, HANDLE, ACCESS_MASK, ULONG, ULONG, PHANDLE);
                    static const auto nextThread = reinterpret_cast<NextThreadFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtGetNextThread"));
                    HANDLE cursor = nullptr;
                    HANDLE next = nullptr;
                    auto cursorKept = false;
                    while (nextThread && nextThread(GetCurrentProcess(), cursor, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, 0, 0, &next) >= 0)
                    {
                        if (cursor && !cursorKept)
                        {
                            CloseHandle(cursor);
                        }
                        const auto tid = GetThreadId(next);
                        auto known = tid == self;
                        for (int i = 0; i < threadCount && !known; ++i)
                        {
                            known = tids[i] == tid;
                        }
                        cursorKept = !known && threadCount < MaxThreads;
                        if (cursorKept)
                        {
                            handles[threadCount] = next;
                            tids[threadCount] = tid;
                            cycles[threadCount] = 0;
                            ++threadCount;
                        }
                        cursor = next;
                    }
                    if (cursor && !cursorKept)
                    {
                        CloseHandle(cursor);
                    }
                }
                LARGE_INTEGER due;
                due.QuadPart = -10000; // 1 ms
                SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(timer, INFINITE);
                for (int i = 0; i < threadCount; ++i)
                {
                    ULONG64 c = 0;
                    if (!QueryThreadCycleTime(handles[i], &c) || c == cycles[i])
                    {
                        continue;
                    }
                    cycles[i] = c;
                    if (SampleThread(handles[i], tids[i], samples[count]))
                    {
                        ++count;
                    }
                }
            }
            return count;
        }

        inline DWORD WINAPI Run(void* param) noexcept
        {
            const auto state = static_cast<State*>(param);
            const auto max = state->all ? MaxSamplesAll : MaxSamples;
            const auto samples = static_cast<Sample*>(VirtualAlloc(nullptr, sizeof(Sample) * max, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
            const auto timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
            if (!samples || !timer)
            {
                return 0;
            }
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
            int count = 0;
            if (state->all)
            {
                count = RunAll(samples, timer);
            }
            while (!state->all && count < MaxSamples)
            {
                LARGE_INTEGER due;
                due.QuadPart = -10000; // 1 ms
                SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(timer, INFINITE);
                if (!SampleThread(state->thread, 0, samples[count]))
                {
                    break;
                }
                ++count;
            }
            Write(*state, samples, count);
            CloseHandle(timer);
            return 0;
        }
    }

    // Samples the calling thread. Diagnostic only; never enabled by default.
    inline void Start() noexcept
    {
        static details::State state{};
        const auto len = GetEnvironmentVariableW(L"WT_STARTUP_SAMPLE", &state.path[0], MAX_PATH);
        if (len == 0 || len >= MAX_PATH)
        {
            return;
        }
        if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &state.thread, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0))
        {
            return;
        }
        state.all = GetEnvironmentVariableW(L"WT_STARTUP_SAMPLE_ALL", nullptr, 0) != 0;
        using RegisterFn = LONG(NTAPI*)(ULONG, decltype(&details::OnDllNotification), void*, void**);
        const auto registerFn = reinterpret_cast<RegisterFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "LdrRegisterDllNotification"));
        void* cookie = nullptr;
        if (!registerFn || registerFn(0, &details::OnDllNotification, nullptr, &cookie) < 0)
        {
            return;
        }
        static HMODULE modules[details::MaxModules];
        DWORD needed = 0;
        if (K32EnumProcessModules(GetCurrentProcess(), &modules[0], sizeof(modules), &needed))
        {
            for (DWORD i = 0; i < needed / sizeof(HMODULE) && i < static_cast<DWORD>(details::MaxModules); ++i)
            {
                MODULEINFO info{};
                if (K32GetModuleInformation(GetCurrentProcess(), modules[i], &info, sizeof(info)))
                {
                    details::AddModule(info.lpBaseOfDll, info.SizeOfImage);
                }
            }
        }
        if (const auto sampler = CreateThread(nullptr, 0, &details::Run, &state, 0, nullptr))
        {
            CloseHandle(sampler);
        }
    }
}
