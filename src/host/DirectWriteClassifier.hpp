// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

// In-process direct-write prototype (GH#14000), lazy coherence (v4): a streaming allowlist classifier for the
// direct-write log. Text that only uses these sequences, starts while conhost's parser is in the ground state and
// ends on a character/sequence boundary can only change what a terminal snapshot carries: cells, row wrap flags,
// cursor (incl. delayed wrap), current rendition, scroll margins, and the REP character (tracked here). It never
// changes modes, charsets, tab stops, saved cursors or the active buffer, which the snapshot instead requires to be
// equal on both sides. Conhost may then adopt the terminal's screen instead of parsing the text. Anything else is
// replayed exactly.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE2__)
#include <emmintrin.h>
#define DIRECT_WRITE_CLASSIFIER_SSE2 1
#endif

struct DirectWriteClassifier
{
    enum class State : uint8_t
    {
        Ground,
        Escape,
        Csi,
    };

    State state = State::Ground;
    bool eligible = true;
    bool highSurrogate = false;
    bool csiZeroOne = true; bool csiSub = false; // csiSub: a ':' in this CSI's parameters (#2)
    // OutputStateMachineEngine's REP character after this text: -1 = unchanged, 0 = cleared.
    int32_t lastPrinted = -1;

    void Reset(const bool parserGround) noexcept
    {
        *this = {};
        eligible = parserGround;
    }

    // Conhost just parsed exactly the text this classified (from a ground start), so its parser is in the same
    // state as this one, even mid-sequence: keep classifying from there. Conhost's own REP character is current.
    void Continue() noexcept
    {
        lastPrinted = -1;
    }

    bool SafeEnd() const noexcept
    {
        return eligible && state == State::Ground && !highSurrogate;
    }

    // .100: true if `after` (this classifier after Feed of some text, started from state `before`) proves that an
    // InprocModeScanner in ground would report nothing for that text and end in ground. Eligible text has no CAN/SUB
    // and every ESC in it begins IND/NEL/RI or a CSI of digits, ';' and ':' with an allowlisted final; the scanner
    // tracks none of those (only CSI ?, ESC =, ESC >, ESC c) and returns to ground after each. A start mid-CSI is
    // fine: a ground scanner ignores text up to the next ESC. A start right after ESC is not (the scanner would be
    // in its escape state, not ground, anyway).
    static bool ScanQuiet(const State before, const DirectWriteClassifier& after) noexcept
    {
        return before != State::Escape && after.eligible && after.state == State::Ground;
    }

    // Classifies text. Returns true only if all of it was examined and none of it was ESC; the caller may use that
    // to skip other ESC-driven scanners. While in the ground state, 8-unit blocks of printable units (ASCII and
    // non-surrogate BMP >= 0xA0) and the allowed C0 controls are consumed at once (same result as stepping each
    // unit, see FeedScalar). In CSI, a parameter run and its final are consumed at once (see _csiRun).
    bool Feed(const std::wstring_view text) noexcept
    {
        const auto data = text.data();
        const auto size = text.size();
        size_t i = 0;
        bool sawEsc = false;
        while (i < size)
        {
            if (!eligible)
            {
                return false;
            }
            if (state == State::Ground && !highSurrogate && size - i >= BlockSize)
            {
                if (GroundBlock(data + i))
                {
                    const wchar_t last = data[i + BlockSize - 1];
                    lastPrinted = last >= 0x20 ? last : 0;
                    i += BlockSize;
                    continue;
                }
                // Step the rest of this block one unit at a time, so text that never qualifies costs at most one
                // block test per BlockSize units. A CSI run may end past the block.
                for (const auto stop = i + BlockSize; i < stop;)
                {
                    if (!eligible)
                    {
                        return false;
                    }
                    if (state == State::Csi)
                    {
                        i = _csiRun(data, i, size);
                        // Only a consumed final returns to ground; it may have been an (ineligible) ESC.
                        sawEsc |= state == State::Ground && data[i - 1] == 0x1B;
                        continue;
                    }
                    _groundOrStep(data[i], sawEsc);
                    ++i;
                }
                continue;
            }
            if (state == State::Csi)
            {
                i = _csiRun(data, i, size);
                sawEsc |= state == State::Ground && data[i - 1] == 0x1B;
                continue;
            }
            _groundOrStep(data[i++], sawEsc);
        }
        return !sawEsc;
    }

    // The reference (pre-.97) per-unit loop. Same state and return value as Feed; used by the equivalence test.
    bool FeedScalar(const std::wstring_view text) noexcept
    {
        bool sawEsc = false;
        for (const auto c : text)
        {
            if (!eligible)
            {
                return false;
            }
            sawEsc |= c == 0x1B;
            _step(c);
        }
        return !sawEsc;
    }

    static constexpr size_t BlockSize = 8;

    // The only CSI finals allowed (no private markers, intermediates or embedded controls); ED only with 0/1.
    // c is DA1 (CSI [0] c), a query: it changes nothing a snapshot carries or requires, and conhost never answers it
    // here (ReturnResponse is a no-op in VtIo mode). Leaving it out made a client's DA1 force an exact replay of the
    // whole log at the next unlocked boundary (e.g. the ReadConsoleInput that reads the terminal's reply).
    static constexpr std::wstring_view Finals{ L"@ABCDEFGHIJKLMPSTXZ`abcdefmr" };

    // Finals as a bitmap over 0x40..0x7F (every final is in that range): IsFinal(c) == Finals contains c.
    static constexpr uint64_t FinalMask = [] {
        uint64_t mask = 0;
        for (const auto c : Finals)
        {
            mask |= uint64_t{ 1 } << (c - 0x40);
        }
        return mask;
    }();

    static constexpr bool IsFinal(const wchar_t c) noexcept
    {
        return c >= 0x40 && c <= 0x7F && ((FinalMask >> (c - 0x40)) & 1) != 0;
    }

    // In the ground state, these units leave state == Ground and eligible == true, and never touch highSurrogate or
    // csiZeroOne: printable ASCII sets lastPrinted to itself, BEL/BS/HT/LF/CR dispatch and clear it.
    static constexpr bool GroundUnit(const wchar_t c) noexcept
    {
        return (c >= 0x20 && c <= 0x7E) || (c >= 0x07 && c <= 0x0A) || c == 0x0D;
    }

    // .102: GroundUnit, plus the non-surrogate printables >= 0xA0 (0xA0..0xD7FF, 0xE000..0xFFFF). In the ground
    // state without a pending high surrogate, those also leave state, eligible, highSurrogate and csiZeroOne alone
    // and set lastPrinted to themselves. Excludes DEL, C1 (0x80..0x9F) and all surrogates.
    static constexpr bool GroundBlockUnit(const wchar_t c) noexcept
    {
        return GroundUnit(c) || (c >= 0xA0 && c <= 0xD7FF) || c >= 0xE000;
    }

    static bool GroundBlockScalar(const wchar_t* p) noexcept
    {
        for (size_t i = 0; i < BlockSize; ++i)
        {
            if (!GroundBlockUnit(p[i]))
            {
                return false;
            }
        }
        return true;
    }

    static bool GroundBlock(const wchar_t* p) noexcept
    {
#ifdef DIRECT_WRITE_CLASSIFIER_SSE2
        static_assert(sizeof(wchar_t) == 2 && BlockSize == 8);
        // SSE2 only has signed 16-bit compares; xor-ing both sides with 0x8000 makes them unsigned compares.
        const auto bias = _mm_set1_epi16(static_cast<short>(0x8000));
        const auto b = _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)), bias);
        const auto gt = [&](const unsigned short k) { return _mm_cmpgt_epi16(b, _mm_set1_epi16(static_cast<short>(k ^ 0x8000))); };
        const auto lt = [&](const unsigned short k) { return _mm_cmplt_epi16(b, _mm_set1_epi16(static_cast<short>(k ^ 0x8000))); };
        const auto printable = _mm_and_si128(gt(0x1F), lt(0x7F));
        const auto belToLf = _mm_and_si128(gt(0x06), lt(0x0B));
        const auto cr = _mm_cmpeq_epi16(b, _mm_set1_epi16(static_cast<short>(0x0D ^ 0x8000)));
        const auto bmpLow = _mm_and_si128(gt(0x9F), lt(0xD800));
        const auto bmpHigh = gt(0xDFFF);
        const auto ok = _mm_or_si128(_mm_or_si128(_mm_or_si128(printable, belToLf), cr), _mm_or_si128(bmpLow, bmpHigh));
        return _mm_movemask_epi8(ok) == 0xFFFF;
#else
        return GroundBlockScalar(p);
#endif
    }

private:
    void _dispatched() noexcept
    {
        // Every C0 control, ESC and CSI dispatch clears OutputStateMachineEngine::_lastPrintedChar.
        lastPrinted = 0;
        state = State::Ground;
    }

    // Feed's CSI step (.100, split out in .102): same result as _step on each unit, but consumes the whole parameter
    // run and the final at once, testing the final against FinalMask. Requires state == Csi, eligible and i < size.
    // Returns the next offset; state is Ground afterwards iff it consumed a final (data[result - 1]).
    size_t _csiRun(const wchar_t* const data, size_t i, const size_t size) noexcept
    {
        auto zeroOne = csiZeroOne; auto sub = csiSub;
        for (; i < size; ++i)
        {
            const auto c = data[i];
            if (c >= L'0' && c <= L'9')
            {
                zeroOne = zeroOne && c <= L'1';
            }
            else if (c == L';' || c == L':')
            {
                zeroOne = false; sub |= c == L':';
            }
            else
            {
                break;
            }
        }
        csiZeroOne = zeroOne; csiSub = sub;
        if (i == size)
        {
            return i;
        }
        const auto c = data[i];
        eligible = IsFinal(c) && (c != L'J' || zeroOne) && (!sub || c == L'm'); // conhost drops any other CSI with ':' before _ClearLastChar (#2)
        _dispatched();
        return i + 1;
    }

    // C4 (prototype): Feed's per-unit step. In ground without a pending high surrogate, a GroundUnit has the same
    // effect as _step (printable ASCII sets lastPrinted, BEL/BS/HT/LF/CR dispatch and stay eligible) without the
    // state switch and surrogate/C1 tests; this is the 1-4 printable run after each CSI in cursor-heavy output.
    // Everything else, incl. ESC, goes through _step. FeedScalar keeps calling _step as the reference.
    void _groundOrStep(const wchar_t c, bool& sawEsc) noexcept
    {
        if (state == State::Ground && !highSurrogate && GroundUnit(c))
        {
            lastPrinted = c >= 0x20 ? c : 0;
            return;
        }
        sawEsc |= c == 0x1B;
        _step(c);
    }

    void _step(const wchar_t c) noexcept
    {
        switch (state)
        {
        case State::Ground:
            if (c >= 0xDC00 && c <= 0xDFFF)
            {
                eligible = highSurrogate;
                highSurrogate = false;
                lastPrinted = c;
                return;
            }
            if (highSurrogate)
            {
                eligible = false;
                return;
            }
            if (c >= 0xD800 && c <= 0xDBFF)
            {
                highSurrogate = true;
                lastPrinted = c;
                return;
            }
            if (c == 0x1B)
            {
                state = State::Escape;
                return;
            }
            if (c < 0x20)
            {
                // BEL, BS, HT, LF, CR. Not VT/FF (LNM-dependent and handled differently), nor anything else.
                eligible = c == 0x07 || c == 0x08 || c == 0x09 || c == 0x0A || c == 0x0D;
                _dispatched();
                return;
            }
            if (c == 0x7F || (c >= 0x80 && c <= 0x9F))
            {
                // DEL, and C1 controls (whether they're controls depends on AcceptC1).
                eligible = false;
                return;
            }
            lastPrinted = c;
            return;
        case State::Escape:
            if (c == L'[')
            {
                state = State::Csi;
                csiZeroOne = true; csiSub = false;
                return;
            }
            // IND, NEL, RI.
            eligible = c == L'D' || c == L'E' || c == L'M';
            _dispatched();
            return;
        case State::Csi:
            if (c >= L'0' && c <= L'9')
            {
                csiZeroOne = csiZeroOne && c <= L'1';
                return;
            }
            if (c == L';' || c == L':')
            {
                csiZeroOne = false; csiSub |= c == L':';
                return;
            }
            // No private markers, intermediates, embedded controls or anything else; only these finals.
            // ED only with 0/1: ED 2/3 scroll into scrollback differently in conhost and the terminal.
            eligible = Finals.find(c) != std::wstring_view::npos && (c != L'J' || csiZeroOne) && (!csiSub || c == L'm'); // ':' only with SGR (#2)
            _dispatched();
            return;
        }
    }
};
