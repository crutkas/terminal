// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

// Standalone offline test for the direct-write mode scanner (GH#14000 prototype, tier 1).
// Build: cl /nologo /std:c++17 /EHsc /W4 /WX InprocModeScannerTests.cpp && InprocModeScannerTests.exe
#include "InprocModeScanner.hpp"

#include <cstdio>
#include <string>
#include <vector>

static int g_failures = 0;
#define CHECK(x)                                                     \
    do                                                               \
    {                                                                \
        if (!(x))                                                    \
        {                                                            \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); \
            ++g_failures;                                            \
        }                                                            \
    } while (0)

struct Hit
{
    InprocModeScanner::Event event;
    unsigned mode;
    bool enable;
    size_t end;
    bool operator==(const Hit& o) const { return event == o.event && mode == o.mode && enable == o.enable && end == o.end; }
};

static std::vector<Hit> Feed(InprocModeScanner& s, std::wstring_view text)
{
    std::vector<Hit> hits;
    s.Scan(text, [&](InprocModeScanner::Event e, unsigned m, bool en, size_t end) { hits.push_back({ e, m, en, end }); });
    return hits;
}

using E = InprocModeScanner::Event;

int main()
{
    {
        InprocModeScanner s;
        CHECK(Feed(s, L"plain text\r\nno escapes here").empty());
        CHECK(Feed(s, L"\x1b[31mred\x1b[0m \x1b[2J\x1b[H").empty()); // non-private CSI ignored
    }
    {
        // vim/less: DECCKM + keypad + alt buffer + mouse in one write, with offsets just past each final.
        InprocModeScanner s;
        const std::wstring_view t = L"ab\x1b[?1h\x1b=\x1b[?1049;1006;1000hxy";
        const auto h = Feed(s, t);
        CHECK(h.size() == 5);
        if (h.size() == 5)
        {
            CHECK((h[0] == Hit{ E::PrivateMode, 1, true, 7 }));
            CHECK((h[1] == Hit{ E::KeypadApplication, 0, true, 9 }));
            CHECK((h[2] == Hit{ E::PrivateMode, 1049, true, t.size() - 2 }));
            CHECK((h[3] == Hit{ E::PrivateMode, 1006, true, t.size() - 2 }));
            CHECK((h[4] == Hit{ E::PrivateMode, 1000, true, t.size() - 2 }));
        }
    }
    {
        // Sequences split across writes still apply, with the offset in the write that completes them.
        InprocModeScanner s;
        CHECK(Feed(s, L"x\x1b").empty());
        CHECK(Feed(s, L"[?").empty());
        CHECK(Feed(s, L"900").empty());
        const auto h = Feed(s, L"1lrest");
        CHECK(h.size() == 1 && (h[0] == Hit{ E::PrivateMode, 9001, false, 2 }));
    }
    {
        InprocModeScanner s;
        auto h = Feed(s, L"\x1b>\x1b" L"c\x1b[?2004l\x1b[?1004l");
        CHECK(h.size() == 4);
        if (h.size() == 4)
        {
            CHECK(h[0].event == E::KeypadNumeric);
            CHECK(h[1].event == E::HardReset);
            CHECK((h[2] == Hit{ E::PrivateMode, 2004, false, 12 }));
            CHECK((h[3] == Hit{ E::PrivateMode, 1004, false, 20 }));
        }
    }
    {
        // CAN aborts; an ESC mid-sequence restarts; intermediates / other finals / ':' are not mode changes.
        InprocModeScanner s;
        CHECK(Feed(s, L"\x1b[?1\x18h").empty());
        auto h = Feed(s, L"\x1b[?25\x1b[?1h");
        CHECK(h.size() == 1 && h[0].mode == 1 && h[0].enable);
        CHECK(Feed(s, L"\x1b[?1$p\x1b[?1u\x1b[?1:2h\x1b[>4;1m\x1b]0;t\x1b\\").empty());
        // C0 inside the sequence doesn't abort it.
        h = Feed(s, L"\x1b[?\r1h");
        CHECK(h.size() == 1 && h[0].mode == 1);
    }
    {
        // Oversized parameter lists and values stay bounded.
        InprocModeScanner s;
        std::wstring t = L"\x1b[?";
        for (int i = 0; i < 40; ++i)
        {
            t += L"1;";
        }
        t += L"99999999h";
        const auto h = Feed(s, t);
        CHECK(h.size() == 16);
        CHECK(Feed(s, L"\x1b[?99999999h").at(0).mode == 65535);
    }
    {
        // IsGround (used by WriteCharsDirect to skip ESC-free text): false whenever a sequence is still open.
        InprocModeScanner s;
        CHECK(s.IsGround());
        Feed(s, L"text\x1b");
        CHECK(!s.IsGround());
        Feed(s, L"[");
        CHECK(!s.IsGround());
        Feed(s, L"?1");
        CHECK(!s.IsGround());
        CHECK(Feed(s, L"h").size() == 1);
        CHECK(s.IsGround());
        CHECK(Feed(s, L"no escapes \r\n here").empty());
        CHECK(s.IsGround());
    }

    std::printf("InprocModeScannerTests: %s (%d failures)\n", g_failures ? "FAILED" : "all passed", g_failures);
    return g_failures ? 1 : 0;
}
