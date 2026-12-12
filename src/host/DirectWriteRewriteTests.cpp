// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

// Standalone offline test for the direct-write text steps (GH#14000 prototype, .97 v5.1):
// - RewriteDirect: LF -> CRLF plus tier 1 injections, in exact order, including injections before the first
//   LF that needs a CR (dropped, with every later one, before v5.1), checked against a naive reference.
// - ScanDirect composed with DirectWriteClassifier::Feed (the product's skip) == an unconditional
//   InprocModeScanner::Scan, over chunk splits.
// Build: cl /nologo /std:c++17 /EHsc /W4 /WX DirectWriteRewriteTests.cpp && DirectWriteRewriteTests.exe
#include "DirectWriteClassifier.hpp"
#include "DirectWriteRewrite.hpp"
#include "InprocModeScanner.hpp"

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

// What the terminal receives from WriteCharsDirect: the text itself when nothing is rewritten.
static std::wstring Sent(const std::wstring_view text, const bool translateLF, const std::vector<DirectInjection>& injections, bool* rewritten = nullptr)
{
    std::wstring scratch;
    const auto r = RewriteDirect(text, translateLF, injections, scratch);
    if (rewritten)
    {
        *rewritten = r;
    }
    return r ? scratch : std::wstring(text);
}

// Naive reference: at every offset 0..size emit its injections in order, then (below size) CR if needed and the unit.
static std::wstring Reference(const std::wstring_view text, const bool translateLF, const std::vector<DirectInjection>& injections)
{
    std::wstring out;
    for (size_t i = 0; i <= text.size(); ++i)
    {
        for (const auto& inj : injections)
        {
            if (inj.offset == i)
            {
                out.append(inj.sequence);
            }
        }
        if (i == text.size())
        {
            break;
        }
        if (translateLF && text[i] == L'\n' && (i == 0 || (text[i - 1] != L'\r' && text[i - 1] != L'\n')))
        {
            out.push_back(L'\r');
        }
        out.push_back(text[i]);
    }
    return out;
}

static void RewriteCases()
{
    bool rewritten = true;

    // No-rewrite controls: nothing to translate, no injections -> sent unchanged, no rewrite.
    CHECK(Sent(L"", true, {}, &rewritten) == L"" && !rewritten);
    CHECK(Sent(L"abc", true, {}, &rewritten) == L"abc" && !rewritten);
    CHECK(Sent(L"a\r\nb", true, {}, &rewritten) == L"a\r\nb" && !rewritten);
    CHECK(Sent(L"a\nb\n", false, {}, &rewritten) == L"a\nb\n" && !rewritten);

    // No-injection CR rewrites.
    CHECK(Sent(L"a\nb", true, {}, &rewritten) == L"a\r\nb" && rewritten);
    CHECK(Sent(L"\n\n", true, {}) == L"\r\n\n");
    CHECK(Sent(L"a\r\nb\nc", true, {}) == L"a\r\nb\r\nc");

    // A mode injection before the first LF that needs a CR (the v5 defect dropped it).
    CHECK(Sent(L"ab\ncd", true, { { 1, L"<X>" } }) == L"a<X>b\r\ncd");
    // ...with no LF at all.
    CHECK(Sent(L"abc", true, { { 2, L"<X>" } }, &rewritten) == L"ab<X>c" && rewritten);
    CHECK(Sent(L"abc", false, { { 0, L"<X>" } }) == L"<X>abc");
    // ...and multiple later injections after it.
    CHECK(Sent(L"ab\ncd\nef", true, { { 1, L"<1>" }, { 4, L"<4>" }, { 8, L"<8>" } }) == L"a<1>b\r\nc<4>d\r\nef<8>");
    CHECK(Sent(L"a\nb\nc", true, { { 0, L"<0>" }, { 2, L"<2a>" }, { 2, L"<2b>" }, { 4, L"<4>" }, { 5, L"<5>" } }) ==
          L"<0>a\r\n<2a><2b>b\r\n<4>c<5>");
    // Injections only after the first LF (pre-v5.1 output unchanged), several at one offset kept in order.
    CHECK(Sent(L"a\nb\nc", true, { { 2, L"<2a>" }, { 2, L"<2b>" }, { 4, L"<4>" }, { 5, L"<5>" } }) ==
          L"a\r\n<2a><2b>b\r\n<4>c<5>");
    // Injection exactly at the first LF that needs a CR: the sequence precedes the inserted CR.
    CHECK(Sent(L"ab\ncd", true, { { 2, L"<X>" } }) == L"ab<X>\r\ncd");
    // translateLF off: injections still placed, no CR.
    CHECK(Sent(L"a\nb", false, { { 1, L"<X>" }, { 3, L"<Y>" } }) == L"a<X>\nb<Y>");

    // LF jump-scan: many CRLFs before the first bare LF, LF at index 0, LF as the last unit.
    {
        std::wstring seq;
        for (int i = 0; i < 1000; ++i)
        {
            seq.append(std::to_wstring(i)).append(L"\r\n");
        }
        CHECK(Sent(seq, true, {}, &rewritten) == seq && !rewritten);
        CHECK(Sent(seq + L"x\n", true, {}) == seq + L"x\r\n");
        CHECK(Sent(seq + L"\n", true, {}, &rewritten) == seq + L"\n" && !rewritten);
        CHECK(Sent(L"\nab", true, {}) == L"\r\nab");
    }

    // Empty default-constructed view (null data()) with translateLF: no scan, scratch untouched when nothing is
    // rewritten, and an injection at offset 0 is still emitted into a cleared scratch.
    {
        const std::wstring_view empty{};
        std::wstring scratch = L"keep";
        CHECK(!RewriteDirect(empty, true, {}, scratch) && scratch == L"keep");
        CHECK(!RewriteDirect(empty, false, {}, scratch) && scratch == L"keep");
        CHECK(RewriteDirect(empty, true, { { 0, L"<X>" } }, scratch) && scratch == L"<X>");
        CHECK(RewriteDirect(empty, true, { { 0, L"<X>" }, { 0, L"<Y>" } }, scratch) && scratch == L"<X><Y>");
    }
}

static void RewriteRandom()
{
    std::mt19937 rng{ 0x971u };
    static constexpr wchar_t alphabet[] = { L'a', L'b', L'\r', L'\n', L'\n' };
    static constexpr std::wstring_view seqs[] = { L"\x1b[?1004h", L"\x1b[?9001h", L"<x>" };
    for (int iter = 0; iter < 20000; ++iter)
    {
        const auto size = static_cast<size_t>(rng() % 24u);
        std::wstring text;
        for (size_t i = 0; i < size; ++i)
        {
            text.push_back(alphabet[rng() % 5u]);
        }
        std::vector<DirectInjection> injections;
        const auto count = rng() % 4u;
        size_t offset = 0;
        for (unsigned k = 0; k < count; ++k)
        {
            offset += rng() % (size + 1 - offset + 1u) / 2u;
            if (offset > size)
            {
                offset = size;
            }
            injections.push_back({ offset, seqs[rng() % 3u] });
        }
        for (const auto translateLF : { false, true })
        {
            bool rewritten = false;
            const auto sent = Sent(text, translateLF, injections, &rewritten);
            CHECK(sent == Reference(text, translateLF, injections));
            // The verbatim shortcut is only taken when the output really is the input.
            CHECK(rewritten || (injections.empty() && sent == text));
        }
    }
}

struct Hit
{
    InprocModeScanner::Event event;
    unsigned mode;
    bool enable;
    size_t end;
    bool operator==(const Hit& o) const { return event == o.event && mode == o.mode && enable == o.enable && end == o.end; }
};

// The product's composition (.100): Feed the classifier, then ScanDirect with the quiet flag. Returns whether the
// scan was skipped.
static bool Composed(DirectWriteClassifier& c, InprocModeScanner& s, const std::wstring_view chunk, std::vector<Hit>& hits)
{
    const auto before = c.state;
    const auto noEsc = c.Feed(chunk);
    const auto quiet = noEsc || DirectWriteClassifier::ScanQuiet(before, c);
    const auto skipped = quiet && s.IsGround();
    ScanDirect(s, quiet, chunk, [&](InprocModeScanner::Event e, unsigned m, bool en, size_t end) { hits.push_back({ e, m, en, end }); });
    return skipped;
}

static void Unconditional(InprocModeScanner& s, const std::wstring_view chunk, std::vector<Hit>& hits)
{
    s.Scan(chunk, [&](InprocModeScanner::Event e, unsigned m, bool en, size_t end) { hits.push_back({ e, m, en, end }); });
}

// Feeds both pipelines chunk by chunk; returns how many chunks the composed one skipped.
static int CompareChunks(const std::vector<std::wstring>& chunks, DirectWriteClassifier c)
{
    InprocModeScanner composed, reference;
    int skips = 0;
    for (const auto& chunk : chunks)
    {
        std::vector<Hit> a, b;
        skips += Composed(c, composed, chunk, a) ? 1 : 0;
        Unconditional(reference, chunk, b);
        CHECK(a == b);
        CHECK(composed.IsGround() == reference.IsGround());
    }
    return skips;
}

static void ComposedCases()
{
    // A mode sequence split so the second chunk has no ESC: the classifier says ESC-free, but the scanner is
    // mid-sequence, so it must still scan and report 1004 at offset 3.
    {
        DirectWriteClassifier c;
        InprocModeScanner s;
        std::vector<Hit> hits;
        CHECK(!Composed(c, s, L"ab\x1b[?10", hits) && hits.empty() && !s.IsGround());
        CHECK(!Composed(c, s, L"04hxyz", hits));
        CHECK(hits.size() == 1 && hits[0] == (Hit{ InprocModeScanner::Event::PrivateMode, 1004u, true, 3u }));
        CHECK(s.IsGround());
        // CSI ? made the classifier ineligible: it never skips again until a replay resets it.
        hits.clear();
        CHECK(!Composed(c, s, L"plain text\r\n", hits) && hits.empty());
        c.Reset(true);
        CHECK(Composed(c, s, L"plain text\r\n", hits) && hits.empty());
    }
    // Plain chunks are skipped; an ineligible classifier never skips.
    CHECK(CompareChunks({ L"hello", L" world\r\n", L"0123456789abcdef" }, {}) == 3);
    // .100: cursor-mode chunks (allowlisted CSIs) are skipped too, including one that starts mid-CSI; a chunk that
    // ends mid-sequence is not, nor is the one after a bare ESC.
    CHECK(CompareChunks({ L"\x1b[1;1Hx\x1b[24;80Hy", L"\x1b[5", L"0;3Hz", L"\x1b[31mq\x1b" L"D" }, {}) == 3);
    CHECK(CompareChunks({ L"ab\x1b", L"[H" }, {}) == 0);
    CHECK(CompareChunks({ L"\x1b[2;3H", L"\x1b[?1004h", L"\x1b[H" }, {}) == 1);
    {
        DirectWriteClassifier c;
        c.Reset(false);
        CHECK(CompareChunks({ L"hello", L"world" }, c) == 0);
    }
    // Queries are classifier-quiet, so their chunks are skipped; one split right after its CSI ? (the scanner is in
    // its private-mode state) or after an OSC's ESC is scanned, and a CSI ? h after a query still reports.
    CHECK(CompareChunks({ L"\x1b[?6n", L"\x1b[?25$p", L"\x1b[>c\x1b[=c\x1b[>q", L"\x1b]10;?\x1b\\", L"\x1b]4;1;?\x07" }, {}) == 5);
    CHECK(CompareChunks({ L"ab\x1b[?1", L"$pcd" }, {}) == 0);
    CHECK(CompareChunks({ L"\x1b]11;?\x1b", L"\\ab" }, {}) == 0);
    CHECK(CompareChunks({ L"\x1b[6n", L"\x1b[?1004h", L"\x1b[?6n" }, {}) == 1);
}

static void ComposedRandom()
{
    std::mt19937 rng{ 0x9751u };
    static constexpr std::wstring_view pieces[] = {
        L"a", L"text ", L"0123456789", L"\r\n", L"\n", L"\t", L"\x1b", L"[", L"?", L"1", L"0", L"4", L"9", L";",
        L"h", L"l", L"=", L">", L"c", L"\x1b[?1004h", L"\x1b[?9001;1049l", L"\x1b=", L"\x1b>", L"\x1b" L"c",
        L"\x1b[31m", L"\x1b]0;t\x07", L"\x00e9", L"\xd83d\xde00", L"\x7f",
        L"\x1b[12;40H", L"\x1b[H", L"\x1b[2J", L"\x1b[K", L"\x1b" L"D", L"\x1b" L"M", L"\x18", L"\x1a",
        L"\x1b[6n", L"\x1b[?6n", L"\x1b[?25$p", L"\x1b[2$p", L"\x1b[>c", L"\x1b[=c", L"\x1b[>q", L"\x1b]4;1;?\x07",
        L"\x1b]10;?\x1b\\", L"\x1b]11;?;?\x07", L"$", L"p", L"n", L"]", L"\\", L"\x07", L":",
    };
    constexpr auto pieceCount = sizeof(pieces) / sizeof(pieces[0]);
    int skips = 0, total = 0;
    for (int iter = 0; iter < 20000; ++iter)
    {
        std::wstring text;
        // Mostly plain text so the skip is taken often; ESC-bearing pieces still appear in most strings.
        const auto n = 1u + rng() % 12u;
        for (unsigned k = 0; k < n; ++k)
        {
            const auto plain = rng() % 3u != 0u;
            text.append(plain ? pieces[rng() % 5u] : pieces[rng() % pieceCount]);
        }
        std::vector<std::wstring> chunks;
        size_t at = 0;
        while (at < text.size())
        {
            const auto len = 1u + static_cast<size_t>(rng() % 9u);
            chunks.emplace_back(text.substr(at, len));
            at += len;
        }
        DirectWriteClassifier c;
        if (rng() % 8u == 0u)
        {
            c.Reset(false);
        }
        skips += CompareChunks(chunks, c);
        total += static_cast<int>(chunks.size());
    }
    // The skip is genuinely exercised, and not taken for every chunk.
    CHECK(skips > 1000);
    CHECK(skips < total);
    std::printf("DirectWriteRewriteTests: composed skips %d of %d chunks\n", skips, total);
}

int main()
{
    RewriteCases();
    RewriteRandom();
    ComposedCases();
    ComposedRandom();
    std::printf("DirectWriteRewriteTests: %d checks\n", g_checks);
    if (g_failures)
    {
        std::printf("DirectWriteRewriteTests: %d failures\n", g_failures);
        return 1;
    }
    std::printf("DirectWriteRewriteTests: all passed (0 failures)\n");
    return 0;
}
