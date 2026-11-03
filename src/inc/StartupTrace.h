// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

// Opt-in startup timeline. Set WT_STARTUP_TRACE=<file path> and each
// WT_STARTUP_MARK("name") appends "<qpc> <tid> <name>" to that file.
// When the variable is unset this costs one cached branch per mark.
#pragma once

#include <Windows.h>
#include <cstdio>

namespace Microsoft::Console::Utils::StartupTrace
{
    inline HANDLE File() noexcept
    {
        static const HANDLE file = []() noexcept {
            wchar_t path[MAX_PATH];
            const auto len = GetEnvironmentVariableW(L"WT_STARTUP_TRACE", &path[0], MAX_PATH);
            if (len == 0 || len >= MAX_PATH)
            {
                return INVALID_HANDLE_VALUE;
            }
            return CreateFileW(&path[0], FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        }();
        return file;
    }

    inline void MarkAt(long long qpc, const char* name) noexcept
    {
        const auto file = File();
        if (file == INVALID_HANDLE_VALUE)
        {
            return;
        }
        char line[160];
        const auto n = sprintf_s(&line[0], sizeof(line), "%lld %lu %s\n", qpc, GetCurrentThreadId(), name);
        if (n > 0)
        {
            DWORD written;
            WriteFile(file, &line[0], static_cast<DWORD>(n), &written, nullptr);
        }
    }

    inline void Mark(const char* name) noexcept
    {
        if (File() == INVALID_HANDLE_VALUE)
        {
            return;
        }
        LARGE_INTEGER qpc;
        QueryPerformanceCounter(&qpc);
        MarkAt(qpc.QuadPart, name);
    }

    // Emits "processCreated" at the kernel's process creation time, translated
    // onto the QPC clock, so time spent before any of our code runs is visible.
    inline void MarkProcessCreated() noexcept
    {
        if (File() == INVALID_HANDLE_VALUE)
        {
            return;
        }
        FILETIME created, exited, kernel, user, now;
        LARGE_INTEGER qpc, freq;
        GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
        GetSystemTimePreciseAsFileTime(&now);
        QueryPerformanceCounter(&qpc);
        QueryPerformanceFrequency(&freq);
        const auto ft = [](const FILETIME& f) { return (static_cast<long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
        const auto ago100ns = ft(now) - ft(created);
        MarkAt(qpc.QuadPart - ago100ns * freq.QuadPart / 10'000'000, "processCreated");
    }
}

#define WT_STARTUP_MARK(name) ::Microsoft::Console::Utils::StartupTrace::Mark(name)
