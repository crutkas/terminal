// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

// Standalone offline test for the direct-write classifier's ground fast path (GH#14000 prototype, .97):
// DirectWriteClassifier::Feed (SSE2 8-unit blocks) must leave exactly the state and return value of FeedScalar.
// Build: cl /nologo /std:c++17 /EHsc /W4 /WX DirectWriteClassifierTests.cpp && DirectWriteClassifierTests.exe
#include "DirectWriteClassifier.hpp"

#include <algorithm>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

static int g_failures = 0;
static int g_checks = 0;
#define CHECK(x)                                                     \
    do                                                               \
    {                                                                \
        ++g_checks;                                                  \
        if (!(x))                                                    \
        {                                                            \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); \
            ++g_failures;                                            \
        }                                                            \
    } while (0)

static bool Same(const DirectWriteClassifier& a, const DirectWriteClassifier& b)
{
    return a.state == b.state && a.eligible == b.eligible && a.highSurrogate == b.highSurrogate &&
           a.csiZeroOne == b.csiZeroOne && a.csiSub == b.csiSub && a.csiMarker == b.csiMarker &&
           (a.state != DirectWriteClassifier::State::Csi || a.csiEntry == b.csiEntry) &&
           a.oscCode == b.oscCode && a.oscDigits == b.oscDigits && a.oscValue == b.oscValue && a.oscItems == b.oscItems &&
           a.lastPrinted == b.lastPrinted;
}

// Feeds `prefix` (to reach some starting state) and then `text` split at `cuts`, through Feed on one classifier and
// FeedScalar on another; every chunk's return value and the final state must match. Returns false on mismatch.
static bool Equivalent(const bool parserGround, const std::wstring& prefix, const std::wstring& text, const std::vector<size_t>& cuts)
{
    DirectWriteClassifier fast, slow;
    fast.Reset(parserGround);
    slow.Reset(parserGround);
    fast.FeedScalar(prefix);
    slow.FeedScalar(prefix);
    bool ok = true;
    size_t begin = 0;
    for (size_t k = 0; k <= cuts.size(); ++k)
    {
        const auto end = k < cuts.size() ? cuts[k] : text.size();
        const std::wstring_view chunk{ text.data() + begin, end - begin };
        ok &= fast.Feed(chunk) == slow.FeedScalar(chunk);
        ok &= Same(fast, slow);
        begin = end;
    }
    return ok;
}

static bool Equivalent(const std::wstring& text)
{
    return Equivalent(true, L"", text, {});
}

int main()
{
    // Block predicate: SIMD == scalar for every 16-bit unit at every lane, surrounded by qualifying filler.
    {
        auto mismatches = 0;
        for (unsigned c = 0; c <= 0xFFFF; ++c)
        {
            for (size_t lane = 0; lane < DirectWriteClassifier::BlockSize; ++lane)
            {
                wchar_t block[DirectWriteClassifier::BlockSize];
                for (auto& u : block)
                {
                    u = lane % 2 ? L'a' : static_cast<wchar_t>(0x3042);
                }
                block[lane] = static_cast<wchar_t>(c);
                const auto expected = DirectWriteClassifier::GroundBlockUnit(static_cast<wchar_t>(c));
                mismatches += DirectWriteClassifier::GroundBlock(block) != expected;
                mismatches += DirectWriteClassifier::GroundBlockScalar(block) != expected;
            }
        }
        CHECK(mismatches == 0);
        CHECK(DirectWriteClassifier::GroundUnit(L'\a') && DirectWriteClassifier::GroundUnit(L'\b') &&
              DirectWriteClassifier::GroundUnit(L'\t') && DirectWriteClassifier::GroundUnit(L'\n') &&
              DirectWriteClassifier::GroundUnit(L'\r') && DirectWriteClassifier::GroundUnit(L' ') &&
              DirectWriteClassifier::GroundUnit(L'~'));
        CHECK(!DirectWriteClassifier::GroundUnit(0x0B) && !DirectWriteClassifier::GroundUnit(0x0C) &&
              !DirectWriteClassifier::GroundUnit(0x06) && !DirectWriteClassifier::GroundUnit(0x1B) &&
              !DirectWriteClassifier::GroundUnit(0x7F) && !DirectWriteClassifier::GroundUnit(0x80) &&
              !DirectWriteClassifier::GroundUnit(0x9F) && !DirectWriteClassifier::GroundUnit(0xD800) &&
              !DirectWriteClassifier::GroundUnit(0xDC00) && !DirectWriteClassifier::GroundUnit(0xFFFF));
    }

    // .102 mutation check: the block predicate must accept a unit exactly when stepping it (FeedScalar, ground, no
    // pending surrogate) leaves the classifier eligible, in ground and without a pending surrogate, at every lane.
    // Admitting DEL, any C1 (0x80..0x9F) or any surrogate, or rejecting a printable, fails this.
    {
        auto stepOk = [](const std::wstring_view units) {
            DirectWriteClassifier c;
            c.Reset(true);
            c.FeedScalar(units);
            return c.eligible && c.state == DirectWriteClassifier::State::Ground && !c.highSurrogate;
        };
        // The oracle itself rejects the units the predicate must not admit (so the check below isn't vacuous).
        auto oracleRejects = 0;
        for (unsigned c : { 0x7Fu, 0x80u, 0x85u, 0x9Fu, 0xD800u, 0xDBFFu, 0xDC00u, 0xDFFFu })
        {
            const wchar_t u = static_cast<wchar_t>(c);
            oracleRejects += !stepOk({ &u, 1 });
        }
        CHECK(oracleRejects == 8);
        auto mismatches = 0;
        for (unsigned c = 0; c <= 0xFFFF; ++c)
        {
            for (size_t lane = 0; lane < DirectWriteClassifier::BlockSize; ++lane)
            {
                wchar_t block[DirectWriteClassifier::BlockSize];
                for (size_t k = 0; k < DirectWriteClassifier::BlockSize; ++k)
                {
                    block[k] = k % 3 ? L'x' : static_cast<wchar_t>(0xE000 + k);
                }
                block[lane] = static_cast<wchar_t>(c);
                const auto expected = stepOk({ block, DirectWriteClassifier::BlockSize });
                mismatches += DirectWriteClassifier::GroundBlock(block) != expected;
                mismatches += DirectWriteClassifier::GroundBlockScalar(block) != expected;
            }
        }
        CHECK(mismatches == 0);
        for (unsigned c : { 0x7Fu, 0x80u, 0x9Fu, 0xD800u, 0xDBFFu, 0xDC00u, 0xDFFFu })
        {
            CHECK(!DirectWriteClassifier::GroundBlockUnit(static_cast<wchar_t>(c)));
        }
        for (unsigned c : { 0xA0u, 0xD7FFu, 0xE000u, 0xFFFFu, 0x3042u, 0x20u, 0x7Eu })
        {
            CHECK(DirectWriteClassifier::GroundBlockUnit(static_cast<wchar_t>(c)));
        }
    }

    // Plain cases, including the documented fast-path results.
    {
        DirectWriteClassifier c;
        c.Reset(true);
        CHECK(c.Feed(L"hello world 1234"));
        CHECK(c.SafeEnd() && c.lastPrinted == L'4');
        CHECK(c.Feed(L"line one\r\nline 2\r\n"));
        CHECK(c.SafeEnd() && c.lastPrinted == 0);
        CHECK(!c.Feed(L"abcdefg\x1b[1;2Habcdefgh"));
        CHECK(c.SafeEnd() && c.lastPrinted == L'h');
        CHECK(!c.Feed(L"abcdefgh\x7fzzzzzzzz"));
        CHECK(!c.eligible);
        DirectWriteClassifier ineligible;
        ineligible.Reset(false);
        CHECK(!ineligible.Feed(L"abcdefghijklmnop"));
        CHECK(ineligible.Feed(L""));
        CHECK(Equivalent(L"\x1b[2J"));
        CHECK(Equivalent(L"0123456\x1b[1J01234567"));
    }

    // Edge units at every offset 0..8 (and a little past the second block), in text long enough for two blocks.
    {
        const std::vector<std::wstring> specials{
            L"\x1b", L"\x1b[", L"\x1b[1;2H", L"\x1b[0J", L"\x1b[2J", L"\x1b[?25l", L"\x1b" L"D", L"\x1b" L"7",
            L"\x1b[6n", L"\x1b[?6n", L"\x1b[>c", L"\x1b[=c", L"\x1b[>q", L"\x1b[2$p", L"\x1b[?25$p", L"\x1b[1:2C",
            L"\x1b]4;1;?\x07", L"\x1b]10;?\x1b\\", L"\x1b]11;?;?\x07", L"\x1b]10;?\x1b", L"\x1b]0;t\x07",
            L"\xD83D\xDE00", L"\xD83D", L"\xDE00", L"\xDBFF\xDFFF", L"\xD800", L"\xDFFF",
            L"\x7f", L"\x80", L"\x85", L"\x9f", L"\xa0", L"\x3042", L"\xFFFF",
            std::wstring(1, L'\0'), L"\x06", L"\x0b", L"\x0c", L"\x0e", L"\x1a", L"\x1f",
            L"\a", L"\b", L"\t", L"\n", L"\r", L" ", L"~",
        };
        const std::vector<std::wstring> fills{ L"abcdefghijklmnopqrstuvwx", L"ab\r\ncd\tef\agh\bij klmnopqrstu" };
        for (const auto& fill : fills)
        {
            for (const auto& special : specials)
            {
                for (size_t offset = 0; offset <= 17; ++offset)
                {
                    auto text = fill.substr(0, offset) + special + fill;
                    CHECK(Equivalent(text));
                    // Also from each non-ground start: mid-escape, mid-CSI, mid-query, mid-OSC, pending high
                    // surrogate, ineligible.
                    CHECK(Equivalent(true, L"\x1b", text, {}));
                    CHECK(Equivalent(true, L"\x1b[1", text, {}));
                    CHECK(Equivalent(true, L"\x1b[?6", text, {}));
                    CHECK(Equivalent(true, L"\x1b]4;1", text, {}));
                    CHECK(Equivalent(true, L"\xD83D", text, {}));
                    CHECK(Equivalent(false, L"", text, {}));
                    // And split at every position.
                    for (size_t cut = 0; cut <= text.size(); ++cut)
                    {
                        CHECK(Equivalent(true, L"", text, { cut }));
                    }
                }
            }
        }
    }

    // Randomized text and arbitrary chunk splits.
    {
        std::mt19937 rng{ 0x97 };
        const std::wstring csiBits{ L"[0123456789;:?HJKmrABCD@X`h l$npq>=c]\x07\\" };
        auto unit = [&]() -> std::wstring {
            const auto r = rng() % 100;
            if (r < 55)
            {
                return std::wstring(1, static_cast<wchar_t>(0x20 + rng() % 0x5F));
            }
            if (r < 65)
            {
                static constexpr wchar_t c0[]{ L'\a', L'\b', L'\t', L'\n', L'\r', 0x0B, 0x0C, 0x00, 0x1A, 0x1F };
                return std::wstring(1, c0[rng() % std::size(c0)]);
            }
            if (r < 75)
            {
                return std::wstring(1, L'\x1b');
            }
            if (r < 85)
            {
                return std::wstring(1, csiBits[rng() % csiBits.size()]);
            }
            if (r < 90)
            {
                return std::wstring(1, static_cast<wchar_t>(0x7F + rng() % 0x22)); // DEL, C1, NBSP
            }
            if (r < 95)
            {
                const auto hi = static_cast<wchar_t>(0xD800 + rng() % 0x400);
                const auto lo = static_cast<wchar_t>(0xDC00 + rng() % 0x400);
                switch (rng() % 3)
                {
                case 0:
                    return std::wstring{ hi, lo };
                case 1:
                    return std::wstring(1, hi);
                default:
                    return std::wstring(1, lo);
                }
            }
            return std::wstring(1, static_cast<wchar_t>(rng() % 0x10000));
        };
        auto failures = 0;
        for (auto iteration = 0; iteration < 200000; ++iteration)
        {
            std::wstring text;
            const auto length = rng() % 72;
            // Mostly-printable runs, so many inputs reach the fast path and then hit an edge.
            const auto asciiBias = rng() % 4 == 0;
            while (text.size() < length)
            {
                text += asciiBias && rng() % 8 ? std::wstring(1, static_cast<wchar_t>(0x20 + rng() % 0x5F)) : unit();
            }
            std::vector<size_t> cuts;
            for (auto n = rng() % 5; n--;)
            {
                cuts.push_back(text.empty() ? 0 : rng() % (text.size() + 1));
            }
            std::sort(cuts.begin(), cuts.end());
            static const std::wstring prefixes[]{ L"", L"\x1b", L"\x1b[", L"\x1b[12", L"\x1b[?", L"\x1b]10;", L"\xD800", L"\x7f" };
            const auto& prefix = prefixes[rng() % std::size(prefixes)];
            failures += !Equivalent(rng() % 8 != 0, prefix, text, cuts);
        }
        CHECK(failures == 0);
    }

    // .100: the final-byte bitmap equals the allowlist for every unit.
    {
        auto mismatches = 0;
        for (unsigned c = 0; c <= 0xFFFF; ++c)
        {
            const auto expected = DirectWriteClassifier::Finals.find(static_cast<wchar_t>(c)) != std::wstring_view::npos;
            mismatches += DirectWriteClassifier::IsFinal(static_cast<wchar_t>(c)) != expected;
        }
        CHECK(mismatches == 0);
    }

    // Queries are eligible, alone and mid-text, and every dispatch clears the REP character: DA1 (CSI [Ps] c; a nonzero
    // Ps is silently ignored), DA2 (CSI > c), DA3 (CSI = c), XTVERSION (CSI > q), DSR/CPR (CSI n, CSI ? n), DECRQM
    // (CSI $ p, CSI ? $ p) and OSC 4/10/11/12 color queries. Look-alikes that change state, aren't dispatched or
    // never reach _ClearLastChar (sub-parameters, an OSC 10-12 resource that would throw) are not, nor is an OSC 4
    // index above the allowlist's bound of 255; RIS isn't either.
    {
        const auto classify = [](const std::wstring_view text) {
            DirectWriteClassifier c;
            c.Reset(true);
            c.Feed(text);
            return c;
        };
        static const std::wstring eligibleCases[]{
            L"\x1b[c", L"\x1b[0c", L"\x1b[1c", L"\x1b[>c", L"\x1b[>0c", L"\x1b[>1;2c", L"\x1b[=c", L"\x1b[=0c",
            L"\x1b[>q", L"\x1b[>0q", L"\x1b[n", L"\x1b[5n", L"\x1b[6n", L"\x1b[?6n", L"\x1b[?996n", L"\x1b[?63;1n",
            L"\x1b[$p", L"\x1b[2$p", L"\x1b[?$p", L"\x1b[?25$p", L"\x1b[?1049$p",
            L"\x1b]4;1;?\x07", L"\x1b]4;0;?;255;?\x1b\\", L"\x1b]04;7;?\x07", L"\x1b]10;?\x07", L"\x1b]11;?\x1b\\",
            L"\x1b]12;?\x07", L"\x1b]10;?;?;?;?;?;?;?;?;?;?\x07", L"\x1b]11;?;?;?;?;?;?;?;?;?\x07",
            L"\x1b]12;?;?;?;?;?;?;?;?\x07",
        };
        static const std::wstring ineligibleCases[]{
            // Mode changes and other marked or intermediate sequences, incl. ones that change state.
            L"\x1b[?25h", L"\x1b[?25l", L"\x1b[>1u", L"\x1b[=1;1u", L"\x1b[<u", L"\x1b[?u", L"\x1b[>4;1m",
            L"\x1b[>c\x1b[?1h", L"\x1b[1$x", L"\x1b[1;1;2;2$z", L"\x1b[$q", L"\x1b[?$q", L"\x1b[ q", L"\x1b[!p",
            L"\x1b[>$p", L"\x1b[=$p", L"\x1b[?6$n", L"\x1b[1$$p", L"\x1b" L"c",
            // A marker after a parameter, two markers, a marker with another final.
            L"\x1b[1?c", L"\x1b[??6n", L"\x1b[?c", L"\x1b[?q", L"\x1b[=q", L"\x1b[>n", L"\x1b[=n", L"\x1b[?5p",
            // Sub-parameters in a query: conhost drops the sequence before clearing the REP character.
            L"\x1b[6:1n", L"\x1b[>0:1c", L"\x1b[?1:2$p", L"\x1b[1:$p",
            // Embedded controls and DEL.
            L"\x1b[6\nn", L"\x1b[6\x7fn", L"\x1b[?6\x07n",
            // OSC: titles, sets, resets, other numbers, malformed queries, an OSC 4 index past the allowlist's 255 or an
            // OSC 10-12 resource that would throw, and other terminators.
            L"\x1b]0;t\x07", L"\x1b];?\x07", L"\x1b]10;#102030\x07", L"\x1b]10;?;#102030\x07",
            L"\x1b]4;1;rgb:00/00/00\x07", L"\x1b]4;1;?;2;red\x07", L"\x1b]4;1;?;2\x07", L"\x1b]4;?\x07",
            L"\x1b]4;;?\x07", L"\x1b]4;256;?\x07", L"\x1b]4;1;?;\x07", L"\x1b]104;1\x07", L"\x1b]110\x07",
            L"\x1b]10\x07", L"\x1b]10;\x07", L"\x1b]10;??\x07", L"\x1b]10;? \x07", L"\x1b]13;?\x07", L"\x1b]17;?\x07",
            L"\x1b]52;c;?\x07", L"\x1b]1x0;?\x07", L"\x1b]65546;?\x07", L"\x1b]10;?;?;?;?;?;?;?;?;?;?;?\x07",
            L"\x1b]11;?;?;?;?;?;?;?;?;?;?\x07", L"\x1b]12;?;?;?;?;?;?;?;?;?\x07", L"\x1b]10;?\x1b" L"x",
            L"\x1b]10;?\x1b[1m", L"\x1b]10;?\x9c", L"\x1b]10;?\x18", L"\x1b]10;\x1b\\", L"\x1b]10\x1b\\",
        };
        for (const auto& query : eligibleCases)
        {
            const auto alone = classify(query);
            CHECK(alone.SafeEnd() && alone.lastPrinted == 0);
            const auto mid = classify(L"ab\x1b[31mcd" + query + L"ef");
            CHECK(mid.SafeEnd() && mid.lastPrinted == L'f');
            const auto last = classify(L"xy" + query);
            CHECK(last.SafeEnd() && last.lastPrinted == 0);
            const auto text = L"ab" + query + L"\x1b[1;2H" + query + L"cd";
            for (size_t cut = 0; cut <= text.size(); ++cut)
            {
                CHECK(Equivalent(true, L"", text, { cut }));
            }
        }
        for (const auto& lookalike : ineligibleCases)
        {
            CHECK(!classify(lookalike).eligible);
            CHECK(!classify(L"ab" + lookalike + L"cd").eligible);
            for (size_t cut = 0; cut <= lookalike.size(); ++cut)
            {
                CHECK(Equivalent(true, L"", lookalike + L"cd", { cut }));
            }
        }
        // Incomplete queries are eligible so far but not a safe end.
        for (const auto partial : { L"\x1b[?6", L"\x1b[>", L"\x1b[2$", L"\x1b]4;1;?", L"\x1b]10;?\x1b", L"\x1b]11" })
        {
            const auto c = classify(partial);
            CHECK(c.eligible && !c.SafeEnd());
        }
    }

    // Sub-parameters (':') are eligible only with SGR's m: conhost drops any other CSI with ':' before clearing the
    // REP character, so such text isn't a dispatch the classifier may count.
    {
        const auto classify = [](const std::wstring_view text) {
            DirectWriteClassifier c;
            c.Reset(true);
            c.Feed(text);
            return c;
        };
        for (const auto sgr : { L"\x1b[38:2::1:2:3m", L"\x1b[4:3m", L"\x1b[1;38:5:1m" })
        {
            const auto c = classify(L"ab" + std::wstring{ sgr });
            CHECK(c.SafeEnd() && c.lastPrinted == 0);
        }
        for (const auto other : { L"\x1b[1:2C", L"\x1b[1:2H", L"\x1b[1:c", L"\x1b[2:J", L"\x1b[:m\x1b[1:K" })
        {
            const std::wstring text{ other };
            CHECK(!classify(text).eligible);
            CHECK(!classify(L"ab" + text + L"cd").eligible);
            for (size_t cut = 0; cut <= text.size(); ++cut)
            {
                CHECK(Equivalent(true, L"", text + L"cd", { cut }));
            }
        }
    }

    // .100: CSI-heavy text (cursor-mode shape: ESC[r;cH runs with short prints), split anywhere, from every start.
    {
        std::mt19937 rng{ 0x100 };
        static constexpr std::wstring_view finals{ L"HfJKmABCDGd`@XrPLMSTZabe?hlqscnp$>=" };
        auto failures = 0;
        for (auto iteration = 0; iteration < 100000; ++iteration)
        {
            std::wstring text;
            for (auto n = 1 + rng() % 12; n--;)
            {
                text += L"\x1b[";
                for (auto p = rng() % 4; p--;)
                {
                    text += std::to_wstring(rng() % 300);
                    if (rng() % 3)
                    {
                        text += rng() % 9 ? L';' : L':';
                    }
                }
                text += finals[rng() % finals.size()];
                if (rng() % 2)
                {
                    text.append(rng() % 6, static_cast<wchar_t>(L'a' + rng() % 26));
                }
                if (rng() % 16 == 0)
                {
                    text += rng() % 2 ? L"\r\n" : L"\x1b" L"D";
                }
            }
            std::vector<size_t> cuts;
            for (auto n = rng() % 5; n--;)
            {
                cuts.push_back(rng() % (text.size() + 1));
            }
            std::sort(cuts.begin(), cuts.end());
            static const std::wstring prefixes[]{ L"", L"\x1b", L"\x1b[", L"\x1b[12", L"\x1b[0", L"\xD800" };
            failures += !Equivalent(rng() % 16 != 0, prefixes[rng() % std::size(prefixes)], text, cuts);
        }
        CHECK(failures == 0);
    }

    // .102: BMP non-ASCII heavy text (wide ground blocks) with boundary units, surrogate pairs at every alignment
    // (so pairs straddle block edges), CSI runs, and starts with a pending high surrogate; split anywhere.
    {
        std::mt19937 rng{ 0x102 };
        static constexpr wchar_t boundary[]{ 0x7F, 0x80, 0x9F, 0xA0, 0xD7FF, 0xD800, 0xDBFF, 0xDC00, 0xDFFF, 0xE000, 0xFFFF, 0x20, 0x7E, 0x1B };
        auto failures = 0;
        for (auto iteration = 0; iteration < 200000; ++iteration)
        {
            std::wstring text;
            const auto length = rng() % 80;
            while (text.size() < length)
            {
                const auto r = rng() % 100;
                if (r < 45)
                {
                    // Non-surrogate BMP printable >= 0xA0.
                    auto u = static_cast<wchar_t>(0xA0 + rng() % (0x10000 - 0xA0 - 0x800));
                    if (u >= 0xD800)
                    {
                        u = static_cast<wchar_t>(u + 0x800);
                    }
                    text += u;
                }
                else if (r < 65)
                {
                    text += static_cast<wchar_t>(0x20 + rng() % 0x5F);
                }
                else if (r < 75)
                {
                    text += boundary[rng() % std::size(boundary)];
                }
                else if (r < 85)
                {
                    text += static_cast<wchar_t>(0xD800 + rng() % 0x400);
                    text += static_cast<wchar_t>(0xDC00 + rng() % 0x400);
                }
                else if (r < 90)
                {
                    static constexpr wchar_t c0[]{ L'\a', L'\b', L'\t', L'\n', L'\r', 0x0B, 0x00 };
                    text += c0[rng() % std::size(c0)];
                }
                else
                {
                    static const std::wstring seqs[]{ L"\x1b[1;2H", L"\x1b[0m", L"\x1b[2J", L"\x1b[38;5;1m", L"\x1b[", L"\x1b[1\x1b", L"\x1b" L"D" };
                    text += seqs[rng() % std::size(seqs)];
                }
            }
            std::vector<size_t> cuts;
            for (auto n = rng() % 5; n--;)
            {
                cuts.push_back(rng() % (text.size() + 1));
            }
            std::sort(cuts.begin(), cuts.end());
            static const std::wstring prefixes[]{ L"", L"\xD83D", L"\xDBFF", L"\x1b[", L"\x1b", L"\x80" };
            failures += !Equivalent(rng() % 16 != 0, prefixes[rng() % std::size(prefixes)], text, cuts);
        }
        CHECK(failures == 0);

        // Surrogate pair at every offset across two blocks of wide text, from ground and with a pending high
        // surrogate (which makes the first unit decide eligibility before any block).
        auto edge = 0;
        const std::wstring wide(24, static_cast<wchar_t>(0x4E00));
        for (size_t offset = 0; offset <= 17; ++offset)
        {
            for (const auto& pair : { std::wstring{ 0xD83D, 0xDE00 }, std::wstring{ 0xDBFF, 0xDFFF }, std::wstring{ 0xD800, 0xDC00 } })
            {
                const auto text = wide.substr(0, offset) + pair + wide;
                edge += !Equivalent(true, L"", text, {});
                edge += !Equivalent(true, L"\xD83D", text, {});
                edge += !Equivalent(true, L"\xD83D", std::wstring{ 0xDE00 } + text, {});
                for (size_t cut = 0; cut <= text.size(); ++cut)
                {
                    edge += !Equivalent(true, L"", text, { cut });
                }
            }
            for (const auto u : boundary)
            {
                const auto text = wide.substr(0, offset) + u + wide;
                edge += !Equivalent(true, L"", text, {});
                edge += !Equivalent(true, L"\xD83D", text, {});
            }
        }
        CHECK(edge == 0);

        // Fast-path documented results for wide text.
        DirectWriteClassifier c;
        c.Reset(true);
        CHECK(c.Feed(L"\x3042\x3044\x3046\x3048\x304A\x00E9\x00E8\x00A0"));
        CHECK(c.SafeEnd() && c.lastPrinted == 0xA0);
        CHECK(c.Feed(L"\x3042\x3044\x3046\x3048\x304A\x00E9\xFFFF\r"));
        CHECK(c.SafeEnd() && c.lastPrinted == 0);
        CHECK(Equivalent(true, L"", L"\x3042\x3044\x3046\x3048\x304A\x00E9\x0085\x3042", {}));
        CHECK(!c.Feed(L"\x3042\x3044\x3046\x3048\x304A\x00E9\x0085\x3042"));
        CHECK(!c.eligible);
    }

    // .102: an ineligible CSI final in the CSI run must report ESC exactly like FeedScalar, including at the end of
    // text and when Feed starts mid-CSI (no ESC in this call).
    {
        CHECK(Equivalent(true, L"", L"\x1b[1;2\x1b", {}));
        CHECK(Equivalent(true, L"\x1b[1", L"2\x1b", {}));
        CHECK(Equivalent(true, L"\x1b[1", L"2?", {}));
        CHECK(Equivalent(true, L"\x1b[1", L"2", {}));
        CHECK(Equivalent(true, L"\x1b[", L"\x1b", {}));
        CHECK(Equivalent(true, L"\x1b[", L"\x1b[1H", {}));
        CHECK(Equivalent(true, L"", L"abcdefgh\x1b[12\x1b", {}));
        CHECK(Equivalent(true, L"", L"abcdefg\x1b[12\x1b", {}));
    }

    // C4: gen_cursor-shaped text (CUP/CUx, 1-4 units) through the inline ground step, with controls, surrogates,
    // DEL/C1 and random cuts, starting from ground, mid-CSI and after a lone high surrogate.
    {
        std::mt19937 rng{ 0xC4 };
        static constexpr wchar_t pool[] = { L'a', L'Z', L' ', L'~', 0x07, 0x08, 0x09, 0x0A, 0x0D, 0x0B, 0x7F, 0x85, 0x3042, 0xD83D, 0xDE00, 0x1B };
        static constexpr std::wstring_view prefixes[] = { L"", L"\x1b[1", L"\xD83D" };
        for (int iter = 0; iter < 2000; ++iter)
        {
            std::wstring text;
            const auto ops = 1 + rng() % 12;
            for (unsigned op = 0; op < ops; ++op)
            {
                switch (rng() % 4)
                {
                case 0:
                    text += L"\x1b[" + std::to_wstring(1 + rng() % 50) + L";" + std::to_wstring(1 + rng() % 80) + L"H";
                    break;
                case 1:
                    text += L"\x1b[" + std::to_wstring(1 + rng() % 4) + std::wstring(1, L"ABCD"[rng() % 4]);
                    break;
                default:
                    break;
                }
                const auto run = 1 + rng() % 4;
                for (unsigned k = 0; k < run; ++k)
                {
                    text.push_back(rng() % 4 ? static_cast<wchar_t>(L'!' + rng() % 94) : pool[rng() % std::size(pool)]);
                }
            }
            std::vector<size_t> cuts;
            for (size_t p = 1; p < text.size(); ++p)
            {
                if (rng() % 5 == 0)
                {
                    cuts.push_back(p);
                }
            }
            const auto& prefix = prefixes[iter % std::size(prefixes)];
            CHECK(Equivalent(true, std::wstring{ prefix }, text, cuts));
            CHECK(Equivalent(true, std::wstring{ prefix }, text, {}));
        }
    }

    std::printf("DirectWriteClassifierTests: %d checks\n", g_checks);
    std::printf("DirectWriteClassifierTests: %s (%d failures)\n", g_failures ? "FAILED" : "all passed", g_failures);
    return g_failures ? 1 : 0;
}
