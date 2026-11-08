// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.
//
// Durable diagnostics for tab tear-out and window lifetime. Appends one line
// per event to <LocalState>\tearout.log (or %TEMP%\wt-tearout.log when
// unpackaged), so a field repro can be diagnosed after the fact. Shared by
// TerminalApp and WindowsTerminal; each module appends to the same file.

#pragma once

#include <windows.h>
#include <appmodel.h>
#include <cstdio>
#include <cstdarg>
#include <string>

namespace TearOutLog
{
    inline const std::wstring& LogPath() noexcept
    {
        static const std::wstring path = []() noexcept {
            std::wstring result;
            try
            {
                UINT32 length = 0;
                if (GetCurrentPackageFamilyName(&length, nullptr) == ERROR_INSUFFICIENT_BUFFER)
                {
                    wchar_t localAppData[MAX_PATH]{};
                    if (GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH))
                    {
                        std::wstring family(length, L'\0');
                        if (GetCurrentPackageFamilyName(&length, family.data()) == ERROR_SUCCESS)
                        {
                            family.resize(wcslen(family.c_str()));
                            result = std::wstring{ localAppData } + L"\\Packages\\" + family + L"\\LocalState\\tearout.log";
                        }
                    }
                }
                if (result.empty())
                {
                    wchar_t temp[MAX_PATH]{};
                    GetTempPathW(MAX_PATH, temp);
                    result = std::wstring{ temp } + L"wt-tearout.log";
                }
            }
            catch (...)
            {
            }
            return result;
        }();
        return path;
    }

    inline void Write(const char* text) noexcept
    {
        const auto& path = LogPath();
        if (path.empty())
        {
            return;
        }
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char line[1400];
        const auto n = _snprintf_s(line, _TRUNCATE, "%04u-%02u-%02u %02u:%02u:%02u.%03u pid=%lu tid=%lu %s\r\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentProcessId(), GetCurrentThreadId(), text);
        if (n <= 0)
        {
            return;
        }
        const auto file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
        {
            return;
        }
        DWORD written = 0;
        WriteFile(file, line, static_cast<DWORD>(n), &written, nullptr);
        CloseHandle(file);
    }

    inline void Log(_Printf_format_string_ const char* format, ...) noexcept
    {
        char text[1200];
        va_list args;
        va_start(args, format);
        const auto n = _vsnprintf_s(text, _TRUNCATE, format, args);
        va_end(args);
        if (n != 0)
        {
            Write(text);
        }
    }

    // Logs the reason plus a module+offset call stack, for exit decisions.
    inline void LogWithStack(const char* reason) noexcept
    {
        void* frames[24]{};
        const auto count = RtlCaptureStackBackTrace(1, ARRAYSIZE(frames), frames, nullptr);
        std::string stack;
        try
        {
            for (USHORT i = 0; i < count; ++i)
            {
                HMODULE module{};
                char name[MAX_PATH] = "?";
                if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(frames[i]), &module))
                {
                    char full[MAX_PATH]{};
                    if (GetModuleFileNameA(module, full, MAX_PATH))
                    {
                        const char* base = strrchr(full, '\\');
                        strcpy_s(name, base ? base + 1 : full);
                    }
                }
                char frame[MAX_PATH + 32];
                _snprintf_s(frame, _TRUNCATE, " %s+0x%llx", name, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(frames[i]) - reinterpret_cast<uintptr_t>(module)));
                stack += frame;
            }
        }
        catch (...)
        {
        }
        Log("%s stack:%s", reason, stack.c_str());
    }
}
