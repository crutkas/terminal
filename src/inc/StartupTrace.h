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

    inline void Mark(const char* name) noexcept
    {
        const auto file = File();
        if (file == INVALID_HANDLE_VALUE)
        {
            return;
        }
        LARGE_INTEGER qpc;
        QueryPerformanceCounter(&qpc);
        char line[160];
        const auto n = sprintf_s(&line[0], sizeof(line), "%lld %lu %s\n", qpc.QuadPart, GetCurrentThreadId(), name);
        if (n > 0)
        {
            DWORD written;
            WriteFile(file, &line[0], static_cast<DWORD>(n), &written, nullptr);
        }
    }
}

#define WT_STARTUP_MARK(name) ::Microsoft::Console::Utils::StartupTrace::Mark(name)
