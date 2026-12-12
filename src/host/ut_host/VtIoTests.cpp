// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "precomp.h"

#include "CommonState.hpp"
#include "../_stream.h"
#include "../directio.h"
#include "../misc.h"
#include "../../terminal/adapter/InteractDispatch.hpp"
#include "../../terminal/parser/InputStateMachineEngine.hpp"
#include "../../terminal/parser/OutputStateMachineEngine.hpp"
#include "../inproc/InprocSnapshot.h"

#include <functional>
#include <optional>
#include <thread>

using namespace WEX::Common;
using namespace WEX::Logging;
using namespace WEX::TestExecution;

using namespace Microsoft::Console::Interactivity;
using namespace Microsoft::Console;
using namespace Microsoft::Console::VirtualTerminal;
using namespace Microsoft::Console::Render;
using namespace Microsoft::Console::Types;

static constexpr WORD red = FOREGROUND_RED | BACKGROUND_GREEN;
static constexpr WORD blu = FOREGROUND_BLUE | BACKGROUND_GREEN;

constexpr CHAR_INFO ci_red(wchar_t ch) noexcept
{
    return { ch, red };
}

constexpr CHAR_INFO ci_blu(wchar_t ch) noexcept
{
    return { ch, blu };
}

#define cup(y, x) "\x1b[" #y ";" #x "H" // CUP: Cursor Position
#define deccra(t, l, b, r, y, x) "\x1b[" #t ";" #l ";" #b ";" #r ";;" #y ";" #x "$v" // DECCRA: Copy Rectangular Area
#define decfra(ch, t, l, b, r) "\x1b[" #ch ";" #t ";" #l ";" #b ";" #r "$x"
#define decawm(h) "\x1b[?7" #h // DECAWM: Autowrap Mode
#define decsc() "\x1b\x37" // DECSC: DEC Save Cursor (+ attributes)
#define decrc() "\x1b\x38" // DECRC: DEC Restore Cursor (+ attributes)

// Makes the bytes of a test failure readable.
static std::wstring escapeBytes(std::string_view str)
{
    std::wstring result;
    for (const auto ch : str)
    {
        const auto byte = static_cast<uint8_t>(ch);
        if (byte >= 0x20 && byte < 0x7F && byte != '\\')
        {
            result.push_back(static_cast<wchar_t>(byte));
        }
        else
        {
            wchar_t buf[8];
            swprintf_s(buf, L"\\x%02X", static_cast<unsigned>(byte));
            result.append(buf);
        }
    }
    return result;
}

// The escape sequences that ci_red() / ci_blu() result in.
#define sgr_red(s) "\x1b[0;31;42m" s
#define sgr_blu(s) "\x1b[0;34;42m" s
// What the default attributes `FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED` result in.
#define sgr_rst() "\x1b[0m"

static constexpr std::wstring_view s_initialContentVT{
    // clang-format off
    L""
    sgr_red("AB") sgr_blu("ab") sgr_red("CD") sgr_blu("cd") "\r\n"
    sgr_red("EF") sgr_blu("ef") sgr_red("GH") sgr_blu("gh") "\r\n"
    sgr_blu("ij") sgr_red("IJ") sgr_blu("kl") sgr_red("KL") "\r\n"
    sgr_blu("mn") sgr_red("MN") sgr_blu("op") sgr_red("OP")
    // clang-format on
};

static constexpr std::wstring_view s_initialContentVTWide{
    // clang-format off
    L""
    sgr_red("〇") sgr_blu("一") sgr_red("二") sgr_blu("三") "\r\n"
    sgr_red("四") sgr_blu("五") sgr_red("六") sgr_blu("七") "\r\n"
    sgr_blu("八") sgr_red("九") sgr_blu("十") sgr_red("百") "\r\n"
    sgr_blu("千") sgr_red("万") sgr_blu("億") sgr_red("兆")
    // clang-format on
};

class ::Microsoft::Console::VirtualTerminal::VtIoTests
{
    BEGIN_TEST_CLASS(VtIoTests)
        TEST_CLASS_PROPERTY(L"IsolationLevel", L"Class")
    END_TEST_CLASS()

    CommonState commonState;
    ApiRoutines routines;
    SCREEN_INFORMATION* screenInfo = nullptr;
    wil::unique_hfile rx;
    char rxBuf[4096];

    std::string_view readOutput() noexcept
    {
        DWORD read = 0;
        ReadFile(rx.get(), &rxBuf[0], sizeof(rxBuf), &read, nullptr);
        return { &rxBuf[0], read };
    }

    void setupInitialContents(bool wide) const
    {
        auto& sm = screenInfo->GetStateMachine();
        sm.ProcessString(L"\033c");
        sm.ProcessString(wide ? s_initialContentVTWide : s_initialContentVT);
        sm.ProcessString(L"\x1b[H" sgr_rst());
    }

    void resetContents() const
    {
        auto& sm = screenInfo->GetStateMachine();
        sm.ProcessString(L"\033c");
    }

    TEST_CLASS_SETUP(ClassSetup)
    {
        wil::unique_hfile tx;
        THROW_IF_WIN32_BOOL_FALSE(CreatePipe(rx.addressof(), tx.addressof(), nullptr, 16 * 1024));

        DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
        THROW_IF_WIN32_BOOL_FALSE(SetNamedPipeHandleState(rx.get(), &mode, nullptr, nullptr));

        commonState.PrepareGlobalInputBuffer();
        commonState.PrepareGlobalScreenBuffer(8, 4, 8, 4);

        auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
        THROW_IF_FAILED(gci.GetVtIo()->_Initialize(nullptr, tx.release(), nullptr));

        screenInfo = &gci.GetActiveOutputBuffer();
        return true;
    }

    TEST_METHOD(DeviceAttributes)
    {
        auto& io = *ServiceLocator::LocateGlobals().getConsoleInformation().GetVtIo();
        const auto cleanup = wil::scope_exit([&] { io.SetDeviceAttributes({}); });

        io.SetDeviceAttributes({});

        StateMachine input{ std::make_unique<InputStateMachineEngine>(std::make_unique<InteractDispatch>()) };
        input.ProcessString(L"\x1b[?61;4;28c");

        VERIFY_IS_TRUE(io.GetDeviceAttributes().test(DeviceAttribute::Sixel));
        VERIFY_IS_TRUE(io.GetDeviceAttributes().test(DeviceAttribute::RectangularAreaOperations));
    }

    TEST_METHOD(SetConsoleCursorPosition)
    {
        THROW_IF_FAILED(routines.SetConsoleCursorPositionImpl(*screenInfo, { 2, 3 }));
        THROW_IF_FAILED(routines.SetConsoleCursorPositionImpl(*screenInfo, { 0, 0 }));
        THROW_IF_FAILED(routines.SetConsoleCursorPositionImpl(*screenInfo, { 7, 3 }));
        THROW_IF_FAILED(routines.SetConsoleCursorPositionImpl(*screenInfo, { 3, 2 }));

        const auto expected = cup(4, 3) cup(1, 1) cup(4, 8) cup(3, 4);
        const auto actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);
    }

    TEST_METHOD(SetConsoleOutputMode)
    {
        const auto initialMode = screenInfo->OutputMode;
        const auto cleanup = wil::scope_exit([=]() {
            screenInfo->OutputMode = initialMode;
        });

        screenInfo->OutputMode = 0;

        THROW_IF_FAILED(routines.SetConsoleOutputModeImpl(*screenInfo, ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN | ENABLE_LVB_GRID_WORLDWIDE)); // DECAWM ✔️
        THROW_IF_FAILED(routines.SetConsoleOutputModeImpl(*screenInfo, ENABLE_PROCESSED_OUTPUT | DISABLE_NEWLINE_AUTO_RETURN | ENABLE_LVB_GRID_WORLDWIDE)); // DECAWM ✖️
        THROW_IF_FAILED(routines.SetConsoleOutputModeImpl(*screenInfo, 0)); // DECAWM ✖️
        THROW_IF_FAILED(routines.SetConsoleOutputModeImpl(*screenInfo, ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT | DISABLE_NEWLINE_AUTO_RETURN | ENABLE_LVB_GRID_WORLDWIDE)); // DECAWM ✔️

        const auto expected =
            decawm(h) // DECAWM ✔️
            decawm(l) // DECAWM ✖️
            decawm(h); // DECAWM ✔️
        const auto actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);
    }

    TEST_METHOD(SetConsoleTitleW)
    {
        std::string_view expected;
        std::string_view actual;

        THROW_IF_FAILED(routines.SetConsoleTitleWImpl(
            L"foobar"));
        expected = "\x1b]0;foobar\x1b\\";
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        THROW_IF_FAILED(routines.SetConsoleTitleWImpl(
            L"foo"
            "\u0001\u001f"
            "bar"));
        expected = "\x1b]0;foo☺▼bar\x1b\\";
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        THROW_IF_FAILED(routines.SetConsoleTitleWImpl(
            L"foo"
            "\u0001\u001f"
            "bar"
            "\u007f\u009f"));
        expected = "\x1b]0;foo☺▼bar⌂?\x1b\\";
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);
    }

    TEST_METHOD(SetConsoleCursorInfo)
    {
        THROW_IF_FAILED(routines.SetConsoleCursorInfoImpl(*screenInfo, 25, false));
        THROW_IF_FAILED(routines.SetConsoleCursorInfoImpl(*screenInfo, 25, true));

        const auto expected = "\x1b[?25l"
                              "\x1b[?25h";
        const auto actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);
    }

    TEST_METHOD(SetConsoleTextAttribute)
    {
        for (WORD i = 0; i < 16; i++)
        {
            THROW_IF_FAILED(routines.SetConsoleTextAttributeImpl(*screenInfo, i | BACKGROUND_RED));
        }

        for (WORD i = 0; i < 16; i++)
        {
            THROW_IF_FAILED(routines.SetConsoleTextAttributeImpl(*screenInfo, i << 4 | FOREGROUND_RED));
        }

        THROW_IF_FAILED(routines.SetConsoleTextAttributeImpl(*screenInfo, FOREGROUND_BLUE | FOREGROUND_RED | FOREGROUND_INTENSITY | BACKGROUND_GREEN | COMMON_LVB_REVERSE_VIDEO));
        THROW_IF_FAILED(routines.SetConsoleTextAttributeImpl(*screenInfo, FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED | COMMON_LVB_REVERSE_VIDEO));

        const auto expected =
            // 16 foreground colors
            "\x1b[0;30;41m"
            "\x1b[0;34;41m"
            "\x1b[0;32;41m"
            "\x1b[0;36;41m"
            "\x1b[0;31;41m"
            "\x1b[0;35;41m"
            "\x1b[0;33;41m"
            "\x1b[0;41m" // <-- default foreground (FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED)
            "\x1b[0;90;41m"
            "\x1b[0;94;41m"
            "\x1b[0;92;41m"
            "\x1b[0;96;41m"
            "\x1b[0;91;41m"
            "\x1b[0;95;41m"
            "\x1b[0;93;41m"
            "\x1b[0;97;41m"
            // 16 background colors
            "\x1b[0;31m" // <-- default background (0)
            "\x1b[0;31;44m"
            "\x1b[0;31;42m"
            "\x1b[0;31;46m"
            "\x1b[0;31;41m"
            "\x1b[0;31;45m"
            "\x1b[0;31;43m"
            "\x1b[0;31;47m"
            "\x1b[0;31;100m"
            "\x1b[0;31;104m"
            "\x1b[0;31;102m"
            "\x1b[0;31;106m"
            "\x1b[0;31;101m"
            "\x1b[0;31;105m"
            "\x1b[0;31;103m"
            "\x1b[0;31;107m"
            // The remaining two calls
            "\x1b[0;7;95;42m"
            "\x1b[0;7m";
        const auto actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);
    }

    TEST_METHOD(WriteConsoleW)
    {
        resetContents();

        size_t written;
        std::string_view expected;
        std::string_view actual;

        THROW_IF_FAILED(routines.WriteConsoleWImpl(*screenInfo, L"", written, nullptr));
        expected = "";
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // Force-wrap because we write up to the last column.
        THROW_IF_FAILED(routines.WriteConsoleWImpl(*screenInfo, L"aaaaaaaa", written, nullptr));
        expected = "aaaaaaaa\r\n";
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // Force-wrap because we write up to the last column, but this time with a tab.
        THROW_IF_FAILED(routines.WriteConsoleWImpl(*screenInfo, L"a\t\r\nb", written, nullptr));
        expected = "a\t\r\n\r\nb";
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);
    }

    // WriteConsoleA with UTF-8 forwards the text it received as is, instead of encoding the UTF-16 it was converted to.
    // That has to be indistinguishable from what WriteConsoleW produces for the same text.
    TEST_METHOD(WriteConsoleAUtf8)
    {
        auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
        const auto initialMode = screenInfo->OutputMode;
        const auto initialCP = gci.OutputCP;
        const auto restore = wil::scope_exit([&]() {
            screenInfo->OutputMode = initialMode;
            gci.OutputCP = initialCP;
            SetConsoleCPInfo(TRUE);
        });
        gci.OutputCP = CP_UTF8;
        SetConsoleCPInfo(TRUE);

        const auto begin = [&](bool noAutoReturn) {
            resetContents();
            screenInfo->OutputMode = initialMode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING;
            WI_UpdateFlag(screenInfo->OutputMode, DISABLE_NEWLINE_AUTO_RETURN, noAutoReturn);
            std::ignore = readOutput();
        };
        const auto writeA = [&](std::string_view text) {
            if (!text.empty())
            {
                size_t read = 0;
                THROW_IF_FAILED(routines.WriteConsoleAImpl(*screenInfo, text, read, nullptr));
                VERIFY_ARE_EQUAL(text.size(), read);
            }
            return std::string{ readOutput() };
        };
        const auto writeW = [&](std::string_view text) {
            if (!text.empty())
            {
                std::wstring wide(text.size(), L'\0');
                const auto len = MultiByteToWideChar(CP_UTF8, 0, text.data(), gsl::narrow<int>(text.size()), wide.data(), gsl::narrow<int>(wide.size()));
                VERIFY_IS_TRUE(len > 0);
                wide.resize(gsl::narrow<size_t>(len));
                size_t read = 0;
                THROW_IF_FAILED(routines.WriteConsoleWImpl(*screenInfo, wide, read, nullptr));
            }
            return std::string{ readOutput() };
        };

        size_t failures = 0;
        const auto fail = [&](const std::wstring& message) {
            if (failures++ < 8)
            {
                Log::Comment(message.c_str());
            }
        };

        // LF is translated to CRLF, unless it's the first character, or already preceded by a CR or LF.
        {
            struct Case
            {
                std::string_view input;
                std::string_view crlf;
            };
            static constexpr Case cases[]{
                { "abc", "abc" },
                { "\n", "\r\n" },
                { "a\nb", "a\r\nb" },
                { "a\r\nb", "a\r\nb" },
                { "a\n\nb", "a\r\n\nb" },
                { "\n\r\n", "\r\n\r\n" },
                { "a\r\n\r\nb", "a\r\n\r\nb" },
                { "\xC3\xA9\n\xE2\x82\xAC\n\xF0\x9F\x98\x80", "\xC3\xA9\r\n\xE2\x82\xAC\r\n\xF0\x9F\x98\x80" },
                // Long enough for the SIMD loop that looks for LFs.
                { "ab\ncd\r\nef\ngh\r\nij\nkl\r\nmn\nop\r\nqr\nst\n", "ab\r\ncd\r\nef\r\ngh\r\nij\r\nkl\r\nmn\r\nop\r\nqr\r\nst\r\n" },
            };

            for (const auto noAutoReturn : { false, true })
            {
                for (const auto& c : cases)
                {
                    begin(noAutoReturn);
                    const auto actual = writeA(c.input);
                    const auto expected = noAutoReturn ? c.input : c.crlf;
                    if (actual != expected)
                    {
                        fail(L"input " + escapeBytes(c.input) + L" noAutoReturn=" + std::to_wstring(noAutoReturn) + L": expected " + escapeBytes(expected) + L" but got " + escapeBytes(actual));
                    }
                }
            }
        }

        uint32_t rng = 0x9E3779B9;
        const auto next = [&](size_t n) {
            rng = rng * 1664525u + 1013904223u;
            return static_cast<size_t>(rng >> 8) % n;
        };
        static constexpr std::string_view pieces[]{ "a", "a", "a", " ", "\r", "\n", "\n", "\xC3\xA9", "\xE2\x82\xAC", "\xF0\x9F\x98\x80" };
        // With noWrap, no line reaches the right edge of the 8 column wide buffer, which makes the expected output simple.
        const auto makeText = [&](size_t target, bool noWrap) {
            std::string text;
            size_t col = 0;
            while (text.size() < target)
            {
                const auto piece = pieces[next(std::size(pieces))];
                if (piece == "\r" || piece == "\n")
                {
                    col = 0;
                }
                else
                {
                    if (noWrap && col + 2 > 6)
                    {
                        text.push_back('\n');
                        col = 0;
                    }
                    col += piece.size() == 4 ? 2 : 1;
                }
                text.append(piece);
            }
            return text;
        };

        std::vector<std::pair<std::string, bool>> texts;
        for (size_t target = 1; target < 72; ++target)
        {
            texts.emplace_back(makeText(target, false), false);
            texts.emplace_back(makeText(target, true), true);
        }
        // Text that has VT sequences in it, which make conhost inject mode changes into the output.
        texts.emplace_back("a\x1b" "cb\nc", false);
        texts.emplace_back("\x1b[?1004h\xC3\xA9\n\xE2\x82\xAC", false);
        texts.emplace_back("\x1b[?9001hx\ny", false);
        texts.emplace_back("x\x1b[20hy\nz\n", false);

        for (const auto noAutoReturn : { false, true })
        {
            for (const auto& [text, noWrap] : texts)
            {
                // An independent implementation of the LF -> CRLF translation.
                if (noWrap)
                {
                    std::string expected;
                    for (size_t i = 0; i < text.size(); ++i)
                    {
                        if (!noAutoReturn && text[i] == '\n' && (i == 0 || (text[i - 1] != '\r' && text[i - 1] != '\n')))
                        {
                            expected.push_back('\r');
                        }
                        expected.push_back(text[i]);
                    }

                    begin(noAutoReturn);
                    const auto actual = writeA(text);
                    if (actual != expected)
                    {
                        fail(L"input " + escapeBytes(text) + L" noAutoReturn=" + std::to_wstring(noAutoReturn) + L": expected " + escapeBytes(expected) + L" but got " + escapeBytes(actual));
                    }
                }

                // The same text is written in two calls, which may end in the middle of a character.
                // In that case WriteConsoleA holds the incomplete character back until the next call.
                for (size_t cut = 0; cut <= text.size(); ++cut)
                {
                    auto split = cut;
                    while (split > 0 && split < text.size() && (static_cast<uint8_t>(text[split]) & 0xC0) == 0x80)
                    {
                        --split;
                    }

                    const std::string_view view{ text };

                    begin(noAutoReturn);
                    // The order of evaluation of the operands of `+` is unspecified (MSVC does it right to left), so these can't be a single expression.
                    auto actual = writeA(view.substr(0, cut));
                    actual += writeA(view.substr(cut));
                    begin(noAutoReturn);
                    auto expected = writeW(view.substr(0, split));
                    expected += writeW(view.substr(split));
                    if (actual != expected)
                    {
                        fail(L"input " + escapeBytes(text) + L" noAutoReturn=" + std::to_wstring(noAutoReturn) + L" cut=" + std::to_wstring(cut) + L": WriteConsoleW produced " + escapeBytes(expected) + L" but WriteConsoleA " + escapeBytes(actual));
                    }
                }
            }
        }

        VERIFY_ARE_EQUAL(size_t{ 0 }, failures);
    }

    // Proves that graphics sequences (Kitty APC, Sixel DCS) emitted by a shell are
    // forwarded verbatim through the ConPTY to the connected terminal, rather than being
    // consumed by conhost. This is what lets a real terminal render shell graphics.
    // Kitty graphics protocol: https://sw.kovidgoyal.net/kitty/graphics-protocol/
    TEST_METHOD(GraphicsSequencesArePassedThroughToConpty)
    {
        resetContents();
        const auto initialMode = screenInfo->OutputMode;
        const auto restoreMode = wil::scope_exit([&]() {
            screenInfo->OutputMode = initialMode;
        });
        screenInfo->OutputMode |= ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING;

        size_t written;

        // A Kitty graphics transmit-and-display APC must appear verbatim downstream.
        const auto kitty = L"\x1b_Ga=T,i=1,f=24,s=1,v=1;/wAA\x1b\\";
        const auto cursorBeforeKitty = screenInfo->GetTextBuffer().GetCursor().GetPosition();
        const auto imageCountBeforeKitty = screenInfo->GetTextBuffer().GetImages().Size();
        const auto imageRevisionBeforeKitty = screenInfo->GetTextBuffer().GetImages().Revision();
        THROW_IF_FAILED(routines.WriteConsoleWImpl(*screenInfo, kitty, written, nullptr));
        const auto kittyOut = std::string{ readOutput() };
        // Byte-for-byte equality: the ENTIRE forwarded output must equal the APC exactly. A
        // substring search would let conhost prepend/append/mutate bytes and still pass. The
        // Kitty APC contains no newline, so conhost does not split it.
        VERIFY_ARE_EQUAL(std::string("\x1b_Ga=T,i=1,f=24,s=1,v=1;/wAA\x1b\\"), kittyOut, L"the Kitty APC must be forwarded verbatim through ConPTY");
        VERIFY_ARE_EQUAL(cursorBeforeKitty, screenInfo->GetTextBuffer().GetCursor().GetPosition(), L"conhost must not move its cursor while forwarding Kitty graphics");
        VERIFY_ARE_EQUAL(imageCountBeforeKitty, screenInfo->GetTextBuffer().GetImages().Size(), L"conhost must not add an image while forwarding Kitty graphics");
        VERIFY_ARE_EQUAL(imageRevisionBeforeKitty, screenInfo->GetTextBuffer().GetImages().Revision(), L"conhost must not mutate image placements while forwarding Kitty graphics");

        resetContents();
        std::ignore = readOutput();

        // A Sixel image DCS must likewise pass through untouched.
        const auto sixel = L"\x1bPq#0;2;100;0;0~\x1b\\";
        THROW_IF_FAILED(routines.WriteConsoleWImpl(*screenInfo, sixel, written, nullptr));
        const auto sixelOut = std::string{ readOutput() };
        // conhost may insert a CRLF before the ST (a documented DCS-wrapping quirk), so the Sixel
        // stream is not byte-identical. Strip any inserted CR/LF and assert the remainder equals
        // the input EXACTLY -- this proves no OTHER mutation, which a substring search would miss.
        auto sixelStripped = sixelOut;
        sixelStripped.erase(std::remove(sixelStripped.begin(), sixelStripped.end(), '\r'), sixelStripped.end());
        sixelStripped.erase(std::remove(sixelStripped.begin(), sixelStripped.end(), '\n'), sixelStripped.end());
        VERIFY_ARE_EQUAL(std::string("\x1bPq#0;2;100;0;0~\x1b\\"), sixelStripped, L"the Sixel DCS must be forwarded verbatim (modulo an inserted CRLF) through ConPTY");
    }

    TEST_METHOD(WriteConsoleOutputW)
    {
        resetContents();

        std::array payload{ ci_red('a'), ci_red('b'), ci_blu('A'), ci_blu('B') };
        const auto target = Viewport::FromDimensions({ 1, 1 }, { 4, 1 });
        Viewport written;
        THROW_IF_FAILED(routines.WriteConsoleOutputWImpl(*screenInfo, payload, target, written));

        const auto expected = decsc() cup(2, 2) sgr_red("ab") sgr_blu("AB") decrc();
        const auto actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);
    }

    TEST_METHOD(WriteConsoleOutputAttribute)
    {
        setupInitialContents(false);

        static constexpr std::array payload{ red, blu, red, blu };
        static constexpr til::point target{ 6, 1 };
        size_t written;
        THROW_IF_FAILED(routines.WriteConsoleOutputAttributeImpl(*screenInfo, payload, target, written));

        const auto expected =
            decsc() //
            cup(2, 7) sgr_red("g") sgr_blu("h") //
            cup(3, 1) sgr_red("i") sgr_blu("j") //
            decrc();
        const auto actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);
    }

    TEST_METHOD(WriteConsoleOutputCharacterW)
    {
        setupInitialContents(false);

        size_t written = 0;
        std::string_view expected;
        std::string_view actual;

        THROW_IF_FAILED(routines.WriteConsoleOutputCharacterWImpl(*screenInfo, L"foobar", { 5, 1 }, written));
        expected =
            decsc() //
            cup(2, 6) sgr_red("f") sgr_blu("oo") //
            cup(3, 1) sgr_blu("ba") sgr_red("r") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(6u, written);
        VERIFY_ARE_EQUAL(expected, actual);

        // Writing past the end of the buffer.
        THROW_IF_FAILED(routines.WriteConsoleOutputCharacterWImpl(*screenInfo, L"foobar", { 5, 3 }, written));
        expected =
            decsc() //
            cup(4, 6) sgr_blu("f") sgr_red("oo") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(3u, written);
        VERIFY_ARE_EQUAL(expected, actual);

        // Writing 3 wide chars while intersecting the last column.
        THROW_IF_FAILED(routines.WriteConsoleOutputCharacterWImpl(*screenInfo, L"✨✅❌", { 5, 1 }, written));
        expected =
            decsc() //
            cup(2, 6) sgr_red("✨") sgr_blu(" ") //
            cup(3, 1) sgr_blu("✅") sgr_red("❌") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(3u, written);
        VERIFY_ARE_EQUAL(expected, actual);
    }

    TEST_METHOD(FillConsoleOutputAttribute)
    {
        size_t cellsModified = 0;
        std::string_view expected;
        std::string_view actual;

        // Writing nothing should produce nothing.
        THROW_IF_FAILED(routines.FillConsoleOutputAttributeImpl(*screenInfo, red, 0, {}, cellsModified, false));
        expected = "";
        actual = readOutput();
        VERIFY_ARE_EQUAL(0u, cellsModified);
        VERIFY_ARE_EQUAL(expected, actual);

        // PowerShell uses ScrollConsoleScreenBufferW + FillConsoleOutputCharacterW to
        // clear the buffer contents and that gets translated to a clear screen sequence.
        // We ignore FillConsoleOutputCharacterW in favor of ScrollConsoleScreenBufferW.
        THROW_IF_FAILED(routines.FillConsoleOutputAttributeImpl(*screenInfo, FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED, 8 * 4, {}, cellsModified, true));
        expected = "";
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        setupInitialContents(false);

        // Writing at the start of a line.
        THROW_IF_FAILED(routines.FillConsoleOutputAttributeImpl(*screenInfo, red, 3, { 0, 0 }, cellsModified, false));
        expected =
            decsc() //
            cup(1, 1) sgr_red("ABa") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(3u, cellsModified);
        VERIFY_ARE_EQUAL(expected, actual);

        // Writing at the end of a line.
        THROW_IF_FAILED(routines.FillConsoleOutputAttributeImpl(*screenInfo, red, 3, { 5, 0 }, cellsModified, false));
        expected =
            decsc() //
            cup(1, 6) sgr_red("Dcd") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(3u, cellsModified);
        VERIFY_ARE_EQUAL(expected, actual);

        // Writing across 2 lines.
        THROW_IF_FAILED(routines.FillConsoleOutputAttributeImpl(*screenInfo, blu, 8, { 4, 1 }, cellsModified, false));
        expected =
            decsc() //
            cup(2, 5) sgr_blu("GHgh") //
            cup(3, 1) sgr_blu("ijIJ") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(8u, cellsModified);
        VERIFY_ARE_EQUAL(expected, actual);
    }

    TEST_METHOD(FillConsoleOutputAttributeWide)
    {
        setupInitialContents(true);

        size_t cellsModified = 0;
        std::string_view expected;
        std::string_view actual;

        // Writing nothing should produce nothing.
        THROW_IF_FAILED(routines.FillConsoleOutputAttributeImpl(*screenInfo, red, 4, { 2, 1 }, cellsModified, false));
        expected =
            decsc() //
            cup(2, 3) sgr_red("五六") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(4u, cellsModified);
        VERIFY_ARE_EQUAL(expected, actual);
    }

    TEST_METHOD(FillConsoleOutputCharacterW)
    {
        size_t cellsModified = 0;
        std::string_view expected;
        std::string_view actual;

        // Writing nothing should produce nothing.
        THROW_IF_FAILED(routines.FillConsoleOutputCharacterWImpl(*screenInfo, L'a', 0, {}, cellsModified, false));
        expected = "";
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // PowerShell uses ScrollConsoleScreenBufferW + FillConsoleOutputCharacterW to
        // clear the buffer contents and that gets translated to a clear screen sequence.
        THROW_IF_FAILED(routines.FillConsoleOutputCharacterWImpl(*screenInfo, L' ', 8 * 4, {}, cellsModified, true));
        expected = "\x1b[H\x1b[2J\x1b[3J";
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        setupInitialContents(false);

        // Writing at the start of a line.
        THROW_IF_FAILED(routines.FillConsoleOutputCharacterWImpl(*screenInfo, L'a', 3, { 0, 0 }, cellsModified, false));
        expected =
            decsc() //
            cup(1, 1) sgr_red("aa") sgr_blu("a") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // Writing at the end of a line.
        THROW_IF_FAILED(routines.FillConsoleOutputCharacterWImpl(*screenInfo, L'b', 3, { 5, 0 }, cellsModified, false));
        expected =
            decsc() //
            cup(1, 6) sgr_red("b") sgr_blu("bb") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // Writing across 2 lines.
        THROW_IF_FAILED(routines.FillConsoleOutputCharacterWImpl(*screenInfo, L'c', 8, { 4, 1 }, cellsModified, false));
        expected =
            decsc() //
            cup(2, 5) sgr_red("cc") sgr_blu("cc") //
            cup(3, 1) sgr_blu("cc") sgr_red("cc") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // Writing 3 wide chars while intersecting the last column.
        THROW_IF_FAILED(routines.FillConsoleOutputCharacterWImpl(*screenInfo, L'✨', 3, { 5, 1 }, cellsModified, false));
        expected =
            decsc() //
            cup(2, 6) sgr_red("✨") sgr_blu(" ") //
            cup(3, 1) sgr_blu("✨") sgr_red("✨") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);
    }

    TEST_METHOD(ScrollConsoleScreenBufferW)
    {
        std::string_view expected;
        std::string_view actual;

        setupInitialContents(false);

        // Scrolling from nowhere to somewhere are no-ops and should not emit anything.
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 0, 0, -1, -1 }, {}, std::nullopt, L' ', 0, false));
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { -10, -10, -9, -9 }, {}, std::nullopt, L' ', 0, false));
        expected = "";
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // Scrolling from somewhere to nowhere should clear the area.
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 0, 0, 1, 1 }, { 10, 10 }, std::nullopt, L' ', red, false));
        expected =
            decsc() //
            cup(1, 1) sgr_red("  ") //
            cup(2, 1) sgr_red("  ") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 0, 0, 7, 3 }, { 0, -1 }, std::nullopt, L' ', red, false));
        expected = decsc() sgr_red("\x1b[H\x1b[1M") decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 0, 0, 7, 3 }, { 0, 2 }, std::nullopt, L' ', blu, false));
        expected = decsc() sgr_blu("\x1b[H\x1b[2L") decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 0, 0, 7, 3 }, { 0, -10 }, std::nullopt, L' ', red, false));
        expected = decsc() sgr_red("\x1b[H\x1b[4M") decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // cmd uses ScrollConsoleScreenBuffer to clear the buffer contents and that gets translated to a clear screen sequence.
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 0, 0, 7, 3 }, { 0, -4 }, std::nullopt, 0, 0, true));
        expected = "\x1b[H\x1b[2J\x1b[3J";
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        //
        //   A   B   a   b   C   D   c   d
        //
        //   E   F   e   f   G   H   g   h
        //
        //   i   j   I   J   k   l   K   L
        //
        //   m   n   M   N   o   p   O   P
        //
        setupInitialContents(false);

        // Scrolling from somewhere to somewhere.
        //
        //     +-------+
        //   A | Z   Z | b   C   D   c   d
        //     |  src  |
        //   E | Z   Z | f   G   H   g   h
        //     +-------+       +-------+
        //   i   j   I   J   k | B   a | L
        //                     |  dst  |
        //   m   n   M   N   o | F   e | P
        //                     +-------+
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 1, 0, 2, 1 }, { 5, 2 }, std::nullopt, L'Z', red, false));
        expected =
            decsc() //
            cup(1, 2) sgr_red("ZZ") //
            cup(2, 2) sgr_red("ZZ") //
            cup(3, 6) sgr_red("B") sgr_blu("a") //
            cup(4, 6) sgr_red("F") sgr_blu("e") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // Same, but with a partially out-of-bounds target and clip rect. Clip rects affect both
        // the source area that gets filled and the target area that gets a copy of the source contents.
        //
        //   A   Z   Z   b   C   D   c   d
        // +---+~~~~~~~~~~~~~~~~~~~~~~~+
        // | E $ z   z | f   G   H   g $ h
        // |   $ src   |           +---$-------+
        // | i $ z   z | J   k   B | E $ L     |
        // +---$-------+           |   $ dst   |
        //   m $ n   M   N   o   F | i $ P     |
        //     +~~~~~~~~~~~~~~~~~~~~~~~+-------+
        //            clip rect
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 0, 1, 2, 2 }, { 6, 2 }, til::inclusive_rect{ 1, 1, 6, 3 }, L'z', blu, false));
        expected =
            decsc() //
            cup(2, 2) sgr_blu("zz") //
            cup(3, 2) sgr_blu("zz") //
            cup(3, 7) sgr_red("E") //
            cup(4, 7) sgr_blu("i") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // Same, but with a partially out-of-bounds source.
        // The boundaries of the buffer act as a clip rect for reading and so only 2 cells get copied.
        //
        //                             +-------+
        //   A   Z   Z   b   C   D   c | Y     |
        //                             |  src  |
        //   E   z   z   f   G   H   g | Y     |
        //                 +---+       +-------+
        //   i   z   z   J | d | B   E   L
        //                 |dst|
        //   m   n   M   N | h | F   i   P
        //                 +---+
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 7, 0, 8, 1 }, { 4, 2 }, std::nullopt, L'Y', red, false));
        expected =
            decsc() //
            cup(1, 8) sgr_red("Y") //
            cup(2, 8) sgr_red("Y") //
            cup(3, 5) sgr_blu("d") //
            cup(4, 5) sgr_blu("h") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // Copying from a partially out-of-bounds source to a partially out-of-bounds target,
        // while source and target overlap and there's a partially out-of-bounds clip rect.
        //
        // Before:
        //                         clip rect
        //                     +~~~~~~~~~~~~~~~+
        // +-------------------$---+           $
        // |     A   Z   Z   b $ C | D   c   Y $
        // |               +---$---+-----------$---+
        // |     E   z   z | f $ G | H   g   Y $   |
        // |          src  |   $   |           $   |
        // |     i   z   z | J $ d | B   E   L $   |
        // |               |   $   |  dst      $   |
        // |     m   n   M | N $ h | F   i   P $   |
        // +---------------|---$---+           $   |
        //                 |   +~~~~~~~~~~~~~~~+   |
        //                 +-----------------------+
        //
        // After:
        //
        // +-----------------------+
        // |     A   Z   Z   b   y | D   c   Y
        // |               +-------+---------------+
        // |     E   z   z | f   A | Z   Z   b     |
        // |               |       |               |
        // |     i   z   z | J   E | z   z   f     |
        // |               |       |               |
        // |     m   n   M | N   i | z   z   J     |
        // +---------------+-------+               |
        //                 |                       |
        //                 +-----------------------+
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { -1, 0, 4, 3 }, { 3, 1 }, til::inclusive_rect{ 4, -1, 7, 9 }, L'y', blu, false));
        expected =
            decsc() //
            cup(1, 5) sgr_blu("y") //
            cup(2, 5) sgr_blu("y") //
            cup(3, 5) sgr_blu("y") //
            cup(4, 5) sgr_blu("y") //
            cup(2, 5) sgr_red("AZZ") sgr_blu("b") //
            cup(3, 5) sgr_red("E") sgr_blu("zzf") //
            cup(4, 5) sgr_blu("izz") sgr_red("J") //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        static constexpr std::array<CHAR_INFO, 8 * 4> expectedContents{ {
            // clang-format off
            ci_red('A'), ci_red('Z'), ci_red('Z'), ci_blu('b'), ci_blu('y'), ci_red('D'), ci_blu('c'), ci_red('Y'),
            ci_red('E'), ci_blu('z'), ci_blu('z'), ci_blu('f'), ci_red('A'), ci_red('Z'), ci_red('Z'), ci_blu('b'),
            ci_blu('i'), ci_blu('z'), ci_blu('z'), ci_red('J'), ci_red('E'), ci_blu('z'), ci_blu('z'), ci_blu('f'),
            ci_blu('m'), ci_blu('n'), ci_red('M'), ci_red('N'), ci_blu('i'), ci_blu('z'), ci_blu('z'), ci_red('J'),
            // clang-format on
        } };
        std::array<CHAR_INFO, 8 * 4> actualContents{};
        Viewport actualContentsRead;
        THROW_IF_FAILED(routines.ReadConsoleOutputWImpl(*screenInfo, actualContents, Viewport::FromDimensions({}, { 8, 4 }), actualContentsRead));
        VERIFY_IS_TRUE(memcmp(expectedContents.data(), actualContents.data(), sizeof(actualContents)) == 0);
    }

    TEST_METHOD(ScrollConsoleScreenBufferW_DECCRA)
    {
        ServiceLocator::LocateGlobals().getConsoleInformation().GetVtIo()->SetDeviceAttributes({ DeviceAttribute::RectangularAreaOperations });
        const auto cleanup = wil::scope_exit([]() {
            ServiceLocator::LocateGlobals().getConsoleInformation().GetVtIo()->SetDeviceAttributes({});
        });

        std::string_view expected;
        std::string_view actual;

        setupInitialContents(false);

        // Scrolling from nowhere to somewhere are no-ops and should not emit anything.
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 0, 0, -1, -1 }, {}, std::nullopt, L' ', 0, false));
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { -10, -10, -9, -9 }, {}, std::nullopt, L' ', 0, false));
        expected = "";
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // Scrolling from somewhere to nowhere should clear the area.
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 0, 0, 1, 1 }, { 10, 10 }, std::nullopt, L' ', red, false));
        expected =
            decsc() //
            sgr_red() //
            decfra(32, 1, 1, 2, 2) // ' ' = 32
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // DL/IL scrolling should be preferred over DECCRA when applicable, because it's cheaper.
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 0, 0, 7, 3 }, { 0, -1 }, std::nullopt, L' ', red, false));
        expected = decsc() sgr_red("\x1b[H\x1b[1M") decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // ...but it doesn't apply with non-space fill characters of course.
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 0, 0, 7, 3 }, { 0, -1 }, std::nullopt, L'Z', red, false));
        expected =
            decsc() //
            sgr_red() //
            deccra(2, 1, 4, 8, 1, 1) //
            decfra(90, 4, 1, 4, 8) //
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // cmd uses ScrollConsoleScreenBuffer to clear the buffer contents and that gets translated to a clear screen sequence.
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 0, 0, 7, 3 }, { 0, -4 }, std::nullopt, 0, 0, true));
        expected = "\x1b[H\x1b[2J\x1b[3J";
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        //
        //   A   B   a   b   C   D   c   d
        //
        //   E   F   e   f   G   H   g   h
        //
        //   i   j   I   J   k   l   K   L
        //
        //   m   n   M   N   o   p   O   P
        //
        setupInitialContents(false);

        // Scrolling from somewhere to somewhere.
        //
        //     +-------+
        //   A | Z   Z | b   C   D   c   d
        //     |  src  |
        //   E | Z   Z | f   G   H   g   h
        //     +-------+       +-------+
        //   i   j   I   J   k | B   a | L
        //                     |  dst  |
        //   m   n   M   N   o | F   e | P
        //                     +-------+
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 1, 0, 2, 1 }, { 5, 2 }, std::nullopt, L'Z', red, false));
        expected =
            decsc() //
            sgr_red() //
            deccra(1, 2, 2, 3, 3, 6) //
            decfra(90, 1, 2, 2, 3) // 'Z' = 90
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // Same, but with a partially out-of-bounds target and clip rect. Clip rects affect both
        // the source area that gets filled and the target area that gets a copy of the source contents.
        //
        //   A   Z   Z   b   C   D   c   d
        // +---+~~~~~~~~~~~~~~~~~~~~~~~+
        // | E $ z   z | f   G   H   g $ h
        // |   $ src   |           +---$-------+
        // | i $ z   z | J   k   B | E $ L     |
        // +---$-------+           |   $ dst   |
        //   m $ n   M   N   o   F | i $ P     |
        //     +~~~~~~~~~~~~~~~~~~~~~~~+-------+
        //            clip rect
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 0, 1, 2, 2 }, { 6, 2 }, til::inclusive_rect{ 1, 1, 6, 3 }, L'z', blu, false));
        expected =
            decsc() //
            sgr_blu() //
            deccra(2, 1, 3, 1, 3, 7) //
            decfra(122, 2, 2, 3, 3) // 'z' = 122
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // Same, but with a partially out-of-bounds source.
        // The boundaries of the buffer act as a clip rect for reading and so only 2 cells get copied.
        //
        //                             +-------+
        //   A   Z   Z   b   C   D   c | Y     |
        //                             |  src  |
        //   E   z   z   f   G   H   g | Y     |
        //                 +---+       +-------+
        //   i   z   z   J | d | B   E   L
        //                 |dst|
        //   m   n   M   N | h | F   i   P
        //                 +---+
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { 7, 0, 8, 1 }, { 4, 2 }, std::nullopt, L'Y', red, false));
        expected =
            decsc() //
            sgr_red() //
            deccra(1, 8, 2, 8, 3, 5) //
            decfra(89, 1, 8, 2, 8) // 'Y' = 89
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        // Copying from a partially out-of-bounds source to a partially out-of-bounds target,
        // while source and target overlap and there's a partially out-of-bounds clip rect.
        //
        // Before:
        //                         clip rect
        //                     +~~~~~~~~~~~~~~~~+
        // +-------------------$---+            $
        // |     A   Z   Z   b $ C | D   c   Y  $
        // |               +---$---+------------$--+
        // |     E   z   z | f $ G | H   g   Y  $  |
        // |          src  |   $   |            $  |
        // |     i   z   z | J $ d | B   E   L  $  |
        // |               |   $   |  dst       $  |
        // |     m   n   M | N $ h | F   i   P  $  |
        // +---------------|---$---+            $  |
        //                 |   +~~~~~~~~~~~~~~~~+  |
        //                 +-----------------------+
        //
        // After:
        //
        // +-----------------------+
        // |     A   Z   Z   b   y | D   c   Y
        // |               +-------+---------------+
        // |     E   z   z | f   A | Z   Z   b     |
        // |               |       |               |
        // |     i   z   z | J   E | z   z   f     |
        // |               |       |               |
        // |     m   n   M | N   i | z   z   J     |
        // +---------------+-------+               |
        //                 |                       |
        //                 +-----------------------+
        THROW_IF_FAILED(routines.ScrollConsoleScreenBufferWImpl(*screenInfo, { -1, 0, 4, 3 }, { 3, 1 }, til::inclusive_rect{ 4, -1, 7, 9 }, L'y', blu, false));
        expected =
            decsc() //
            sgr_blu() //
            deccra(1, 1, 3, 4, 2, 5) //
            decfra(121, 1, 5, 1, 5) // 'y' = 121
            decrc();
        actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);

        static constexpr std::array<CHAR_INFO, 8 * 4> expectedContents{ {
            // clang-format off
            ci_red('A'), ci_red('Z'), ci_red('Z'), ci_blu('b'), ci_blu('y'), ci_red('D'), ci_blu('c'), ci_red('Y'),
            ci_red('E'), ci_blu('z'), ci_blu('z'), ci_blu('f'), ci_red('A'), ci_red('Z'), ci_red('Z'), ci_blu('b'),
            ci_blu('i'), ci_blu('z'), ci_blu('z'), ci_red('J'), ci_red('E'), ci_blu('z'), ci_blu('z'), ci_blu('f'),
            ci_blu('m'), ci_blu('n'), ci_red('M'), ci_red('N'), ci_blu('i'), ci_blu('z'), ci_blu('z'), ci_red('J'),
            // clang-format on
        } };
        std::array<CHAR_INFO, 8 * 4> actualContents{};
        Viewport actualContentsRead;
        THROW_IF_FAILED(routines.ReadConsoleOutputWImpl(*screenInfo, actualContents, Viewport::FromDimensions({}, { 8, 4 }), actualContentsRead));
        VERIFY_IS_TRUE(memcmp(expectedContents.data(), actualContents.data(), sizeof(actualContents)) == 0);
    }

    // This a litmus test whether Read/WriteConsoleOutputWImplHelper properly recognize
    // and reject too small buffers (and inversely permit sufficiently large ones).
    TEST_METHOD(ReadWriteConsoleOutputWithClippedBounds)
    {
        setupInitialContents(false);

        std::array<CHAR_INFO, 6> cells{};
        Viewport result;

        const auto topClipped = Viewport::FromInclusive({ 0, -1, 1, 1 });
        VERIFY_ARE_EQUAL(E_INVALIDARG, ReadConsoleOutputWImplHelper(*screenInfo, std::span{ cells }.first(4), topClipped, result));
        VERIFY_ARE_EQUAL(E_INVALIDARG, WriteConsoleOutputWImplHelper(*screenInfo, std::span{ cells }.first(4), 2, topClipped, result));
        VERIFY_ARE_EQUAL("", readOutput());

        const auto rightClipped = Viewport::FromInclusive({ 7, 0, 8, 2 });
        THROW_IF_FAILED(ReadConsoleOutputWImplHelper(*screenInfo, std::span{ cells }.first(5), rightClipped, result));
        THROW_IF_FAILED(WriteConsoleOutputWImplHelper(*screenInfo, std::span{ cells }.first(5), 2, rightClipped, result));
        readOutput();
    }

    TEST_METHOD(SetConsoleActiveScreenBuffer)
    {
        SCREEN_INFORMATION* screenInfoAlt;

        VERIFY_NT_SUCCESS(SCREEN_INFORMATION::CreateInstance(
            screenInfo->GetViewport().Dimensions(),
            screenInfo->GetDesiredFont(),
            screenInfo->GetCurrentFont(),
            screenInfo->GetBufferSize().Dimensions(),
            screenInfo->GetAttributes(),
            screenInfo->GetPopupAttributes(),
            screenInfo->GetTextBuffer().GetCursor().GetSize(),
            &screenInfoAlt));

        routines.SetConsoleActiveScreenBufferImpl(*screenInfoAlt);
        setupInitialContents(false);
        THROW_IF_FAILED(routines.SetConsoleOutputModeImpl(*screenInfoAlt, ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING));
        readOutput();

        routines.SetConsoleActiveScreenBufferImpl(*screenInfo);

        const auto expected =
            "\x1b[?1049l" // ASB (Alternate Screen Buffer)
            cup(1, 1) sgr_red("AB") sgr_blu("ab") sgr_red("CD") sgr_blu("cd") //
            cup(2, 1) sgr_red("EF") sgr_blu("ef") sgr_red("GH") sgr_blu("gh") //
            cup(3, 1) sgr_blu("ij") sgr_red("IJ") sgr_blu("kl") sgr_red("KL") //
            cup(4, 1) sgr_blu("mn") sgr_red("MN") sgr_blu("op") sgr_red("OP") //
            cup(1, 1) sgr_rst() //
            "\x1b[?25h" // DECTCEM (Text Cursor Enable)
            "\x1b[?7h"; // DECAWM (Autowrap Mode)
        const auto actual = readOutput();
        VERIFY_ARE_EQUAL(expected, actual);
    }

    // In-process direct write: captures what the "terminal" got, and restores the globals afterwards.
    static std::wstring& directSinkText() noexcept
    {
        static std::wstring text;
        return text;
    }

    static void CALLBACK directSink(void*, const wchar_t* text, size_t length)
    {
        directSinkText().append(text, length);
    }

    auto enableDirectWrite()
    {
        auto& g = ServiceLocator::LocateGlobals();
        const auto initialMode = screenInfo->OutputMode;
        screenInfo->OutputMode = ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN;
        resetContents();
        readOutput();
        directSinkText().clear();
        InprocDirectWriteReset();
        g.inprocSinkUtf16 = &directSink;
        return wil::scope_exit([this, &g, initialMode] {
            g.inprocSinkUtf16 = nullptr;
            g.inprocCoherenceSync = nullptr;
            g.inprocCoherenceCompact = nullptr;
            g.inprocCoherenceInvalidate = nullptr;
            g.inprocSnapshotProvider = nullptr;
            g.inprocSnapshotContext = nullptr;
            InprocDirectWriteReset();
            screenInfo->OutputMode = initialMode;
            resetContents();
            readOutput();
        });
    }

    TEST_METHOD(DirectWriteReadBack)
    {
        const auto cleanup = enableDirectWrite();
        static constexpr std::wstring_view text{ L"\x1b[2;3H\x1b[31;42mhello\x1b[m" };

        THROW_IF_FAILED(DoWriteConsole(*screenInfo, text));

        // The terminal got the text exactly once, conhost forwarded nothing and hasn't parsed it yet.
        VERIFY_ARE_EQUAL(text, std::wstring_view{ directSinkText() });
        VERIFY_ARE_EQUAL("", readOutput());
        VERIFY_ARE_EQUAL(text.size(), InprocDirectWritePendingSize());
        VERIFY_ARE_EQUAL(til::point{}, screenInfo->GetTextBuffer().GetCursor().GetPosition());

        // Reading the buffer applies the pending text first.
        std::array<wchar_t, 5> chars{};
        size_t written = 0;
        THROW_IF_FAILED(routines.ReadConsoleOutputCharacterWImpl(*screenInfo, { 2, 1 }, chars, written));
        VERIFY_ARE_EQUAL(size_t{ 5 }, written);
        VERIFY_ARE_EQUAL(std::wstring_view{ L"hello" }, std::wstring_view(chars.data(), written));
        VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());

        std::array<WORD, 5> attrs{};
        THROW_IF_FAILED(routines.ReadConsoleOutputAttributeImpl(*screenInfo, { 2, 1 }, attrs, written));
        VERIFY_ARE_EQUAL(size_t{ 5 }, written);
        for (const auto attr : attrs)
        {
            VERIFY_ARE_EQUAL(red, attr);
        }

        VERIFY_ARE_EQUAL((til::point{ 7, 1 }), screenInfo->GetTextBuffer().GetCursor().GetPosition());

        // The replay itself must not reach the terminal.
        VERIFY_ARE_EQUAL(text, std::wstring_view{ directSinkText() });
        VERIFY_ARE_EQUAL("", readOutput());
    }

    TEST_METHOD(DirectWriteReplayHasNoSideEffects)
    {
        const auto cleanup = enableDirectWrite();
        auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
        const std::wstring initialTitle{ gci.GetTitle() };
        const auto restoreTitle = wil::scope_exit([&] { gci.SetTitle(initialTitle); });
        gci.SetTitle(L"before");
        readOutput();
        // The unit-test globals have no input event, but Flush() and queued replies signal it like the real server does.
        auto& inputEvent = ServiceLocator::LocateGlobals().hInputEvent;
        const auto ownsInputEvent = !inputEvent.is_valid();
        if (ownsInputEvent)
        {
            THROW_IF_FAILED(inputEvent.create(wil::EventOptions::ManualReset));
        }
        const auto releaseInputEvent = wil::scope_exit([&] {
            if (ownsInputEvent)
            {
                inputEvent.reset();
            }
        });
        gci.pInputBuffer->Flush();

        // DA1, DA2, DA3, XTVERSION, DSR (incl. CPR and DECXCPR), DECRQM (ANSI and DEC), OSC 4/10/11 color queries (BEL
        // and ST), BEL, OSC title.
        static constexpr std::wstring_view text{ L"\x1b[c\x1b[>c\x1b[=c\x1b[>q\x1b[5n\x1b[6n\x1b[?6n\x1b[?996n\x1b[2$p\x1b[?25$p"
                                                 L"\x1b]4;1;?\x07\x1b]10;?;?\x1b\\\x07\x1b]0;t\x07ok" };
        THROW_IF_FAILED(DoWriteConsole(*screenInfo, text));
        VERIFY_ARE_EQUAL(std::wstring_view{ L"before" }, gci.GetTitle());

        InprocDirectWriteSync();

        // No echo, no answers, nothing else sent to the terminal; only conhost's own state changed.
        VERIFY_ARE_EQUAL(text, std::wstring_view{ directSinkText() });
        VERIFY_ARE_EQUAL("", readOutput());
        VERIFY_ARE_EQUAL(size_t{ 0 }, gci.pInputBuffer->GetNumberOfReadyEvents());
        VERIFY_ARE_EQUAL(std::wstring_view{ L"t" }, gci.GetTitle());
        VERIFY_ARE_EQUAL((til::point{ 2, 0 }), screenInfo->GetTextBuffer().GetCursor().GetPosition());

        // A second sync has nothing left to apply.
        InprocDirectWriteSync();
        VERIFY_ARE_EQUAL((til::point{ 2, 0 }), screenInfo->GetTextBuffer().GetCursor().GetPosition());
        VERIFY_ARE_EQUAL("", readOutput());
    }

    TEST_METHOD(DirectWriteNarrowLogWidensExactly)
    {
        const auto cleanup = enableDirectWrite();
        // Narrow (<= U+00FF, incl. VT and Latin-1) text first, then a char above U+00FF widens the log; the replay
        // must reproduce every char either way.
        static constexpr std::wstring_view a{ L"\x1b[1;1Hab\xE9\x1b[31mc\x1b[m" };
        static constexpr std::wstring_view b{ L"\x1b[2;1Hx\xFF71y" };
        static constexpr std::wstring_view c{ L"\x1b[3;1Hz\xFF" };
        THROW_IF_FAILED(DoWriteConsole(*screenInfo, a));
        THROW_IF_FAILED(DoWriteConsole(*screenInfo, b));
        THROW_IF_FAILED(DoWriteConsole(*screenInfo, c));
        VERIFY_ARE_EQUAL(a.size() + b.size() + c.size(), InprocDirectWritePendingSize());

        InprocDirectWriteSync();
        VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());
        std::array<wchar_t, 4> chars{};
        size_t written = 0;
        THROW_IF_FAILED(routines.ReadConsoleOutputCharacterWImpl(*screenInfo, { 0, 0 }, chars, written));
        VERIFY_ARE_EQUAL(std::wstring_view{ L"ab\xE9" L"c" }, std::wstring_view(chars.data(), written));
        THROW_IF_FAILED(routines.ReadConsoleOutputCharacterWImpl(*screenInfo, { 0, 1 }, chars, written));
        VERIFY_ARE_EQUAL(std::wstring_view{ L"x\xFF71y " }, std::wstring_view(chars.data(), written));
        THROW_IF_FAILED(routines.ReadConsoleOutputCharacterWImpl(*screenInfo, { 0, 2 }, chars, written));
        VERIFY_ARE_EQUAL(std::wstring_view{ L"z\xFF  " }, std::wstring_view(chars.data(), written));

        // A long narrow log (several replay pieces) is replayed in full. Rewrites one line, so nothing scrolls.
        std::wstring longText;
        for (auto i = 0; i < 10000; ++i)
        {
            longText.append(L"\x1b[4;1Hqqqq");
        }
        longText.append(L"\x1b[4;1Hend");
        THROW_IF_FAILED(DoWriteConsole(*screenInfo, longText));
        InprocDirectWriteSync();
        THROW_IF_FAILED(routines.ReadConsoleOutputCharacterWImpl(*screenInfo, { 0, 3 }, chars, written));
        VERIFY_ARE_EQUAL(std::wstring_view{ L"endq" }, std::wstring_view(chars.data(), written));
        VERIFY_ARE_EQUAL((til::point{ 3, 3 }), screenInfo->GetTextBuffer().GetCursor().GetPosition());
        VERIFY_ARE_EQUAL("", readOutput());
    }

    TEST_METHOD(DirectWriteLogIsBoundedWithoutDroppingText)
    {
        const auto cleanup = enableDirectWrite();
        const std::wstring chunk(64 * 1024, L'x');
        auto& limits = InprocDirectWriteGetLimits();
        limits.hardChars = 3 * chunk.size();

        // A pure writer that never reaches an unlocked boundary: only the hard backstop parses, inside the write.
        for (auto i = 0; i < 10; ++i)
        {
            THROW_IF_FAILED(DoWriteConsole(*screenInfo, chunk));
            VERIFY_IS_LESS_THAN_OR_EQUAL(InprocDirectWritePendingSize(), limits.hardChars);
        }
        VERIFY_IS_GREATER_THAN(InprocDirectWriteGetStats().replays, uint64_t{ 0 });
        THROW_IF_FAILED(DoWriteConsole(*screenInfo, L"\x1b[1;1Hend"));
        VERIFY_ARE_EQUAL(10 * chunk.size() + 9, directSinkText().size());
        VERIFY_ARE_EQUAL("", readOutput());

        std::array<wchar_t, 8> chars{};
        size_t written = 0;
        THROW_IF_FAILED(routines.ReadConsoleOutputCharacterWImpl(*screenInfo, { 0, 0 }, chars, written));
        VERIFY_ARE_EQUAL(std::wstring_view{ L"endxxxxx" }, std::wstring_view(chars.data(), written));
        THROW_IF_FAILED(routines.ReadConsoleOutputCharacterWImpl(*screenInfo, { 0, 3 }, chars, written));
        VERIFY_ARE_EQUAL(std::wstring_view{ L"xxxxxxxx" }, std::wstring_view(chars.data(), written));
        VERIFY_ARE_EQUAL("", readOutput());
    }

    TEST_METHOD(DirectWriteIdleCompactsAndReleasesLog)
    {
        const auto cleanup = enableDirectWrite();
        auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
        auto& limits = InprocDirectWriteGetLimits();
        limits.idleReleaseMs = 200;

        // A writer that stops without reaching a boundary that empties the log: the idle timer catches conhost up
        // (exact replay, since there's no snapshot provider) and gives the buffer back.
        const std::wstring chunk(2 * limits.trustChars, L'x');
        THROW_IF_FAILED(DoWriteConsole(*screenInfo, chunk));
        THROW_IF_FAILED(DoWriteConsole(*screenInfo, L"\x1b[1;1Hend"));

        InprocDirectWriteStats stats{};
        for (auto i = 0; i < 500 && stats.idleReleases == 0; ++i)
        {
            Sleep(10);
            gci.LockConsole();
            stats = InprocDirectWriteGetStats();
            gci.UnlockConsole();
        }
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.idleCompactions);
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.idleReleases);
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.replaysBoundary);
        VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());
        VERIFY_ARE_EQUAL(chunk.size() + 9, directSinkText().size());
        VERIFY_ARE_EQUAL("", readOutput());

        std::array<wchar_t, 8> chars{};
        size_t written = 0;
        THROW_IF_FAILED(routines.ReadConsoleOutputCharacterWImpl(*screenInfo, { 0, 0 }, chars, written));
        VERIFY_ARE_EQUAL(std::wstring_view{ L"endxxxxx" }, std::wstring_view(chars.data(), written));
    }

    static InprocDirectWriteStats lockedStats()
    {
        auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
        gci.LockConsole();
        const auto stats = InprocDirectWriteGetStats();
        gci.UnlockConsole();
        return stats;
    }

    // Rundown: a pending idle release is dropped, and nothing re-arms the timer afterwards.
    TEST_METHOD(DirectWriteIdleStopDropsPendingCallback)
    {
        const auto cleanup = enableDirectWrite();
        auto& limits = InprocDirectWriteGetLimits();
        limits.idleReleaseMs = 200;
        const std::wstring chunk(2 * limits.trustChars, L'x');
        THROW_IF_FAILED(DoWriteConsole(*screenInfo, chunk));

        InprocDirectWriteStopIdleRelease();
        THROW_IF_FAILED(DoWriteConsole(*screenInfo, L"y"));
        Sleep(600);

        const auto stats = lockedStats();
        VERIFY_ARE_EQUAL(uint64_t{ 0 }, stats.idleCompactions);
        VERIFY_ARE_EQUAL(uint64_t{ 0 }, stats.idleReleases);
        VERIFY_ARE_EQUAL(chunk.size() + 1, InprocDirectWritePendingSize());
    }

    // Stop with no timer yet: a later write must not create (and arm) one.
    TEST_METHOD(DirectWriteIdleStopBeforeFirstArm)
    {
        const auto cleanup = enableDirectWrite();
        // Detach and close whatever timer earlier tests left, then start over with none.
        InprocDirectWriteStopIdleRelease();
        InprocDirectWriteReset();
        auto& limits = InprocDirectWriteGetLimits();
        limits.idleReleaseMs = 50;

        InprocDirectWriteStopIdleRelease();
        const std::wstring chunk(2 * limits.trustChars, L'x');
        THROW_IF_FAILED(DoWriteConsole(*screenInfo, chunk));
        Sleep(400);

        const auto stats = lockedStats();
        VERIFY_ARE_EQUAL(uint64_t{ 0 }, stats.idleCompactions);
        VERIFY_ARE_EQUAL(uint64_t{ 0 }, stats.idleReleases);
        VERIFY_ARE_EQUAL(chunk.size(), InprocDirectWritePendingSize());
    }

    // A writer inside armIdleRelease holds the console lock: stop waits for it, and then detaches and disarms the
    // very timer that writer armed, so nothing fires and later writes can't reach the handle.
    TEST_METHOD(DirectWriteIdleStopSerializesWithInFlightArm)
    {
        const auto cleanup = enableDirectWrite();
        auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
        // Close whatever timer earlier tests left, so the writer below has to create it.
        InprocDirectWriteStopIdleRelease();
        InprocDirectWriteReset();
        auto& limits = InprocDirectWriteGetLimits();
        limits.idleReleaseMs = 1000;
        const std::wstring chunk(2 * limits.trustChars, L'x');

        std::atomic<bool> stopped{ false };
        std::optional<std::thread> stopper;
        const auto join = wil::scope_exit([&] {
            if (stopper)
            {
                stopper->join();
            }
        });
        {
            gci.LockConsole();
            const auto unlock = wil::scope_exit([&] { gci.UnlockConsole(); });
            stopper.emplace([&] {
                InprocDirectWriteStopIdleRelease();
                stopped.store(true);
            });
            Sleep(200);
            VERIFY_IS_FALSE(stopped.load());
            // Still under the same lock: creates and arms the timer.
            THROW_IF_FAILED(DoWriteConsole(*screenInfo, chunk));
            VERIFY_IS_FALSE(stopped.load());
        }
        for (auto i = 0; i < 500 && !stopped.load(); ++i)
        {
            Sleep(10);
        }
        VERIFY_IS_TRUE(stopped.load());

        THROW_IF_FAILED(DoWriteConsole(*screenInfo, L"y"));
        Sleep(1500);
        const auto stats = lockedStats();
        VERIFY_ARE_EQUAL(uint64_t{ 0 }, stats.idleCompactions);
        VERIFY_ARE_EQUAL(uint64_t{ 0 }, stats.idleReleases);
        VERIFY_ARE_EQUAL(chunk.size() + 1, InprocDirectWritePendingSize());
    }

    TEST_METHOD(DirectWriteIncoherentReadBackFailsClosed)
    {
        const auto cleanup = enableDirectWrite();
        InprocDirectWriteReset(true);

        std::array<wchar_t, 4> chars{};
        size_t written = 0;
        VERIFY_ARE_EQUAL(HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED), routines.ReadConsoleOutputCharacterWImpl(*screenInfo, { 0, 0 }, chars, written));
        std::array<CHAR_INFO, 4> cells{};
        Viewport read;
        VERIFY_ARE_EQUAL(HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED), routines.ReadConsoleOutputWImpl(*screenInfo, cells, Viewport::FromDimensions({}, { 4, 1 }), read));
    }

    // Lazy coherence (v4). The "terminal" is simulated by snapshots of conhost itself after an exact replay of the
    // same text in the same chunks, i.e. exactly what the v3 behavior (always replay) produces.
    struct FakeTerminal
    {
        const InprocSnapshot::Data* snapshot = nullptr;
        HRESULT hr = S_OK;
        std::function<void()> during;
        // Answers with conhost's own current screen: only meaningful right after a trust replay.
        bool mirror = false;
        int calls = 0;
        int lockedCalls = 0;
    };

    static FakeTerminal& fakeTerminal() noexcept
    {
        static FakeTerminal fake;
        return fake;
    }

    static HRESULT CALLBACK fakeProvider(void* context, UINT32, PFN_InprocConptySnapshotSink sink, void* sinkContext)
    {
        auto& fake = *static_cast<FakeTerminal*>(context);
        fake.calls++;
        if (ServiceLocator::LocateGlobals().getConsoleInformation().IsConsoleLocked())
        {
            fake.lockedCalls++;
        }
        if (fake.during)
        {
            fake.during();
        }
        if (FAILED(fake.hr))
        {
            return fake.hr;
        }
        if (fake.mirror)
        {
            auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
            InprocSnapshot::Data d;
            gci.LockConsole();
            const auto ok = captureConhostNow(d);
            gci.UnlockConsole();
            if (!ok)
            {
                return E_FAIL;
            }
            const auto view = d.View();
            sink(sinkContext, &view);
            return S_OK;
        }
        if (fake.snapshot)
        {
            const auto view = fake.snapshot->View();
            sink(sinkContext, &view);
        }
        return S_OK;
    }

    // Same as _stream.cpp's captureConhost, plus the LNM flag.
    static bool captureConhostNow(InprocSnapshot::Data& d)
    {
        auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
        auto& active = gci.GetActiveOutputBuffer().GetActiveBuffer();
        d = {};
        if (!InprocSnapshot::CaptureScreen(active.GetTextBuffer(), 0, active.GetBufferSize().Height(), d))
        {
            return false;
        }
        auto& stateMachine = gci.GetActiveOutputBuffer().GetStateMachine();
        til::inclusive_rect margins;
        auto lineFeed = false;
        if (!static_cast<OutputStateMachineEngine&>(stateMachine.Engine()).Dispatch().GetCoherenceState(d.state, margins, lineFeed))
        {
            return false;
        }
        d.marginTop = margins.top;
        d.marginBottom = margins.bottom;
        WI_SetFlagIf(d.flags, InprocSnapshot::AltBuffer, &active != &active.GetMainBuffer());
        WI_SetFlagIf(d.flags, InprocSnapshot::ParserGround, stateMachine.IsGround());
        WI_SetFlagIf(d.flags, InprocSnapshot::LineFeedMode, lineFeed);
        return true;
    }

    auto enableSnapshots()
    {
        auto& g = ServiceLocator::LocateGlobals();
        g.inprocSnapshotProvider = &fakeProvider;
        g.inprocSnapshotContext = &fakeTerminal();
        return wil::scope_exit([&g] {
            g.inprocSnapshotProvider = nullptr;
            g.inprocSnapshotContext = nullptr;
            fakeTerminal() = {};
        });
    }

    // Fresh conhost screen, parser, log, stats and fake terminal. trustChars = 1 and replayChars = 0 make every
    // eligible Compact() use the snapshot path.
    void restartDirect()
    {
        auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
        gci.GetActiveOutputBuffer().GetStateMachine().ProcessString(L"\x18\x1b" L"c");
        InprocDirectWriteReset();
        readOutput();
        directSinkText().clear();
        fakeTerminal() = {};
        auto& limits = InprocDirectWriteGetLimits();
        limits.trustChars = 1;
        limits.replayChars = 0;
    }

    void writeDirect(const std::wstring_view text)
    {
        if (!text.empty())
        {
            THROW_IF_FAILED(DoWriteConsole(*screenInfo, text));
        }
    }

    InprocSnapshot::Data replayed(const std::wstring_view text)
    {
        restartDirect();
        writeDirect(text);
        InprocDirectWriteSync();
        InprocSnapshot::Data d;
        VERIFY_IS_TRUE(captureConhostNow(d));
        return d;
    }

    // Rundown while the idle callback is inside the (unlocked) snapshot provider: the stop waits for it without
    // holding the console lock, and once the provider returns and the lock is reacquired, nothing is applied,
    // released or re-armed.
    TEST_METHOD(DirectWriteIdleStopWaitsForRunningCallback)
    {
        const auto cleanup = enableDirectWrite();
        const auto provider = enableSnapshots();
        restartDirect();
        auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
        auto& fake = fakeTerminal();
        auto& limits = InprocDirectWriteGetLimits();
        limits.idleReleaseMs = 50;

        wil::unique_event entered{ wil::EventOptions::ManualReset };
        wil::unique_event release{ wil::EventOptions::ManualReset };
        fake.mirror = true;
        fake.during = [&] {
            entered.SetEvent();
            release.wait(5000);
        };
        writeDirect(L"hello");
        VERIFY_IS_TRUE(entered.wait(5000));

        std::atomic<bool> stopped{ false };
        std::thread stopper{ [&] {
            InprocDirectWriteStopIdleRelease();
            stopped.store(true);
        } };
        const auto join = wil::scope_exit([&] {
            release.SetEvent();
            stopper.join();
        });
        Sleep(200);
        VERIFY_IS_FALSE(stopped.load());
        // The waiting stopper doesn't hold the console lock.
        gci.LockConsole();
        gci.UnlockConsole();

        release.SetEvent();
        for (auto i = 0; i < 500 && !stopped.load(); ++i)
        {
            Sleep(10);
        }
        VERIFY_IS_TRUE(stopped.load());

        auto stats = lockedStats();
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.idleCompactions);
        VERIFY_ARE_EQUAL(uint64_t{ 0 }, stats.idleReleases);
        VERIFY_ARE_EQUAL(uint64_t{ 0 }, stats.trustEstablished);
        VERIFY_ARE_EQUAL(1, fake.calls);
        VERIFY_ARE_EQUAL(0, fake.lockedCalls);

        writeDirect(L"world");
        Sleep(300);
        stats = lockedStats();
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.idleCompactions);
        VERIFY_ARE_EQUAL(1, fake.calls);
    }

    // Prefix -> snapshot -> suffix, against the exact replay of the same chunks and against the uninterrupted text,
    // for every split point of S: inside CSI/ESC/OSC sequences, inside a surrogate pair, and at safe boundaries.
    TEST_METHOD(DirectWriteSnapshotLegacyAttributes)
    {
        const TextAttribute::LegacyBytes legacy{
            0x55, 0xaa, 0, 0, 0x12, 0x34, 0x56, 3, 0xfe, 0, 0, 2, 0x78, 0x9a, 0xbc, 3, 0, 0
        };
        TextAttribute attributes;
        VERIFY_IS_TRUE(TextAttribute::FromLegacyBytes(legacy, attributes));
        UINT8 wire[24]{};
        VERIFY_IS_TRUE(InprocSnapshot::PackAttributes(attributes, wire));
        VERIFY_ARE_EQUAL(0, memcmp(wire, legacy.data(), legacy.size()));
        for (size_t i = legacy.size(); i < sizeof(wire); ++i)
        {
            VERIFY_ARE_EQUAL(UINT8{ 0 }, wire[i]);
        }
        VERIFY_ARE_EQUAL(attributes, InprocSnapshot::UnpackAttributes(wire));

        InprocSnapshot::Data data;
        data.width = data.height = 1;
        memcpy(data.attributes, wire, sizeof(wire));
        INPROC_CONPTY_SNAPSHOT_RUN run{};
        memcpy(run.attributes, wire, sizeof(wire));
        run.length = 1;
        data.runs.push_back(run);
        data.rows.push_back({ 0, 0, 1 });
        data.cells.push_back({ 0, 1, 0, 0 });
        data.text = L"x";
        auto view = data.View();
        VERIFY_ARE_EQUAL(UINT32{ 18 }, view.attributeSize);
        InprocSnapshot::Data copy;
        VERIFY_IS_TRUE(copy.Assign(view));
        VERIFY_IS_TRUE(copy.SameScreen(data));
        view.attributeSize = 14;
        VERIFY_IS_FALSE(copy.Assign(view));
        view = data.View();

        for (const auto offset : { 2, 16 })
        {
            view.attributes[offset] = 1;
            VERIFY_IS_FALSE(copy.Assign(view));
            view.attributes[offset] = 0;
            data.runs[0].attributes[offset] = 1;
            VERIFY_IS_FALSE(copy.Assign(view));
            data.runs[0].attributes[offset] = 0;
        }
        data.runs[0].attributes[7] = 4;
        VERIFY_IS_FALSE(copy.Assign(view));

        for (auto mark = 1; mark < 4; ++mark)
        {
            attributes.SetMarkAttributes(static_cast<MarkKind>(mark));
            VERIFY_IS_FALSE(InprocSnapshot::PackAttributes(attributes, wire));
        }
        attributes.SetMarkAttributes(MarkKind::None);
        attributes.SetHyperlinkId(0xffff);
        VERIFY_IS_FALSE(InprocSnapshot::PackAttributes(attributes, wire));
    }

    TEST_METHOD(DirectWriteSnapshotMatchesReplayAtEverySplit)
    {
        const auto cleanup = enableDirectWrite();
        const auto provider = enableSnapshots();

        // Classifier-eligible only: printables, a surrogate pair, SGR, CUP, DECSTBM, NEL and the queries (DA1 in both
        // forms, DA2, DA3, XTVERSION, DSR/CPR, DECXCPR, DECRQM, OSC 4/10 color queries ended by BEL and ST). The first
        // ends with a printable (REP repeats it); the second with a query (REP repeats nothing).
        snapshotMatchesReplayAtEverySplit(L"ab\x1b[2;3r\x1b[31mcd\x1b[c\x1b[>c\x1b[6n\x1b[2;3H\xD83D\xDE00\x1b[0c\x1b[?6n"
                                          L"\x1b[?25$p\x1b]4;1;?\x07\x1b]10;?\x1b\\\x1b[=c\x1b[>q\x1b[2$p\x1b"
                                          L"Ee");
        snapshotMatchesReplayAtEverySplit(L"ab\x1b[31mc\x1b[5n\x1b]11;?;?\x1b\\");
    }

    void snapshotMatchesReplayAtEverySplit(const std::wstring_view s)
    {
        auto& fake = fakeTerminal();

        // Saves a cursor with a curly, colored underline: ESC 8 in T must restore all of it, which only works if the
        // full saved state agrees (it isn't transferred by a snapshot).
        static constexpr std::wstring_view w0{ L"\x1b[2;2H\x1b[4:3;58:2::255:0:0m\x1b" L"7\x1b[m" };
        // Depends on what a snapshot must carry or keep: REP's character, the saved cursor, the alternate buffer
        // switch and its saved cursor, and the scroll margins.
        static constexpr std::wstring_view t{ L"\x1b[3b\x1b" L"8X\x1b[?1049hY\x1b[?1049lZ\x1b[3;1H\nW" };
        std::wstring all{ w0 };
        all.append(s).append(t);

        const auto reference = [&](const size_t split, InprocSnapshot::Data* pre, InprocSnapshot::Data* mid, InprocSnapshot::Data& end) {
            restartDirect();
            writeDirect(w0);
            InprocDirectWriteSync();
            writeDirect(s.substr(0, split));
            InprocDirectWriteSync();
            if (pre)
            {
                VERIFY_IS_TRUE(captureConhostNow(*pre));
            }
            writeDirect(s.substr(split));
            InprocDirectWriteSync();
            if (mid)
            {
                VERIFY_IS_TRUE(captureConhostNow(*mid));
            }
            writeDirect(t);
            InprocDirectWriteSync();
            VERIFY_IS_TRUE(captureConhostNow(end));
        };

        InprocSnapshot::Data uninterrupted;
        reference(0, nullptr, nullptr, uninterrupted);

        for (size_t i = 0; i <= s.size(); i++)
        {
            Log::Comment(NoThrowString().Format(L"split at %zu", i));
            InprocSnapshot::Data pre, mid, expected, actual;
            reference(i, &pre, &mid, expected);
            // A lone high surrogate at the end of a write is a separate (pre-existing) replay behavior.
            const auto midSurrogate = i > 0 && IS_HIGH_SURROGATE(s[i - 1]);
            if (!midSurrogate)
            {
                VERIFY_IS_TRUE(expected.SameScreen(uninterrupted));
            }

            restartDirect();
            writeDirect(w0);
            InprocDirectWriteSync();
            writeDirect(s.substr(0, i));
            fake.snapshot = &pre;
            InprocDirectWriteCompact(true);
            VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());
            writeDirect(s.substr(i));
            fake.snapshot = &mid;
            InprocDirectWriteCompact(true);
            VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());
            writeDirect(t);
            InprocDirectWriteSync();

            VERIFY_IS_TRUE(captureConhostNow(actual));
            VERIFY_IS_TRUE(actual.SameScreen(expected));
            VERIFY_ARE_EQUAL(0, fake.lockedCalls);
            // The terminal got every byte exactly once, and nothing conhost did reached it.
            VERIFY_ARE_EQUAL(std::wstring_view{ all }, std::wstring_view{ directSinkText() });
            VERIFY_ARE_EQUAL("", readOutput());

            // The suffix is applied as a snapshot only when the prefix ended at a safe boundary.
            const auto boundary = i > 0 && i < s.size() && !midSurrogate && WI_IsFlagSet(pre.flags, InprocSnapshot::ParserGround);
            VERIFY_ARE_EQUAL(boundary ? uint64_t{ 1 } : uint64_t{ 0 }, InprocDirectWriteGetStats().snapshots);
        }
    }


    TEST_METHOD(DirectWriteSnapshotRacesFallBackToReplay)
    {
        const auto cleanup = enableDirectWrite();
        const auto provider = enableSnapshots();
        auto& g = ServiceLocator::LocateGlobals();
        auto& gci = g.getConsoleInformation();
        auto& fake = fakeTerminal();

        const auto pre = replayed(L"ab");
        const auto mid = replayed(L"abcd");
        const auto end = replayed(L"abcdef");

        // Establishes trust with "ab" (one replay plus comparison).
        const auto trustAb = [&] {
            restartDirect();
            writeDirect(L"ab");
            fake.snapshot = &pre;
            InprocDirectWriteCompact(true);
            VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());
        };

        // Unlocked mutations while the terminal is being asked: conhost state changed (cooked echo, PTY signal,
        // output), or another path replayed the log. A stale snapshot is never applied; trust is kept.
        const std::function<void()> races[]{
            [&] {
                gci.LockConsole();
                g.inprocGeneration++;
                gci.UnlockConsole();
            },
            [&] { InprocDirectWriteSync(); },
        };
        for (const auto& race : races)
        {
            trustAb();
            writeDirect(L"cd");
            fake.snapshot = &mid;
            fake.during = race;
            InprocDirectWriteCompact(true);
            fake.during = nullptr;

            const auto stats = InprocDirectWriteGetStats();
            VERIFY_ARE_EQUAL(uint64_t{ 0 }, stats.snapshots);
            VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.fallbacks);
            VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());
            VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());
            InprocSnapshot::Data actual;
            VERIFY_IS_TRUE(captureConhostNow(actual));
            VERIFY_IS_TRUE(actual.SameScreen(mid));
        }

        // A failing terminal (timeout, closed, busy) is only a missed shortcut.
        trustAb();
        writeDirect(L"cd");
        fake.snapshot = &mid;
        InprocDirectWriteCompact(true);
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, InprocDirectWriteGetStats().snapshots);
        writeDirect(L"ef");
        fake.hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        InprocDirectWriteCompact(true);
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, InprocDirectWriteGetStats().snapshots);
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, InprocDirectWriteGetStats().fallbacks);
        VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());
        VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());
        InprocSnapshot::Data actual;
        VERIFY_IS_TRUE(captureConhostNow(actual));
        VERIFY_IS_TRUE(actual.SameScreen(end));
    }

    TEST_METHOD(DirectWriteSnapshotDivergenceUntrusts)
    {
        const auto cleanup = enableDirectWrite();
        const auto provider = enableSnapshots();
        auto& fake = fakeTerminal();

        const auto pre = replayed(L"ab");
        const auto mid = replayed(L"abcd");

        // The terminal saw output conhost didn't log, was resized, is mid-sequence, is on another buffer, is in LNM,
        // or has other adapter state: the screens may differ, so replay and require a fresh comparison.
        const std::function<void(InprocSnapshot::Data&)> divergences[]{
            [](auto& d) { d.externalWrites++; },
            [](auto& d) { d.resizes++; },
            [](auto& d) { WI_ClearFlag(d.flags, InprocSnapshot::ParserGround); },
            [](auto& d) { WI_SetFlag(d.flags, InprocSnapshot::AltBuffer); },
            [](auto& d) { WI_SetFlag(d.flags, InprocSnapshot::LineFeedMode); },
            [](auto& d) { d.state.push_back(L'!'); },
        };
        for (const auto& diverge : divergences)
        {
            restartDirect();
            writeDirect(L"ab");
            fake.snapshot = &pre;
            InprocDirectWriteCompact(true);
            VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());

            auto bad = mid;
            diverge(bad);
            writeDirect(L"cd");
            fake.snapshot = &bad;
            InprocDirectWriteCompact(true);

            const auto stats = InprocDirectWriteGetStats();
            VERIFY_ARE_EQUAL(uint64_t{ 0 }, stats.snapshots);
            VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.fallbacks);
            VERIFY_IS_FALSE(InprocDirectWriteIsTrusted());
            VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());
            InprocSnapshot::Data actual;
            VERIFY_IS_TRUE(captureConhostNow(actual));
            VERIFY_IS_TRUE(actual.SameScreen(mid));
        }

        // A trust attempt against a terminal that doesn't match is refused too.
        restartDirect();
        auto bad = pre;
        bad.state.push_back(L'!');
        writeDirect(L"ab");
        fake.snapshot = &bad;
        InprocDirectWriteCompact(true);
        VERIFY_IS_FALSE(InprocDirectWriteIsTrusted());
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, InprocDirectWriteGetStats().trustAttempts);
        VERIFY_ARE_EQUAL(uint64_t{ 0 }, InprocDirectWriteGetStats().trustEstablished);
    }

    TEST_METHOD(DirectWriteIneligibleTextIsReplayed)
    {
        const auto cleanup = enableDirectWrite();
        const auto provider = enableSnapshots();
        auto& fake = fakeTerminal();

        const auto pre = replayed(L"ab");
        // Mode changes, OSC and private CSI, also when split across writes (and across a replay of the first half).
        const std::wstring_view cases[][2]{
            { L"\x1b[?25lcd", L"" },
            { L"\x1b]0;t\x07" L"cd", L"" },
            { L"\x1b[", L"?25lcd" },
            { L"\x1b]0;", L"t\x07" L"cd" },
            { L"\x1b[4", L"hcd" },
            { L"\xD83D", L"\xDE00" L"cd" },
        };
        for (const auto& c : cases)
        {
            std::wstring all{ L"ab" };
            all.append(c[0]).append(c[1]);
            const auto expected = replayed(all);
            const auto chunked = [&] {
                restartDirect();
                writeDirect(L"ab");
                InprocDirectWriteSync();
                writeDirect(c[0]);
                InprocDirectWriteSync();
                writeDirect(c[1]);
                InprocDirectWriteSync();
                InprocSnapshot::Data d;
                VERIFY_IS_TRUE(captureConhostNow(d));
                return d;
            }();

            restartDirect();
            writeDirect(L"ab");
            fake.snapshot = &pre;
            InprocDirectWriteCompact(true);
            VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());
            VERIFY_ARE_EQUAL(1, fake.calls);

            // The terminal would happily provide a snapshot; it must not be asked.
            fake.snapshot = &expected;
            writeDirect(c[0]);
            InprocDirectWriteCompact(true);
            writeDirect(c[1]);
            InprocDirectWriteCompact(true);
            VERIFY_ARE_EQUAL(1, fake.calls);
            VERIFY_ARE_EQUAL(uint64_t{ 0 }, InprocDirectWriteGetStats().snapshots);
            VERIFY_IS_FALSE(InprocDirectWriteIsTrusted());
            VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());

            InprocSnapshot::Data actual;
            VERIFY_IS_TRUE(captureConhostNow(actual));
            VERIFY_IS_TRUE(actual.SameScreen(chunked));
        }
    }

    // A client's query (DA1 as a benchmark's sync point, or an app probing the terminal mid-output: DA2/DA3, XTVERSION,
    // DSR/CPR, DECRQM, OSC color queries) keeps a trusted log eligible: the next unlocked boundary (the ReadConsoleInput
    // that reads the reply) neither replays the log nor asks for a snapshot, and a snapshot taken right after the query
    // is adopted with the REP character the query left (cleared). Look-alikes that conhost drops without clearing the
    // REP character (sub-parameters) or that aren't well-formed queries are still ineligible and replay at that
    // boundary. Either way conhost ends up exactly where an exact replay of the same text leaves it, and never answers
    // the query itself.
    TEST_METHOD(DirectWriteQueriesKeepLogEligibleAtBoundary)
    {
        const auto cleanup = enableDirectWrite();
        const auto provider = enableSnapshots();
        auto& fake = fakeTerminal();

        const auto pre = replayed(L"ab");
        static constexpr std::wstring_view queries[]{
            L"\x1b[c", L"\x1b[0c", L"\x1b[>c", L"\x1b[=c", L"\x1b[>q", L"\x1b[5n", L"\x1b[6n", L"\x1b[?6n", L"\x1b[?996n",
            L"\x1b[2$p", L"\x1b[?25$p", L"\x1b]4;1;?;2;?\x07", L"\x1b]10;?\x07", L"\x1b]11;?;?\x1b\\", L"\x1b]12;?\x1b\\",
        };
        for (const auto query : queries)
        {
            std::wstring tail{ L"cd" };
            tail.append(query);
            std::wstring all{ L"ab" };
            all.append(tail).append(L"\x1b[2bef");
            const auto atQuery = replayed(L"ab" + tail);
            const auto expected = replayed(all);

            restartDirect();
            writeDirect(L"ab");
            fake.snapshot = &pre;
            InprocDirectWriteCompact(true);
            VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());
            VERIFY_ARE_EQUAL(1, fake.calls);
            const auto before = InprocDirectWriteGetStats();

            // The boundary right after the query (the ReadConsoleInput that reads the reply) neither replays nor asks.
            writeDirect(tail);
            InprocDirectWriteCompact(false);
            VERIFY_ARE_EQUAL(before.replays, InprocDirectWriteGetStats().replays);
            VERIFY_ARE_EQUAL(tail.size(), InprocDirectWritePendingSize());
            VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());
            VERIFY_ARE_EQUAL(1, fake.calls);

            // The terminal's screen as of the query stands in for the text: adopted, not replayed.
            fake.snapshot = &atQuery;
            InprocDirectWriteCompact(true);
            const auto after = InprocDirectWriteGetStats();
            VERIFY_ARE_EQUAL(2, fake.calls);
            VERIFY_ARE_EQUAL(before.snapshots + 1, after.snapshots);
            VERIFY_ARE_EQUAL(before.replays, after.replays);
            VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());
            VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());

            // REP before the next printable uses the REP character the adoption set: the query cleared it, so REP
            // repeats nothing, exactly as in an uninterrupted replay of the same text. (Sync replays; it doesn't ask.)
            writeDirect(L"\x1b[2bef");
            InprocDirectWriteSync();
            InprocSnapshot::Data actual;
            VERIFY_IS_TRUE(captureConhostNow(actual));
            VERIFY_IS_TRUE(actual.SameScreen(expected));
            VERIFY_ARE_EQUAL(2, fake.calls);
            VERIFY_ARE_EQUAL(std::wstring_view{ all }, std::wstring_view{ directSinkText() });
            VERIFY_ARE_EQUAL("", readOutput());
        }

        for (const auto lookalike : { std::wstring_view{ L"\x1b[1:2C" }, std::wstring_view{ L"\x1b[6:1n" }, std::wstring_view{ L"\x1b]4;1;?;2\x07" } })
        {
            restartDirect();
            writeDirect(L"ab");
            fake.snapshot = &pre;
            InprocDirectWriteCompact(true);
            VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());
            const auto replaysBefore = InprocDirectWriteGetStats().replays;
            std::wstring tail{ L"cd" };
            tail.append(lookalike);
            writeDirect(tail);
            InprocDirectWriteCompact(false);
            VERIFY_ARE_EQUAL(replaysBefore + 1, InprocDirectWriteGetStats().replays);
            VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());
            VERIFY_IS_FALSE(InprocDirectWriteIsTrusted());
            VERIFY_ARE_EQUAL("", readOutput());
        }
    }

    // A CSI with sub-parameters that conhost doesn't accept (anything but SGR) is dropped before _ClearLastChar, so the
    // REP character survives it. A snapshot standing in for such text would set the REP character the classifier
    // computed, so the classifier must not count it as a dispatch: the text is replayed instead, and a REP after it
    // repeats the character exactly as an uninterrupted replay does.
    TEST_METHOD(DirectWriteSubParametersKeepRepCharacter)
    {
        const auto cleanup = enableDirectWrite();
        const auto provider = enableSnapshots();
        auto& fake = fakeTerminal();

        const auto pre = replayed(L"ab");
        const auto mid = replayed(L"abe\x1b[1:2C");
        const auto expected = replayed(L"abe\x1b[1:2C\x1b[3b");

        restartDirect();
        writeDirect(L"ab");
        fake.snapshot = &pre;
        InprocDirectWriteCompact(true);
        VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());
        VERIFY_ARE_EQUAL(1, fake.calls);

        // The terminal would happily provide a snapshot; it must not be asked (checked last, after the screen).
        writeDirect(L"e\x1b[1:2C");
        fake.snapshot = &mid;
        InprocDirectWriteCompact(true);
        VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());

        writeDirect(L"\x1b[3b");
        InprocDirectWriteSync();
        InprocSnapshot::Data actual;
        VERIFY_IS_TRUE(captureConhostNow(actual));
        VERIFY_IS_TRUE(actual.SameScreen(expected));
        VERIFY_ARE_EQUAL(1, fake.calls);
        VERIFY_ARE_EQUAL("", readOutput());
    }

    // VT52 mode (DECANM reset) parses ESC [ and ESC ] as VT52 escapes, so the classifier's model doesn't apply: the
    // "SGR", "DA1", "CPR", "OSC 10 query" and "REP" below are printed text there, and the REP character is the last
    // printed character, not cleared. Text written while conhost's parser is outside ANSI mode is therefore always
    // replayed exactly, never offered to the terminal for trust or a snapshot. Back in ANSI mode the log is eligible
    // again.
    TEST_METHOD(DirectWriteReplaysOutsideAnsiMode)
    {
        const auto cleanup = enableDirectWrite();
        const auto provider = enableSnapshots();
        auto& fake = fakeTerminal();
        auto& stateMachine = ServiceLocator::LocateGlobals().getConsoleInformation().GetActiveOutputBuffer().GetStateMachine();
        // restartDirect's RIS (ESC c) isn't one in VT52 mode: never leave the parser there.
        const auto leaveVt52 = [&] {
            if (!stateMachine.GetParserMode(StateMachine::Mode::Ansi))
            {
                stateMachine.ProcessString(L"\x18\x1b<");
            }
        };
        const auto ansiAgain = wil::scope_exit([&] { leaveVt52(); });

        const std::wstring enter{ L"ab\x1b[?2l" };
        const std::wstring vt52{ L"cd\x1b[31m\x1b[c\x1b[6n\x1b]10;?\x1b\\\x1b[2b" };
        const std::wstring back{ L"\x1b<ef\x1b[1;2H" };
        const auto inVt52 = replayed(enter + vt52);
        VERIFY_IS_FALSE(stateMachine.GetParserMode(StateMachine::Mode::Ansi));
        leaveVt52();
        const auto expected = replayed(enter + vt52 + back);
        VERIFY_IS_TRUE(stateMachine.GetParserMode(StateMachine::Mode::Ansi));

        restartDirect();
        writeDirect(enter);
        InprocDirectWriteCompact(true);
        VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());
        VERIFY_IS_FALSE(stateMachine.GetParserMode(StateMachine::Mode::Ansi));

        // Classified as ANSI text this would be eligible and establish trust against this (matching) screen.
        writeDirect(vt52);
        fake.snapshot = &inVt52;
        const auto before = InprocDirectWriteGetStats();
        InprocDirectWriteCompact(true);
        const auto after = InprocDirectWriteGetStats();
        VERIFY_ARE_EQUAL(0, fake.calls);
        VERIFY_ARE_EQUAL(before.trustAttempts, after.trustAttempts);
        VERIFY_ARE_EQUAL(before.replays + 1, after.replays);
        VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());
        VERIFY_IS_FALSE(InprocDirectWriteIsTrusted());

        // ESC < (itself ineligible) returns to ANSI mode; the next batch is eligible and establishes trust.
        writeDirect(back.substr(0, 2));
        InprocDirectWriteCompact(false);
        VERIFY_IS_TRUE(stateMachine.GetParserMode(StateMachine::Mode::Ansi));
        writeDirect(back.substr(2));
        fake.snapshot = &expected;
        InprocDirectWriteCompact(true);
        VERIFY_ARE_EQUAL(1, fake.calls);
        VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());

        InprocSnapshot::Data actual;
        VERIFY_IS_TRUE(captureConhostNow(actual));
        VERIFY_IS_TRUE(actual.SameScreen(expected));
        VERIFY_ARE_EQUAL(enter + vt52 + back, std::wstring{ directSinkText() });
        VERIFY_ARE_EQUAL("", readOutput());
    }

    TEST_METHOD(DirectWriteCompactIsNoOpUnderLock)
    {
        const auto cleanup = enableDirectWrite();
        const auto provider = enableSnapshots();
        auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
        auto& fake = fakeTerminal();

        const auto pre = replayed(L"ab");
        const auto mid = replayed(L"abcd");
        restartDirect();
        writeDirect(L"ab");
        fake.snapshot = &pre;
        InprocDirectWriteCompact(true);
        VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());

        // Callers that already hold the lock (PTY signals, nested API paths) can't be given an unlocked window.
        writeDirect(L"cd");
        fake.snapshot = &mid;
        gci.LockConsole();
        InprocDirectWriteCompact(true);
        gci.UnlockConsole();
        VERIFY_ARE_EQUAL(size_t{ 2 }, InprocDirectWritePendingSize());
        VERIFY_ARE_EQUAL(1, fake.calls);

        InprocDirectWriteCompact(true);
        VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, InprocDirectWriteGetStats().snapshots);
        VERIFY_ARE_EQUAL(0, fake.lockedCalls);
    }

    TEST_METHOD(DirectWriteOnlyOutputIsNotParsed)
    {
        const auto cleanup = enableDirectWrite();
        const auto provider = enableSnapshots();
        auto& fake = fakeTerminal();

        // Below the thresholds, boundaries without a reader leave the log alone.
        restartDirect();
        InprocDirectWriteGetLimits() = {};
        for (auto i = 0; i < 100; i++)
        {
            writeDirect(L"line\r\n");
            InprocDirectWriteCompact(false);
        }
        VERIFY_ARE_EQUAL(size_t{ 600 }, InprocDirectWritePendingSize());
        VERIFY_ARE_EQUAL(uint64_t{ 0 }, InprocDirectWriteGetStats().replays);
        VERIFY_ARE_EQUAL(0, fake.calls);

        // Above them, memory is bounded by one trust replay and then only snapshots: O(screen), not O(bytes).
        static constexpr auto chunks = 12;
        const auto chunk = [](int i) { return std::wstring{ L"\r\nline" } + static_cast<wchar_t>(L'0' + i % 10); };
        std::vector<InprocSnapshot::Data> terminal;
        std::wstring text;
        for (auto i = 0; i < chunks; i++)
        {
            text += chunk(i);
            terminal.emplace_back(replayed(text));
        }

        restartDirect();
        auto& limits = InprocDirectWriteGetLimits();
        limits.trustChars = 7;
        limits.compactChars = 7;
        limits.replayChars = 64 * 1024;
        for (auto i = 0; i < chunks; i++)
        {
            writeDirect(chunk(i));
            fake.snapshot = &terminal[i];
            InprocDirectWriteCompact(false);
            VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());
        }
        const auto stats = InprocDirectWriteGetStats();
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.replays);
        VERIFY_ARE_EQUAL(uint64_t{ 7 }, stats.replayedChars);
        VERIFY_ARE_EQUAL(uint64_t{ chunks - 1 }, stats.snapshots);
        VERIFY_ARE_EQUAL(uint64_t{ 0 }, stats.fallbacks);
        InprocSnapshot::Data actual;
        VERIFY_IS_TRUE(captureConhostNow(actual));
        VERIFY_IS_TRUE(actual.SameScreen(terminal.back()));
        VERIFY_ARE_EQUAL("", readOutput());
    }

    // sgr/cursor-style output ends a write inside a CSI most of the time. Housekeeping boundaries (trust point, cap)
    // must defer such a log rather than replay it, and a replay that does end mid-sequence (a reader needed
    // coherence, or the hardChars backstop) must not make the following text ineligible.
    TEST_METHOD(DirectWriteSequenceSplitsDeferOrContinue)
    {
        const auto cleanup = enableDirectWrite();
        const auto provider = enableSnapshots();
        auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
        auto& fake = fakeTerminal();

        static constexpr std::wstring_view writes[]{
            L"ab\x1b[3", L"1mcd", // across the trust point
            L"ef\x1b[", L"7mgh", // across the cap
            L"\x1b[4", L"mij", // a reader needs coherence mid-sequence
            L"\x1b[3", L"2mlm", // the hardChars backstop mid-sequence
            L"\x1b[mk", // the parser state after a continued snapshot
        };
        std::vector<InprocSnapshot::Data> terminal;
        std::wstring text;
        for (const auto w : writes)
        {
            text.append(w);
            terminal.emplace_back(replayed(text));
        }
        restartDirect();
        auto& limits = InprocDirectWriteGetLimits();
        const auto verifyScreen = [&](const InprocSnapshot::Data& expected) {
            InprocSnapshot::Data actual;
            VERIFY_IS_TRUE(captureConhostNow(actual));
            VERIFY_IS_TRUE(actual.SameScreen(expected));
        };

        // Trust point mid-CSI: deferred, not replayed; trust is established at the next boundary instead.
        limits.trustChars = 4;
        writeDirect(writes[0]);
        InprocDirectWriteCompact(false);
        auto stats = InprocDirectWriteGetStats();
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.deferrals);
        VERIFY_ARE_EQUAL(uint64_t{ 0 }, stats.replays);
        VERIFY_ARE_EQUAL(size_t{ 5 }, InprocDirectWritePendingSize());
        VERIFY_ARE_EQUAL(0, fake.calls);
        writeDirect(writes[1]);
        fake.snapshot = &terminal[1];
        InprocDirectWriteCompact(false);
        stats = InprocDirectWriteGetStats();
        VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.replays);
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.replaysTrust);
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.trustEstablished);

        // Cap mid-CSI: deferred with trust kept; the next boundary applies a snapshot.
        limits.compactChars = 4;
        writeDirect(writes[2]);
        InprocDirectWriteCompact(false);
        stats = InprocDirectWriteGetStats();
        VERIFY_ARE_EQUAL(uint64_t{ 2 }, stats.deferrals);
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.replays);
        VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());
        VERIFY_ARE_EQUAL(1, fake.calls);
        writeDirect(writes[3]);
        fake.snapshot = &terminal[3];
        InprocDirectWriteCompact(false);
        stats = InprocDirectWriteGetStats();
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.snapshots);
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.replays);
        VERIFY_ARE_EQUAL(size_t{ 0 }, InprocDirectWritePendingSize());
        verifyScreen(terminal[3]);

        // needsCoherence mid-CSI still replays exactly (and keeps trust); the rest of the sequence continues the
        // classification, so the following log is snapshotted although conhost's parser isn't in ground.
        writeDirect(writes[4]);
        InprocDirectWriteCompact(true);
        stats = InprocDirectWriteGetStats();
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.replaysBoundary);
        VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());
        VERIFY_IS_FALSE(gci.GetActiveOutputBuffer().GetStateMachine().IsGround());
        writeDirect(writes[5]);
        fake.snapshot = &terminal[5];
        InprocDirectWriteCompact(true);
        stats = InprocDirectWriteGetStats();
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.continuations);
        VERIFY_ARE_EQUAL(uint64_t{ 2 }, stats.snapshots);
        VERIFY_ARE_EQUAL(uint64_t{ 2 }, stats.replays);
        VERIFY_IS_TRUE(gci.GetActiveOutputBuffer().GetStateMachine().IsGround());
        verifyScreen(terminal[5]);

        // The memory backstop inside a write, mid-CSI: same (below the cap, the boundary leaves the log alone).
        writeDirect(writes[6]);
        InprocDirectWriteCompact(false);
        limits.hardChars = 5;
        writeDirect(writes[7]);
        stats = InprocDirectWriteGetStats();
        VERIFY_ARE_EQUAL(uint64_t{ 2 }, stats.deferrals);
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.replaysHard);
        VERIFY_ARE_EQUAL(uint64_t{ 2 }, stats.continuations);
        fake.snapshot = &terminal[7];
        InprocDirectWriteCompact(false);
        VERIFY_ARE_EQUAL(uint64_t{ 3 }, InprocDirectWriteGetStats().snapshots);
        VERIFY_IS_TRUE(InprocDirectWriteIsTrusted());
        verifyScreen(terminal[7]);

        // Conhost continues exactly like an uninterrupted parse (REP character, rendition, parser state).
        limits = {};
        writeDirect(writes[8]);
        InprocDirectWriteSync();
        verifyScreen(terminal[8]);
        VERIFY_ARE_EQUAL(0, fake.lockedCalls);
        VERIFY_ARE_EQUAL(std::wstring_view{ text }, std::wstring_view{ directSinkText() });
        VERIFY_ARE_EQUAL("", readOutput());
    }

    // A fresh session running the benchmark's sgr and cursor payloads (after its ESC[0m ESC[2J ESC[H prelude) in
    // 4 KiB writes, with the default limits: the prelude is replayed once (ED 2 isn't eligible), the payload stays
    // eligible, and trust is established with exactly one 64K replay; mid-sequence trust points are deferred.
    // The fake terminal mirrors conhost, so this proves the classifier and policy side only; terminal-vs-conhost
    // equality on the real Terminal is what the packaged run's counters show.
    TEST_METHOD(DirectWriteBenchPayloadsEstablishTrust)
    {
        const auto cleanup = enableDirectWrite();
        const auto provider = enableSnapshots();
        auto& fake = fakeTerminal();

        uint64_t seed = 0x9E3779B97F4A7C15;
        const auto rnd = [&] {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            return static_cast<uint32_t>(seed >> 32);
        };
        const auto printable = [&](std::wstring& b) { b.push_back(static_cast<wchar_t>(0x21 + rnd() % 94)); };
        const auto sgr = [&](std::wstring& b) {
            static constexpr std::wstring_view attrs[]{ L"1", L"3", L"4", L"4:3", L"7", L"9", L"2", L"22;23;24;27;29" };
            for (auto i = 0; i < 7; i++)
            {
                const auto r = rnd() % 8;
                if (r < 4)
                {
                    b += fmt::format(L"\x1b[38;2;{};{};{};48;2;{};{};{}m", rnd() & 255, rnd() & 255, rnd() & 255, rnd() & 255, rnd() & 255, rnd() & 255);
                }
                else if (r < 6)
                {
                    b += fmt::format(L"\x1b[38;5;{};48;5;{}m", rnd() & 255, rnd() & 255);
                }
                else if (r == 6)
                {
                    b += fmt::format(L"\x1b[{}m", attrs[rnd() % 8]);
                }
                else
                {
                    b += fmt::format(L"\x1b[{};{}m", (rnd() % 2 ? 30 : 90) + rnd() % 8, 40 + rnd() % 8);
                }
                printable(b);
            }
            b += L"\x1b[0m\r\n";
        };
        const auto cursor = [&](std::wstring& b) {
            const auto r = rnd() % 16;
            if (r == 0)
            {
                b += fmt::format(L"\x1b[{};{}H\x1b[K", 1 + rnd() % 4, 1 + rnd() % 3);
            }
            else if (r < 3)
            {
                b += fmt::format(L"\x1b[{}{}", 1 + rnd() % 4, L"ABCD"[rnd() % 4]);
            }
            else
            {
                b += fmt::format(L"\x1b[{};{}H", 1 + rnd() % 4, 1 + rnd() % 3);
            }
            for (auto n = 1 + rnd() % 4; n; n--)
            {
                printable(b);
            }
        };
        static constexpr std::wstring_view prelude{ L"\x1b[0m\x1b[2J\x1b[H" };
        static constexpr size_t chunk = 4096;

        for (const auto& mode : { std::function<void(std::wstring&)>{ sgr }, std::function<void(std::wstring&)>{ cursor } })
        {
            restartDirect();
            InprocDirectWriteGetLimits() = {};
            fake.mirror = true;
            writeDirect(prelude);
            InprocDirectWriteCompact(false);

            std::wstring payload;
            size_t written = 0;
            while (InprocDirectWriteGetStats().trustEstablished == 0 && written < 256 * 1024)
            {
                while (payload.size() < chunk)
                {
                    mode(payload);
                }
                writeDirect(std::wstring_view{ payload }.substr(0, chunk));
                payload.erase(0, chunk);
                written += chunk;
                InprocDirectWriteCompact(false);
            }

            const auto stats = InprocDirectWriteGetStats();
            Log::Comment(NoThrowString().Format(L"written %zu, deferrals %llu", written, stats.deferrals));
            VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.trustEstablished);
            VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.trustAttempts);
            VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.replaysBoundary);
            VERIFY_ARE_EQUAL(uint64_t{ 1 }, stats.replaysTrust);
            VERIFY_ARE_EQUAL(uint64_t{ 2 }, stats.replays);
            VERIFY_ARE_EQUAL(uint64_t{ prelude.size() + written }, stats.replayedChars);
            VERIFY_IS_LESS_THAN(written, size_t{ 64 * 1024 + 16 * chunk });
            VERIFY_ARE_EQUAL(uint64_t{ 0 }, stats.fallbacks);
            VERIFY_ARE_EQUAL(0, fake.lockedCalls);
        }
    }
};
