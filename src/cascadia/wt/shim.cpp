#include <string>
#include <filesystem>
#include <string_view>
#include <type_traits>
#include <vector>
#include <cstdint>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <appmodel.h>
#include <wil/stl.h>
#include <wil/resource.h>
#include <wil/win32_helpers.h>
#include <til/hash.h>

#ifdef _WIN64
static constexpr ULONG_PTR TERMINAL_HANDOFF_MAGIC = 0x4c414e494d524554; // 'TERMINAL'
#else
static constexpr ULONG_PTR TERMINAL_HANDOFF_MAGIC = 0x4d524554; // 'TERM'
#endif

static void appendHash(std::wstring& s, size_t hash)
{
    wchar_t buf[24];
#ifdef _WIN64
    swprintf_s(buf, L" %016llx", static_cast<unsigned long long>(hash));
#else
    swprintf_s(buf, L" %08x", static_cast<unsigned int>(hash));
#endif
    s += buf;
}

static void appendBytes(std::vector<uint8_t>& out, const void* data, size_t len)
{
    const auto p = static_cast<const uint8_t*>(data);
    out.insert(out.end(), p, p + len);
}

// uint32 length (in wchar_t, including the terminator), then the string and its terminator.
static void appendString(std::vector<uint8_t>& out, const wchar_t* str, size_t len)
{
    const auto count = static_cast<uint32_t>(len + 1);
    appendBytes(out, &count, sizeof(count));
    appendBytes(out, str, len * sizeof(wchar_t));
    const wchar_t nul = 0;
    appendBytes(out, &nul, sizeof(nul));
}

// Fast path for a Terminal that is already running: hand the command line to it from here, exactly as
// WindowsTerminal.exe would right after starting (see WindowEmperor::HandleCommandlineArgs,
// acquireMutexOrAttemptHandoff and serializeHandoffPayload, which this must match), instead of paying
// for a second packaged process start just to forward it. Packaged builds only. Anything unexpected
// returns false and the caller launches WindowsTerminal.exe as before, which handles every case.
static bool tryHandoff(const std::wstring& cmdline, const int showCmd)
{
    std::wstring className;
#if defined(WT_BRANDING_RELEASE)
    className = L"Windows Terminal";
#elif defined(WT_BRANDING_PREVIEW)
    className = L"Windows Terminal Preview";
#elif defined(WT_BRANDING_CANARY)
    className = L"Windows Terminal Canary";
#else
    className = L"Windows Terminal Dev";
#endif

    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    PSID admins = nullptr;
    BOOL isAdmin = FALSE;
    if (!AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &admins))
    {
        return false;
    }
    const auto ok = CheckTokenMembership(nullptr, admins, &isAdmin);
    FreeSid(admins);
    if (!ok)
    {
        return false;
    }
    if (isAdmin)
    {
        className += L" Admin";
    }

    UINT32 length = 0;
    if (GetCurrentPackageFamilyName(&length, nullptr) != ERROR_INSUFFICIENT_BUFFER || length <= 1)
    {
        return false;
    }
    std::wstring family(length, L'\0');
    if (GetCurrentPackageFamilyName(&length, family.data()) != ERROR_SUCCESS)
    {
        return false;
    }
    family.resize(length - 1);
    appendHash(className, til::hash(family));

    DWORD userSize = 0;
    GetTokenInformation(GetCurrentProcessToken(), TokenUser, nullptr, 0, &userSize);
    std::vector<uint8_t> userBuffer(userSize);
    if (!userSize || !GetTokenInformation(GetCurrentProcessToken(), TokenUser, userBuffer.data(), userSize, &userSize))
    {
        return false;
    }
    const auto sid = reinterpret_cast<const TOKEN_USER*>(userBuffer.data())->User.Sid;
    appendHash(className, til::hash(sid, GetLengthSid(sid)));

    // The running instance owns a mutex of the same name. Checking it first keeps the common
    // no-instance path off user32 (delay-loaded): as a GUI process the shim would pass its
    // foreground activation rights on to the WindowsTerminal.exe it starts, which it never did.
    const wil::unique_mutex_nothrow running{ OpenMutexW(SYNCHRONIZE, FALSE, className.c_str()) };
    if (!running)
    {
        return false;
    }

    const auto hwnd = FindWindowW(className.c_str(), nullptr);
    if (!hwnd)
    {
        return false;
    }

    const wil::unique_environstrings_ptr envMem{ GetEnvironmentStringsW() };
    if (!envMem)
    {
        return false;
    }
    auto envEnd = envMem.get();
    while (*envEnd)
    {
        envEnd += wcslen(envEnd) + 1;
    }
    std::wstring cwd(MAX_PATH, L'\0');
    for (;;)
    {
        const auto n = GetCurrentDirectoryW(static_cast<DWORD>(cwd.size()), cwd.data());
        if (n == 0)
        {
            return false;
        }
        if (n < cwd.size())
        {
            cwd.resize(n);
            break;
        }
        cwd.resize(n);
    }

    std::vector<uint8_t> payload;
    appendString(payload, cmdline.c_str(), cmdline.size());
    appendString(payload, envMem.get(), static_cast<size_t>(envEnd - envMem.get()));
    appendString(payload, cwd.c_str(), cwd.size());
    const auto show = static_cast<uint32_t>(showCmd);
    appendBytes(payload, &show, sizeof(show));

    // Background launches must not hand foreground rights to the running instance.
    const auto background = showCmd == SW_SHOWNOACTIVATE || showCmd == SW_SHOWNA ||
                            showCmd == SW_SHOWMINNOACTIVE || showCmd == SW_SHOWMINIMIZED || showCmd == SW_MINIMIZE;
    DWORD processId = 0;
    if (!background && GetWindowThreadProcessId(hwnd, &processId) && processId)
    {
        AllowSetForegroundWindow(processId);
    }

    const COPYDATASTRUCT cds{
        .dwData = TERMINAL_HANDOFF_MAGIC,
        .cbData = static_cast<DWORD>(payload.size()),
        .lpData = payload.data(),
    };
    return SendMessageTimeoutW(hwnd, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds), SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, 5000, nullptr) != 0;
}

#pragma warning(suppress : 26461) // we can't change the signature of wWinMain
int __stdcall wWinMain(HINSTANCE, HINSTANCE, LPWSTR pCmdLine, int)
{
    std::filesystem::path module{ wil::GetModuleFileNameW<std::wstring>(nullptr) };

    // Cache our name (wt, wtd)
    std::wstring ourFilename{ module.filename() };

    // Swap wt[d].exe for WindowsTerminal.exe
    module.replace_filename(L"WindowsTerminal.exe");

    // Append the rest of the commandline to the saved name
    std::wstring cmdline;
    if (FAILED(wil::str_printf_nothrow(cmdline, L"%s %s", ourFilename.c_str(), pCmdLine)))
    {
        return 1;
    }

    // Get our startup info so it can be forwarded
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    GetStartupInfoW(&si);

    // WindowsTerminal.exe would see this as its nCmdShow.
    const int showCmd = WI_IsFlagSet(si.dwFlags, STARTF_USESHOWWINDOW) ? si.wShowWindow : SW_SHOWDEFAULT;
    if (tryHandoff(cmdline, showCmd))
    {
        return 0;
    }

    // Go!
    wil::unique_process_information pi;
    return !CreateProcessW(module.c_str(), cmdline.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
}
