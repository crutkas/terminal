// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

// Opt-in diagnostic: logs the shader compiles and links that the in-process
// (lifted) compositor performs. Set WT_EFFECT_PROBE=<existing directory> and
// every D3DCompile issued by the composition effects runtime is timed (QPC,
// same clock as WT_STARTUP_MARK) into <dir>\effects.log, with its source
// saved as <dir>\NNN.hlsl. Shader links by the compositor are logged too.
// When the variable is unset, Start() costs one environment lookup.
#pragma once

#include <Windows.h>
#include <cstdio>
#include <cstdint>
#include <cstring>

namespace Microsoft::Console::Utils::EffectCompileProbe
{
    namespace details
    {
        struct ShaderMacro
        {
            const char* name;
            const char* definition;
        };

        using CompileFn = HRESULT(WINAPI*)(const void*, SIZE_T, const char*, const ShaderMacro*, void*, const char*, const char*, UINT, UINT, void**, void**);
        using CreateLinkerFn = HRESULT(WINAPI*)(void**);
        using LinkFn = HRESULT(STDMETHODCALLTYPE*)(void*, void*, const char*, const char*, UINT, void**, void**);

        inline wchar_t g_dir[MAX_PATH];
        inline HANDLE g_log = INVALID_HANDLE_VALUE;
        inline SRWLOCK g_lock = SRWLOCK_INIT;
        inline CompileFn g_compile = nullptr;
        inline CreateLinkerFn g_createLinker = nullptr;
        inline LinkFn g_link = nullptr;
        inline volatile long g_index = 0;

        inline int64_t Now() noexcept
        {
            LARGE_INTEGER t;
            QueryPerformanceCounter(&t);
            return t.QuadPart;
        }

        inline void Log(const char* text, int len) noexcept
        {
            if (len <= 0)
            {
                return;
            }
            AcquireSRWLockExclusive(&g_lock);
            DWORD written = 0;
            WriteFile(g_log, text, static_cast<DWORD>(len), &written, nullptr);
            ReleaseSRWLockExclusive(&g_lock);
        }

        inline const char* Str(const char* s) noexcept
        {
            return s ? s : "-";
        }

        inline HRESULT WINAPI Compile(const void* src, SIZE_T size, const char* name, const ShaderMacro* defines, void* include, const char* entry, const char* target, UINT flags1, UINT flags2, void** code, void** errors) noexcept
        {
            const auto index = InterlockedIncrement(&g_index);
            const auto t0 = Now();
            const auto hr = g_compile(src, size, name, defines, include, entry, target, flags1, flags2, code, errors);
            const auto t1 = Now();

            wchar_t file[MAX_PATH + 16];
            swprintf_s(file, L"%s\\%03ld.hlsl", g_dir, index);
            const auto h = CreateFileW(file, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE)
            {
                DWORD written = 0;
                for (auto d = defines; d && d->name; ++d)
                {
                    char buf[512];
                    const auto n = sprintf_s(buf, "// #define %s %s\r\n", d->name, Str(d->definition));
                    WriteFile(h, buf, n > 0 ? n : 0, &written, nullptr);
                }
                WriteFile(h, src, static_cast<DWORD>(size), &written, nullptr);
                CloseHandle(h);
            }

            char line[512];
            Log(line, sprintf_s(line, "C %ld %lld %lld t%lu hr=%08lx target=%s entry=%s name=%s len=%zu flags=%x/%x\r\n", index, t0, t1, GetCurrentThreadId(), static_cast<unsigned long>(hr), Str(target), Str(entry), Str(name), size, flags1, flags2));
            return hr;
        }

        inline HRESULT STDMETHODCALLTYPE Link(void* self, void* entry, const char* entryName, const char* target, UINT flags, void** blob, void** errors) noexcept
        {
            const auto t0 = Now();
            const auto hr = g_link(self, entry, entryName, target, flags, blob, errors);
            const auto t1 = Now();
            char line[256];
            Log(line, sprintf_s(line, "L %lld %lld t%lu hr=%08lx target=%s entry=%s\r\n", t0, t1, GetCurrentThreadId(), static_cast<unsigned long>(hr), Str(target), Str(entryName)));
            return hr;
        }

        inline HRESULT WINAPI CreateLinker(void** linker) noexcept
        {
            const auto hr = g_createLinker(linker);
            if (SUCCEEDED(hr) && linker && *linker)
            {
                // ID3D11Linker: IUnknown (3 slots), then Link.
                const auto slot = *static_cast<void***>(*linker) + 3;
                if (*slot != reinterpret_cast<void*>(&Link))
                {
                    DWORD old = 0;
                    if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old))
                    {
                        if (!g_link)
                        {
                            g_link = reinterpret_cast<LinkFn>(*slot);
                        }
                        *slot = reinterpret_cast<void*>(&Link);
                        VirtualProtect(slot, sizeof(void*), old, &old);
                    }
                }
            }
            return hr;
        }

        inline FARPROC WINAPI GetProc(HMODULE module, LPCSTR name) noexcept
        {
            const auto proc = GetProcAddress(module, name);
            if (proc && reinterpret_cast<ULONG_PTR>(name) > 0xffff)
            {
                char line[256];
                Log(line, sprintf_s(line, "G %lld t%lu %s\r\n", Now(), GetCurrentThreadId(), name));
                if (strcmp(name, "D3DCompile") == 0)
                {
                    g_compile = reinterpret_cast<CompileFn>(proc);
                    return reinterpret_cast<FARPROC>(&Compile);
                }
            }
            return proc;
        }

        // Redirects a by-name import of the given module to a hook and returns the
        // original target.
        inline void* PatchImport(void* base, const char* function, void* hook) noexcept
        {
            const auto b = static_cast<uint8_t*>(base);
            const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(b + reinterpret_cast<const IMAGE_DOS_HEADER*>(b)->e_lfanew);
            const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
            if (!dir.VirtualAddress)
            {
                return nullptr;
            }
            void* original = nullptr;
            for (auto desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(b + dir.VirtualAddress); desc->Name; ++desc)
            {
                auto names = reinterpret_cast<const IMAGE_THUNK_DATA64*>(b + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
                auto iat = reinterpret_cast<IMAGE_THUNK_DATA64*>(b + desc->FirstThunk);
                for (; names->u1.AddressOfData; ++names, ++iat)
                {
                    if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal))
                    {
                        continue;
                    }
                    const auto byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(b + names->u1.AddressOfData);
                    if (strcmp(reinterpret_cast<const char*>(&byName->Name[0]), function) != 0)
                    {
                        continue;
                    }
                    DWORD old = 0;
                    if (VirtualProtect(&iat->u1.Function, sizeof(ULONGLONG), PAGE_READWRITE, &old))
                    {
                        original = reinterpret_cast<void*>(iat->u1.Function);
                        iat->u1.Function = reinterpret_cast<ULONGLONG>(hook);
                        VirtualProtect(&iat->u1.Function, sizeof(ULONGLONG), old, &old);
                    }
                }
            }
            return original;
        }

        inline void Patch(void* base, const wchar_t* name, size_t chars) noexcept
        {
            char line[256];
            if (chars == 15 && _wcsnicmp(name, L"wuceffectsi.dll", chars) == 0)
            {
                PatchImport(base, "GetProcAddress", reinterpret_cast<void*>(&GetProc));
                Log(line, sprintf_s(line, "P %lld wuceffectsi\r\n", Now()));
            }
            else if (chars == 12 && _wcsnicmp(name, L"dwmcorei.dll", chars) == 0)
            {
                PatchImport(base, "GetProcAddress", reinterpret_cast<void*>(&GetProc));
                if (const auto original = PatchImport(base, "D3DCreateLinker", reinterpret_cast<void*>(&CreateLinker)))
                {
                    g_createLinker = reinterpret_cast<CreateLinkerFn>(original);
                }
                Log(line, sprintf_s(line, "P %lld dwmcorei\r\n", Now()));
            }
        }

        struct UnicodeString
        {
            USHORT length;
            USHORT maximumLength;
            const wchar_t* buffer;
        };

        struct DllNotificationData
        {
            ULONG flags;
            const UnicodeString* fullName;
            const UnicodeString* baseName;
            void* dllBase;
            ULONG sizeOfImage;
        };

        inline void CALLBACK OnDllNotification(ULONG reason, const DllNotificationData* data, void*) noexcept
        {
            if (reason == 1 /* LDR_DLL_NOTIFICATION_REASON_LOADED */ && data->baseName)
            {
                Patch(data->dllBase, data->baseName->buffer, data->baseName->length / sizeof(wchar_t));
            }
        }
    }

    // Diagnostic only; never enabled by default.
    inline void Start() noexcept
    {
        const auto len = GetEnvironmentVariableW(L"WT_EFFECT_PROBE", &details::g_dir[0], MAX_PATH);
        if (len == 0 || len >= MAX_PATH - 16)
        {
            return;
        }
        wchar_t file[MAX_PATH + 16];
        swprintf_s(file, L"%s\\effects.log", details::g_dir);
        details::g_log = CreateFileW(file, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (details::g_log == INVALID_HANDLE_VALUE)
        {
            return;
        }
        using RegisterFn = LONG(NTAPI*)(ULONG, decltype(&details::OnDllNotification), void*, void**);
        const auto registerFn = reinterpret_cast<RegisterFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "LdrRegisterDllNotification"));
        void* cookie = nullptr;
        if (!registerFn || registerFn(0, &details::OnDllNotification, nullptr, &cookie) < 0)
        {
            return;
        }
        for (const auto name : { L"wuceffectsi.dll", L"dwmcorei.dll" })
        {
            if (const auto module = GetModuleHandleW(name))
            {
                details::Patch(module, name, wcslen(name));
            }
        }
    }
}
