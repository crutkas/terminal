// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "precomp.h"

#include "ApiRoutines.h"

#include "_stream.h"
#include "stream.h"
#include "writeData.hpp"

#include "_output.h"
#include "output.h"
#include "dbcs.h"
#include "handle.h"
#include "misc.h"
#include "VtIo.hpp"
#include "DirectWriteClassifier.hpp"
#include "DirectWriteRewrite.hpp"
#include "InprocModeScanner.hpp"
#include "inproc/InprocSnapshot.h"
#include "../terminal/parser/OutputStateMachineEngine.hpp"

#include "../types/inc/convert.hpp"
#include "../types/inc/Viewport.hpp"

#include "../interactivity/inc/ServiceLocator.hpp"

using namespace Microsoft::Console::Types;
using namespace Microsoft::Console::VirtualTerminal;
using Microsoft::Console::Interactivity::ServiceLocator;

constexpr bool controlCharPredicate(wchar_t wch)
{
    return wch < L' ' || wch == 0x007F;
}

static auto raiseAccessibilityEventsOnExit(SCREEN_INFORMATION& screenInfo)
{
    const auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
    const auto bufferBefore = &gci.GetActiveOutputBuffer();
    const auto cursorBefore = bufferBefore->GetTextBuffer().GetCursor().GetPosition();

    auto raise = wil::scope_exit([bufferBefore, cursorBefore] {
        // !!! NOTE !!! `bufferBefore` may now be a stale pointer, because VT
        // sequences can switch between the main and alternative screen buffer.
        auto& an = ServiceLocator::LocateGlobals().accessibilityNotifier;
        const auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
        const auto& bufferAfter = &gci.GetActiveOutputBuffer();
        const auto cursorAfter = bufferAfter->GetTextBuffer().GetCursor().GetPosition();

        if (cursorBefore != cursorAfter)
        {
            if (bufferBefore == bufferAfter && an.WantsRegionChangedEvents())
            {
                // Make the range ordered...
                auto beg = cursorBefore;
                auto end = cursorAfter;
                if (beg > end)
                {
                    std::swap(beg, end);
                }

                // ...and make it inclusive.
                end.x--;
                if (end.x < 0)
                {
                    end.y--;
                    end.x = bufferAfter->GetBufferSize().Width() - 1;
                }

                an.RegionChanged(beg, end);
            }

            an.CursorChanged(cursorAfter, false);
        }
    });

    // Don't raise any events for inactive buffers.
    if (bufferBefore != &screenInfo)
    {
        raise.release();
    }

    return raise;
}

// Routine Description:
// - This routine updates the cursor position.  Its input is the non-special
//   cased new location of the cursor.  For example, if the cursor were being
//   moved one space backwards from the left edge of the screen, the X
//   coordinate would be -1.  This routine would set the X coordinate to
//   the right edge of the screen and decrement the Y coordinate by one.
// Arguments:
// - screenInfo - reference to screen buffer information structure.
// - coordCursor - New location of cursor.
// - fKeepCursorVisible - TRUE if changing window origin desirable when hit right edge
// Return Value:
static void AdjustCursorPosition(SCREEN_INFORMATION& screenInfo, _In_ til::point coordCursor, _Inout_opt_ til::CoordType* psScrollY)
{
    const auto bufferSize = screenInfo.GetBufferSize().Dimensions();
    if (coordCursor.x < 0)
    {
        if (coordCursor.y > 0)
        {
            coordCursor.x = bufferSize.width + coordCursor.x;
            coordCursor.y = coordCursor.y - 1;
        }
        else
        {
            coordCursor.x = 0;
        }
    }
    else if (coordCursor.x >= bufferSize.width)
    {
        // at end of line. if wrap mode, wrap cursor.  otherwise leave it where it is.
        if (screenInfo.OutputMode & ENABLE_WRAP_AT_EOL_OUTPUT)
        {
            coordCursor.y += coordCursor.x / bufferSize.width;
            coordCursor.x = coordCursor.x % bufferSize.width;
        }
        else
        {
            coordCursor.x = screenInfo.GetTextBuffer().GetCursor().GetPosition().x;
        }
    }

    if (coordCursor.y >= bufferSize.height)
    {
        auto& buffer = screenInfo.GetTextBuffer();
        buffer.IncrementCircularBuffer(buffer.GetCurrentAttributes());

        // TODO: This is very bad for performance.
        // Track the total scroll offset as an int64 in buffer --> No need to track it here anymore.
        if (buffer.IsActiveBuffer())
        {
            auto& an = ServiceLocator::LocateGlobals().accessibilityNotifier;
            an.ScrollBuffer(-1);

            if (const auto renderer = ServiceLocator::LocateGlobals().pRender)
            {
                static constexpr til::point delta{ 0, -1 };
                renderer->TriggerScroll(&delta);
            }
        }

        if (psScrollY)
        {
            *psScrollY += 1;
        }

        coordCursor.y = bufferSize.height - 1;
    }

    LOG_IF_FAILED(screenInfo.SetCursorPosition(coordCursor));
}

// As the name implies, this writes text without processing its control characters.
static bool _writeCharsLegacyUnprocessed(SCREEN_INFORMATION& screenInfo, const std::wstring_view& text, til::CoordType* psScrollY)
{
    const auto wrapAtEOL = WI_IsFlagSet(screenInfo.OutputMode, ENABLE_WRAP_AT_EOL_OUTPUT);
    auto& textBuffer = screenInfo.GetTextBuffer();
    bool wrapped = false;

    RowWriteState state{
        .text = text,
        .columnLimit = textBuffer.GetSize().RightExclusive(),
    };

    while (!state.text.empty())
    {
        auto cursorPosition = textBuffer.GetCursor().GetPosition();

        state.columnBegin = cursorPosition.x;
        const auto textPositionBefore = state.text.data();
        textBuffer.Replace(cursorPosition.y, textBuffer.GetCurrentAttributes(), state);
        const auto textPositionAfter = state.text.data();

        // We're at the end of the row and failed to write even a single character into it.
        // ROW::Write() returns the lineWidth and leaves the text untouched. To prevent a
        // deadlock, because the text never advances, we need to throw that glyph away.
        if (textPositionBefore == textPositionAfter && (state.columnBegin == 0 || !wrapAtEOL))
        {
            state.text = state.text.substr(textBuffer.GraphemeNext(state.text, 0));
        }

        cursorPosition.x = state.columnEnd;
        wrapped = wrapAtEOL && state.columnEnd >= state.columnLimit;

        if (wrapped)
        {
            textBuffer.SetWrapForced(cursorPosition.y, true);
        }

        AdjustCursorPosition(screenInfo, cursorPosition, psScrollY);
    }

    return wrapped;
}

// This routine writes a string to the screen while handling control characters.
// `interactive` exists for COOKED_READ_DATA which uses it to transform control characters into visible text like "^X".
// Similarly, `psScrollY` is also used by it to track whether the underlying buffer circled. It requires this information to know where the input line moved to.
void WriteCharsLegacy(SCREEN_INFORMATION& screenInfo, const std::wstring_view& text, til::CoordType* psScrollY)
{
    static constexpr wchar_t tabSpaces[8]{ L' ', L' ', L' ', L' ', L' ', L' ', L' ', L' ' };

    // In-process direct write: apply pending direct text first, so this lands at the right cursor position.
    if (ServiceLocator::LocateGlobals().inprocSinkUtf16)
    {
        InprocDirectWriteSyncAndInvalidate();
    }

    auto& textBuffer = screenInfo.GetTextBuffer();
    const auto width = textBuffer.GetSize().Width();
    auto& cursor = textBuffer.GetCursor();
    const auto cursorPosBefore = cursor.GetPosition();
    const auto wrapAtEOL = WI_IsFlagSet(screenInfo.OutputMode, ENABLE_WRAP_AT_EOL_OUTPUT);
    const auto beg = text.begin();
    const auto end = text.end();
    auto it = beg;

    auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
    auto writer = gci.GetVtWriterForBuffer(&screenInfo);

    const auto a11y = raiseAccessibilityEventsOnExit(screenInfo);
    const auto snap = screenInfo.SnapOnOutput();

    // If we enter this if condition, then someone wrote text in VT mode and now switched to non-VT mode.
    // Since the Console APIs don't support delayed EOL wrapping, we need to first put the cursor back
    // to a position that the Console APIs expect (= not delayed).
    if (const auto delayed = cursor.GetDelayEOLWrap(); delayed && wrapAtEOL)
    {
        auto pos = cursor.GetPosition();
        cursor.ResetDelayEOLWrap();
        if (delayed == pos)
        {
            pos.x = 0;
            pos.y++;
            AdjustCursorPosition(screenInfo, pos, psScrollY);

            if (writer)
            {
                writer.WriteUTF8("\r\n");
            }
        }
    }

    // If ENABLE_PROCESSED_OUTPUT is set we search for C0 control characters and handle them like backspace, tab, etc.
    // If it's not set, we can just straight up give everything to WriteCharsLegacyUnprocessed.
    if (WI_IsFlagClear(screenInfo.OutputMode, ENABLE_PROCESSED_OUTPUT))
    {
        const auto lastCharWrapped = _writeCharsLegacyUnprocessed(screenInfo, text, psScrollY);

        if (writer)
        {
            // We're asked to produce VT output, but also to behave as if these control characters aren't control characters.
            // So, to make it work, we simply replace all the control characters with whitespace.
            writer.WriteUTF16StripControlChars(text);
            if (lastCharWrapped)
            {
                writer.WriteUTF8("\r\n");
            }
            writer.Submit();
        }

        return;
    }

    while (it != end)
    {
        const auto nextControlChar = std::find_if(it, end, controlCharPredicate);
        if (nextControlChar != it)
        {
            const std::wstring_view chunk{ it, nextControlChar };
            const auto lastCharWrapped = _writeCharsLegacyUnprocessed(screenInfo, chunk, psScrollY);
            it = nextControlChar;

            if (writer)
            {
                writer.WriteUTF16(chunk);
                if (lastCharWrapped)
                {
                    writer.WriteUTF8("\r\n");
                }
            }
        }

        if (it == end)
        {
            break;
        }

        do
        {
            auto wch = *it;
            auto lastCharWrapped = false;

            switch (wch)
            {
            case UNICODE_NULL:
            {
                lastCharWrapped = _writeCharsLegacyUnprocessed(screenInfo, { &tabSpaces[0], 1 }, psScrollY);
                wch = L' ';
                break;
            }
            case UNICODE_BELL:
            {
                std::ignore = screenInfo.SendNotifyBeep();
                break;
            }
            case UNICODE_BACKSPACE:
            {
                auto pos = cursor.GetPosition();
                pos.x = textBuffer.GetRowByOffset(pos.y).NavigateToPrevious(pos.x);
                AdjustCursorPosition(screenInfo, pos, psScrollY);
                break;
            }
            case UNICODE_TAB:
            {
                const auto pos = cursor.GetPosition();
                const auto remaining = width - pos.x;
                const auto tabCount = gsl::narrow_cast<size_t>(std::min(remaining, 8 - (pos.x & 7)));
                lastCharWrapped = _writeCharsLegacyUnprocessed(screenInfo, { &tabSpaces[0], tabCount }, psScrollY);
                break;
            }
            case UNICODE_LINEFEED:
            {
                auto pos = cursor.GetPosition();

                // If DISABLE_NEWLINE_AUTO_RETURN is not set, any LF behaves like a CRLF.
                if (WI_IsFlagClear(screenInfo.OutputMode, DISABLE_NEWLINE_AUTO_RETURN))
                {
                    pos.x = 0;

                    // Setting wch=0 and lastCharWrapped=true will cause the code at the end
                    // of the loop to emit a CRLF. However, we only do this if the preceding
                    // character isn't already a CR. We don't want to emit CR CR LF after all.
                    if (it == beg || it[-1] != '\r')
                    {
                        wch = 0;
                        lastCharWrapped = true;
                    }
                }

                textBuffer.GetMutableRowByOffset(pos.y).SetWrapForced(false);
                pos.y = pos.y + 1;
                AdjustCursorPosition(screenInfo, pos, psScrollY);

                break;
            }
            case UNICODE_CARRIAGERETURN:
            {
                auto pos = cursor.GetPosition();
                pos.x = 0;
                AdjustCursorPosition(screenInfo, pos, psScrollY);
                break;
            }
            default:
            {
                // As a special favor to incompetent apps that attempt to display control chars,
                // convert to corresponding OEM Glyph Chars
                const auto cp = ServiceLocator::LocateGlobals().getConsoleInformation().OutputCP;
                const auto ch = gsl::narrow_cast<char>(wch);
                const auto result = MultiByteToWideChar(cp, MB_USEGLYPHCHARS, &ch, 1, &wch, 1);
                if (result != 1)
                {
                    wch = 0;
                }
                if (wch)
                {
                    lastCharWrapped = _writeCharsLegacyUnprocessed(screenInfo, { &wch, 1 }, psScrollY);
                }
                break;
            }
            }

            if (writer)
            {
                if (wch)
                {
                    writer.WriteUCS2(wch);
                }
                if (lastCharWrapped)
                {
                    writer.WriteUTF8("\r\n");
                }
            }

            ++it;
        } while (it != end && controlCharPredicate(*it));
    }

    if (writer)
    {
        writer.Submit();
    }
}

// In-process direct-write prototype (GH#14000): hand the UTF-16 text straight to the terminal's own
// parser/TextBuffer instead of parsing it here and re-encoding it into the ConPTY pipe.
// conhost's own buffer is NOT updated, so APIs that read it back (ReadConsoleOutput, cooked-read echo, ...)
// see stale state. Two cheap mitigations (see the spec's "Interim compatibility fix"):
// - tier 0: the cursor is marked possibly-wrong, so GetConsoleScreenBufferInfo resyncs it via DSR CPR (GH#18725).
// - tier 1: InprocModeScanner tracks the input-affecting modes the skipped StateMachine would have applied.

// DirectInjection, ScanDirect and RewriteDirect live in DirectWriteRewrite.hpp.

namespace
{
    // DirectWriteClassifier (lazy coherence v4, SIMD ground fast path in .97) lives in DirectWriteClassifier.hpp.

    // The log's text. Kept one byte per char while every char is <= U+00FF (ASCII text and VT sequences, i.e. most
    // output), which halves a burst's buffer; widened to UTF-16 once a char above that arrives, and narrow again only
    // after release(). Sizes and capacities are in chars either way, so the limits apply unchanged.
    class DirectWriteText
    {
    public:
        bool empty() const noexcept { return _wide ? _w.empty() : _n.empty(); }
        size_t size() const noexcept { return _wide ? _w.size() : _n.size(); }
        size_t capacity() const noexcept { return _wide ? _w.capacity() : _n.capacity(); }
        void clear() noexcept
        {
            _n.clear();
            _w.clear();
        }
        void release() noexcept
        {
            _n = std::string{};
            _w = std::wstring{};
            _wide = false;
        }
        void reserve(const size_t chars)
        {
            if (_wide)
            {
                _w.reserve(chars);
            }
            else
            {
                _n.reserve(chars);
            }
        }
        void append(const std::wstring_view str)
        {
            if (!_wide)
            {
                if (_appendNarrow(str))
                {
                    return;
                }
                _widen(str.size());
            }
            _w.append(str);
        }
        // Calls fn with the whole text in order, as UTF-16 pieces.
        template<typename F>
        void forEach(F&& fn) const
        {
            if (_wide)
            {
                fn(std::wstring_view{ _w });
                return;
            }
            std::wstring piece(std::min<size_t>(_n.size(), 32 * 1024), L'\0');
            for (size_t i = 0; i < _n.size();)
            {
                const auto n = std::min(piece.size(), _n.size() - i);
                for (size_t j = 0; j < n; j++)
                {
                    piece[j] = static_cast<unsigned char>(_n[i + j]);
                }
                fn(std::wstring_view{ piece.data(), n });
                i += n;
            }
        }

    private:
        // Appends str one byte per char and returns true, or appends nothing and returns false if str has a char
        // above U+00FF.
        bool _appendNarrow(const std::wstring_view str)
        {
            const auto old = _n.size();
            char buf[4096];
            auto p = str.data();
            const auto end = p + str.size();
            while (p < end)
            {
                const auto n = std::min<size_t>(std::size(buf), static_cast<size_t>(end - p));
                size_t i = 0;
                wchar_t high = 0;
#ifdef DIRECT_WRITE_CLASSIFIER_SSE2
                auto any = _mm_setzero_si128();
                for (; i + 16 <= n; i += 16)
                {
                    const auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i));
                    const auto b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i + 8));
                    any = _mm_or_si128(any, _mm_or_si128(a, b));
                    // Exact for 0..0xFF; anything above makes the check below fail.
                    _mm_storeu_si128(reinterpret_cast<__m128i*>(&buf[i]), _mm_packus_epi16(a, b));
                }
                if (_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_srli_epi16(any, 8), _mm_setzero_si128())) != 0xFFFF)
                {
                    high = 0xFF00;
                }
#endif
                for (; i < n; i++)
                {
                    high |= p[i];
                    buf[i] = static_cast<char>(p[i]);
                }
                if (high & 0xFF00)
                {
                    _n.resize(old);
                    return false;
                }
                _n.append(&buf[0], n);
                p += n;
            }
            return true;
        }

        void _widen(const size_t extra)
        {
            std::wstring w;
            w.reserve(std::max(_n.capacity(), _n.size() + extra));
            w.resize(_n.size());
            for (size_t i = 0; i < _n.size(); i++)
            {
                w[i] = static_cast<unsigned char>(_n[i]);
            }
            _w = std::move(w);
            _n = std::string{};
            _wide = true;
        }

        std::string _n;
        std::wstring _w;
        bool _wide = false;
    };

    // Text the direct path sent to the terminal but conhost hasn't parsed yet. Guarded by the console lock.
    struct DirectWriteLog
    {
        DirectWriteText text;
        bool incoherent = false;
        bool draining = false;
        DirectWriteClassifier classifier;
        // A snapshot comparison proved conhost's screen equal to the terminal's, and nothing since then could have
        // made them differ, other than classifier-eligible direct text. Atomic: ApiSorter clears it unlocked.
        std::atomic<bool> trusted{ false };
        uint64_t baselineExternalWrites = 0;
        uint64_t baselineResizes = 0;
        // The classifier matches conhost's parser after the last replay, as long as nothing else parsed since.
        bool continuable = false;
        uint64_t continuableGeneration = 0;
        // This log started inside the sequence the last replay ended in: conhost's parser isn't in ground,
        // but parsing this (SafeEnd) log would finish that sequence and end in ground.
        bool continued = false;
        InprocDirectWriteStats stats;
        InprocDirectWriteLimits limits;
        // Idle release (see armIdleRelease): direct writes so far, and the count when the timer was armed.
        uint64_t writes = 0;
        uint64_t idleArmedWrites = 0;
        bool idleArmed = false;
        std::atomic<PTP_TIMER> idleTimer{ nullptr };
        // Set at rundown under the console lock, together with detaching idleTimer. armIdleRelease checks it, and
        // creates/arms the timer, under the same lock: once it's set, no writer can reach the detached handle.
        std::atomic<bool> idleStopping{ false };
        // InprocDirectWriteCompact is waiting for a snapshot with the console unlocked. Only one may be in flight.
        bool snapshotting = false;
    };

    DirectWriteLog& directWriteLog() noexcept
    {
        static DirectWriteLog log;
        return log;
    }

    OutputStateMachineEngine& conhostEngine(CONSOLE_INFORMATION& gci) noexcept
    {
        return reinterpret_cast<OutputStateMachineEngine&>(gci.GetActiveOutputBuffer().GetStateMachine().Engine());
    }

    // Diagnostics for benchmarks (InprocConptySetStatsBlock): block[0] = count, then the stats in declaration order.
    void publishStats(const DirectWriteLog& log) noexcept
    {
        const auto& g = ServiceLocator::LocateGlobals();
        if (!g.inprocStatsBlock || g.inprocStatsCount < 2)
        {
            return;
        }
        static_assert(sizeof(InprocDirectWriteStats) % sizeof(uint64_t) == 0);
        uint64_t values[sizeof(InprocDirectWriteStats) / sizeof(uint64_t)];
        memcpy(&values[0], &log.stats, sizeof(values));
        const auto count = std::min<size_t>(g.inprocStatsCount - 1, std::size(values));
        for (size_t i = 0; i < count; i++)
        {
            InterlockedExchange64(&g.inprocStatsBlock[1 + i], static_cast<LONG64>(values[i]));
        }
        InterlockedExchange64(&g.inprocStatsBlock[0], static_cast<LONG64>(count));
    }

    void armIdleRelease(DirectWriteLog& log) noexcept;

    // True on a threadpool thread while it runs idleReleaseCallback (several may overlap: the timer is re-armed
    // while one is still in the unlocked provider). Per thread, so it can't be overwritten by another callback.
    thread_local bool t_inIdleCallback = false;

    bool idleStopped(const Globals& g, const DirectWriteLog& log) noexcept
    {
        return log.idleStopping.load() || g.inprocExiting.load();
    }

    // Threadpool timer: once no direct write arrived since the timer was armed, brings conhost up to date with a
    // non-empty log (the same coherent compaction an unlocked boundary does) and frees the log's buffer.
    // Streaming keeps the buffer (no re-reserve per compaction); an idle session gives it back, even if the
    // writer stopped without reaching a boundary that emptied the log.
    void CALLBACK idleReleaseCallback(PTP_CALLBACK_INSTANCE, void*, PTP_TIMER) noexcept
    {
        auto& g = ServiceLocator::LocateGlobals();
        auto& log = directWriteLog();
        // Rundown locks the console for good; don't park a threadpool thread on it. Rundown waits for this
        // callback before it takes the lock, so every check below that passes is followed by a lock that's free.
        if (idleStopped(g, log))
        {
            return;
        }
        t_inIdleCallback = true;
        const auto leave = wil::scope_exit([] { t_inIdleCallback = false; });
        auto& gci = g.getConsoleInformation();
        uint64_t armedWrites = 0;
        {
            gci.LockConsole();
            const auto unlock = wil::scope_exit([&] { gci.UnlockConsole(); });
            log.idleArmed = false;
            if (idleStopped(g, log) || log.text.capacity() <= log.limits.trustChars)
            {
                return;
            }
            if (log.writes != log.idleArmedWrites || log.draining || log.snapshotting)
            {
                armIdleRelease(log);
                return;
            }
            if (log.text.empty())
            {
                log.text.release();
                log.stats.idleReleases++;
                publishStats(log);
                return;
            }
            if (log.incoherent)
            {
                return;
            }
            armedWrites = log.writes;
            log.stats.idleCompactions++;
        }

        // Unlocked, like any other boundary: a trusted, eligible log that ends in ground is applied as a snapshot,
        // anything else is replayed exactly. It may re-arm this timer once it empties the log.
        if (idleStopped(g, log))
        {
            return;
        }
        InprocDirectWriteCompact(true);

        // The snapshot provider may have run for a while: rundown may have started meanwhile.
        if (idleStopped(g, log))
        {
            return;
        }
        gci.LockConsole();
        const auto unlock = wil::scope_exit([&] { gci.UnlockConsole(); });
        if (idleStopped(g, log) || log.writes != armedWrites || log.text.capacity() <= log.limits.trustChars)
        {
            return;
        }
        if (!log.text.empty())
        {
            // Skipped (another thread held the console lock or awaited a snapshot): try again later.
            armIdleRelease(log);
            return;
        }
        log.text.release();
        log.stats.idleReleases++;
        publishStats(log);
    }

    // Console lock held. Called after a direct write, or when the log was just emptied but kept its buffer.
    void armIdleRelease(DirectWriteLog& log) noexcept
    {
        if (log.idleArmed || log.idleStopping.load() || log.limits.idleReleaseMs == 0 || log.text.capacity() <= log.limits.trustChars)
        {
            return;
        }
        auto timer = log.idleTimer.load();
        if (!timer)
        {
            timer = CreateThreadpoolTimer(&idleReleaseCallback, nullptr, nullptr);
            if (!timer)
            {
                return;
            }
            log.idleTimer.store(timer);
        }
        log.idleArmed = true;
        log.idleArmedWrites = log.writes;
        ULARGE_INTEGER due;
        due.QuadPart = static_cast<ULONGLONG>(-(static_cast<LONGLONG>(log.limits.idleReleaseMs) * 10000));
        FILETIME ft{ due.LowPart, due.HighPart };
        SetThreadpoolTimer(timer, &ft, 0, log.limits.idleReleaseMs / 4);
    }

    enum class ReplayReason
    {
        Locked,
        Boundary,
        Trust,
        Fallback,
        Hard,
    };

    // Parses the whole log into conhost, discarding whatever that would send to the terminal. Console lock held.
    void replayLocked(CONSOLE_INFORMATION& gci, DirectWriteLog& log, const ReplayReason reason) noexcept
    {
        auto& g = ServiceLocator::LocateGlobals();
        g.inprocGeneration++;
        if (log.text.empty() || log.draining)
        {
            return;
        }

        // Ineligible text may be handled differently by conhost and the terminal (modes, buffers, OSC, ...).
        // Eligible text that ends mid-sequence is fine: both parsers are now in the same partial sequence.
        if (!log.classifier.eligible || log.classifier.highSurrogate)
        {
            log.trusted = false;
        }

        log.draining = true;
        g.inprocReplaying = true;
        const auto done = wil::scope_exit([&] {
            log.draining = false;
            g.inprocReplaying = false;
        });

        try
        {
            // Anything conhost queued before the replay is real output; send it now, outside the discarded region.
            if (auto writer = gci.GetVtWriter())
            {
                writer.Submit();
            }

            auto text = std::move(log.text);
            log.text.release();
            log.stats.replays++;
            log.stats.replayedChars += text.size();
            switch (reason)
            {
            case ReplayReason::Locked:
                log.stats.replaysLocked++;
                break;
            case ReplayReason::Boundary:
                log.stats.replaysBoundary++;
                break;
            case ReplayReason::Trust:
                log.stats.replaysTrust++;
                break;
            case ReplayReason::Fallback:
                log.stats.replaysFallback++;
                break;
            case ReplayReason::Hard:
                log.stats.replaysHard++;
                break;
            }
            const auto publish = wil::scope_exit([&] { publishStats(log); });

            // The terminal already received this text. Whatever conhost would forward or answer while parsing it
            // again (passthrough, CUP/SGR, LNM injections, ...) is dropped. ReturnResponse is a no-op in VtIo mode
            // and inprocReplaying suppresses conhost's own side effects (bell, clipboard, MIDI, window).
            const auto vtio = gci.GetVtIo();
            auto writer = gci.GetVtWriter();
            const auto saved = vtio ? vtio->SavePendingOutput() : std::pair<size_t, bool>{};
            {
                // Restore even if parsing throws, so a partial replay can't leak to the terminal either.
                const auto restore = wil::scope_exit([&] {
                    if (vtio)
                    {
                        vtio->RestorePendingOutput(saved);
                    }
                });
                auto& stateMachine = gci.GetActiveOutputBuffer().GetStateMachine();
                text.forEach([&](const std::wstring_view piece) { stateMachine.ProcessString(piece); });
            }
            if (writer)
            {
                writer.Submit();
            }

            // A lone high surrogate may be buffered or replaced differently by the parser; don't reason about it.
            log.continuable = log.classifier.eligible && !log.classifier.highSurrogate;
            log.continuableGeneration = g.inprocGeneration;

            // Reuse streaming-sized buffers without retaining unusually large bursts.
            text.clear();
            if (text.capacity() <= log.limits.retainChars && log.text.empty())
            {
                log.text = std::move(text);
                armIdleRelease(log);
            }
        }
        catch (...)
        {
            LOG_CAUGHT_EXCEPTION();
            log.text.release();
            log.incoherent = true;
            log.trusted = false;
            log.continuable = false;
            gci.GetActiveOutputBuffer().GetActiveBuffer().SetConptyCursorPositionMayBeWrong();
        }
    }

    void syncWithReason(const ReplayReason reason) noexcept
    {
        auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
        gci.LockConsole();
        const auto unlock = wil::scope_exit([&] { gci.UnlockConsole(); });
        replayLocked(gci, directWriteLog(), reason);
    }

    // Conhost's side of the comparison, captured with the same builder as the terminal's. Console lock held.
    // Conhost's ConPTY buffer has no scrollback: the viewport must be the whole buffer, so applying is total.
    bool captureConhost(CONSOLE_INFORMATION& gci, InprocSnapshot::Data& d, bool& lineFeed)
    {
        auto& active = gci.GetActiveOutputBuffer().GetActiveBuffer();
        const auto viewport = active.GetViewport();
        const auto size = active.GetBufferSize();
        if (viewport.Top() != 0 || viewport.Left() != 0 || viewport.Width() != size.Width() || viewport.Height() != size.Height())
        {
            return false;
        }
        if (!InprocSnapshot::CaptureScreen(active.GetTextBuffer(), 0, size.Height(), d))
        {
            return false;
        }

        auto& stateMachine = gci.GetActiveOutputBuffer().GetStateMachine();
        til::inclusive_rect margins;
        if (!conhostEngine(gci).Dispatch().GetCoherenceState(d.state, margins, lineFeed))
        {
            return false;
        }
        d.marginTop = margins.top;
        d.marginBottom = margins.bottom;
        WI_SetFlagIf(d.flags, InprocSnapshot::AltBuffer, &active != &active.GetMainBuffer());
        WI_SetFlagIf(d.flags, InprocSnapshot::ParserGround, stateMachine.IsGround());
        return true;
    }

    struct SnapshotRequest
    {
        InprocSnapshot::Data data;
        bool received = false;
        bool valid = false;
    };

    void CALLBACK snapshotSink(void* context, const INPROC_CONPTY_SNAPSHOT* snapshot) noexcept
    {
        auto& request = *static_cast<SnapshotRequest*>(context);
        if (request.received || !snapshot)
        {
            request.valid = false;
            return;
        }
        request.received = true;
        try
        {
            request.valid = request.data.Assign(*snapshot);
        }
        catch (...)
        {
            request.valid = false;
        }
    }

    // Terminal-side state that conhost must share for the terminal's screen to stand in for parsing the log.
    bool compatible(const InprocSnapshot::Data& terminal, const InprocSnapshot::Data& conhost, const bool conhostLineFeed, const bool conhostContinued) noexcept
    {
        return terminal.width == conhost.width && terminal.height == conhost.height &&
               WI_IsFlagSet(terminal.flags, InprocSnapshot::ParserGround) &&
               (WI_IsFlagSet(conhost.flags, InprocSnapshot::ParserGround) || conhostContinued) &&
               WI_IsFlagSet(terminal.flags, InprocSnapshot::AltBuffer) == WI_IsFlagSet(conhost.flags, InprocSnapshot::AltBuffer) &&
               // conhost hands the terminal CRLF for each LF unless DISABLE_NEWLINE_AUTO_RETURN; a terminal in LNM
               // would turn the LF of a CRLF into CRLF too, which only matches conhost's LF translation.
               (WI_IsFlagClear(terminal.flags, InprocSnapshot::LineFeedMode) || conhostLineFeed) &&
               terminal.state == conhost.state;
    }
}

InprocDirectWriteLimits& InprocDirectWriteGetLimits() noexcept
{
    return directWriteLog().limits;
}

void InprocDirectWriteStopIdleRelease() noexcept
{
    auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
    // Waiting below needs the console lock to be free (a callback may need it) and must not wait for the calling
    // callback itself. Neither holds at rundown (RundownAndExit drops every lock this thread holds, and no idle
    // callback path reaches RundownAndExit); if it ever did, quiescence couldn't be guaranteed: fail loudly.
    FAIL_FAST_IF(gci.IsConsoleLocked() || t_inIdleCallback);

    auto& log = directWriteLog();
    PTP_TIMER timer;
    {
        // Same lock as armIdleRelease's check, create and arm: after this, no writer can touch the handle.
        gci.LockConsole();
        const auto unlock = wil::scope_exit([&] { gci.UnlockConsole(); });
        log.idleStopping.store(true);
        log.idleArmed = false;
        timer = log.idleTimer.exchange(nullptr);
        if (timer)
        {
            SetThreadpoolTimer(timer, nullptr, 0, 0);
        }
    }
    if (!timer)
    {
        return;
    }
    // Unlocked: drops a callback that hasn't started and waits for running ones, which re-check the flag before
    // and after each console lock they take (including after the snapshot provider returns) and can't re-arm.
    WaitForThreadpoolTimerCallbacks(timer, TRUE);
    CloseThreadpoolTimer(timer);
}

InprocDirectWriteStats InprocDirectWriteGetStats() noexcept
{
    return directWriteLog().stats;
}

bool InprocDirectWriteIsTrusted() noexcept
{
    return directWriteLog().trusted;
}

void InprocDirectWriteInvalidate() noexcept
{
    directWriteLog().trusted = false;
}

// Exact replay. Every internal path that parses or mutates conhost's buffer calls this first (with the lock held),
// so it also bumps the generation that lazy compaction validates across its unlocked snapshot request.
void InprocDirectWriteSync() noexcept
{
    syncWithReason(ReplayReason::Locked);
}

// For internal paths where conhost mutates its buffer on its own (legacy writes, internal VT, PTY signals):
// apply the log first, then conhost no longer provably matches the terminal.
void InprocDirectWriteSyncAndInvalidate() noexcept
{
    InprocDirectWriteSync();
    InprocDirectWriteInvalidate();
}

// Lazy coherence (v4). Called by the console IO thread at a genuinely unlocked boundary (IoSorter/ApiSorter, before
// any dispatch locks the console). needsCoherence: the next API reads or modifies conhost's state.
// Otherwise this only bounds the log's memory. Never loses text: on any doubt it falls back to exact replay.
void InprocDirectWriteCompact(const bool needsCoherence) noexcept
{
    auto& g = ServiceLocator::LocateGlobals();
    auto& gci = g.getConsoleInformation();
    if (!g.inprocSinkUtf16)
    {
        return;
    }
    // Nested inside a locked caller: unlocking here would expose half-done work. The caller's own exact replay
    // (CheckReadback, WriteCharsLegacy, ...) keeps it coherent instead.
    if (gci.IsConsoleLocked())
    {
        return;
    }

    auto& log = directWriteLog();
    gci.LockConsole();
    auto locked = true;
    const auto unlock = wil::scope_exit([&] {
        if (!locked)
        {
            gci.LockConsole();
        }
        publishStats(log);
        gci.UnlockConsole();
    });

    const auto size = log.text.size();
    // Another thread (the idle timer or the IO thread) is waiting for a snapshot. Don't request a second one:
    // a locked path that needs coherence still replays exactly, and that replay voids the other snapshot.
    if (size == 0 || log.incoherent || log.draining || log.snapshotting)
    {
        return;
    }

    const auto trusted = log.trusted.load();
    const auto capped = size >= log.limits.compactChars;
    const auto wantsTrust = !trusted && size >= log.limits.trustChars;
    // A log that's already ineligible will be replayed in full eventually; doing it now costs nothing extra and
    // lets the following text start a fresh, eligible log (e.g. after a benchmark's ESC[2J prelude).
    if (!needsCoherence && !capped && !wantsTrust && log.classifier.eligible)
    {
        return;
    }

    const auto provider = g.inprocSnapshotProvider;

    // Only memory/trust housekeeping is due, and the log is still eligible but ends inside a sequence (or a
    // surrogate pair): a snapshot can't stand in for it yet, but replaying it would cost the very parse this avoids.
    // Leave it for a later boundary, which usually ends at a safe point; hardChars still bounds memory.
    if (!needsCoherence && provider && log.classifier.eligible && !log.classifier.SafeEnd())
    {
        log.stats.deferrals++;
        return;
    }

    // Exact replay whenever a snapshot can't stand in for the text, or isn't worth an unlocked round trip.
    const auto eligible = provider && log.classifier.SafeEnd();
    if (!eligible || (trusted ? size < log.limits.replayChars && !capped : !wantsTrust))
    {
        replayLocked(gci, log, ReplayReason::Boundary);
        return;
    }

    try
    {
        auto conhost = std::make_unique<InprocSnapshot::Data>();
        auto conhostLineFeed = false;
        if (!trusted)
        {
            // Establish trust: parse once, then compare conhost's screen with the terminal's.
            log.stats.trustAttempts++;
            replayLocked(gci, log, ReplayReason::Trust);
            if (log.incoherent || !log.text.empty())
            {
                return;
            }
        }
        if (!captureConhost(gci, *conhost, conhostLineFeed))
        {
            if (trusted)
            {
                log.stats.fallbacks++;
                replayLocked(gci, log, ReplayReason::Fallback);
            }
            return;
        }

        const auto generation = g.inprocGeneration;
        const auto continued = trusted && log.continued;
        const auto active = &gci.GetActiveOutputBuffer().GetActiveBuffer();
        const auto context = g.inprocSnapshotContext;
        const auto lastPrinted = log.classifier.lastPrinted;

        // Unlocked: the terminal may need to flush output, write responses into the input pipe (which conhost's
        // input thread consumes under the console lock), or resize. Nothing here waits for the console lock.
        auto request = std::make_unique<SnapshotRequest>();
        log.snapshotting = true;
        locked = false;
        gci.UnlockConsole();
        const auto hr = provider(context, log.limits.providerTimeoutMs, &snapshotSink, request.get());
        gci.LockConsole();
        locked = true;
        log.snapshotting = false;
        // Running down: leave the log as it is (it's never read again) rather than parse it now.
        if (log.idleStopping.load())
        {
            return;
        }

        // Anything else that touched conhost's buffer or produced terminal output in the meantime bumped the
        // generation (exact replays, PTY signals, cooked-read echo, any VtIo output). Then the snapshot may predate
        // or postdate conhost's state: never apply it. The log itself is still intact (or was replayed by others).
        const auto current = g.inprocGeneration == generation && !log.draining && !log.incoherent &&
                             &gci.GetActiveOutputBuffer().GetActiveBuffer() == active && log.text.size() == (trusted ? size : 0);
        const auto ok = SUCCEEDED(hr) && request->received && request->valid && current &&
                        compatible(request->data, *conhost, conhostLineFeed, continued);

        if (!trusted)
        {
            // The terminal's screen must now be exactly conhost's: the replay just parsed the same text.
            if (ok && request->data.SameScreen(*conhost))
            {
                log.trusted = true;
                log.baselineExternalWrites = request->data.externalWrites;
                log.baselineResizes = request->data.resizes;
                log.stats.trustEstablished++;
            }
            return;
        }

        if (!ok || request->data.externalWrites != log.baselineExternalWrites || request->data.resizes != log.baselineResizes)
        {
            // A stale or racing snapshot is only a missed shortcut; an epoch or state mismatch means the screens
            // may have diverged, so require a fresh comparison before trusting a snapshot again.
            if (current && SUCCEEDED(hr) && request->valid)
            {
                log.trusted = false;
            }
            log.stats.fallbacks++;
            replayLocked(gci, log, ReplayReason::Fallback);
            return;
        }

        // Apply: the log is classifier-eligible and ends in ground (finishing the sequence conhost's parser may
        // still be inside, if continued), and the state the log can't change is equal on both sides; so this is
        // what parsing the log would have produced.
        auto& buffer = active->GetTextBuffer();
        if (!InprocSnapshot::ApplyScreen(buffer, request->data))
        {
            log.stats.fallbacks++;
            replayLocked(gci, log, ReplayReason::Fallback);
            return;
        }
        if (continued)
        {
            gci.GetActiveOutputBuffer().GetStateMachine().ResetState();
        }
        auto& engine = conhostEngine(gci);
        engine.Dispatch().SetCoherenceMargins({ 0, request->data.marginTop, 0, request->data.marginBottom });
        if (lastPrinted >= 0)
        {
            engine.SetLastPrintedChar(static_cast<wchar_t>(lastPrinted));
        }
        g.inprocGeneration++;
        log.stats.snapshots++;
        log.stats.snapshotChars += log.text.size();
        log.text.clear();
        if (log.text.capacity() > log.limits.retainChars)
        {
            log.text.release();
        }
        armIdleRelease(log);
        log.classifier.Reset(true);
        log.continuable = false;
        log.continued = false;
    }
    catch (...)
    {
        LOG_CAUGHT_EXCEPTION();
        if (!locked)
        {
            gci.LockConsole();
            locked = true;
        }
        log.snapshotting = false;
        log.trusted = false;
        replayLocked(gci, log, ReplayReason::Fallback);
        if (log.text.empty())
        {
            log.text.release();
        }
    }
}

bool InprocDirectWriteIsIncoherent() noexcept
{
    return directWriteLog().incoherent;
}

void InprocDirectWriteReset(const bool incoherent) noexcept
{
    auto& log = directWriteLog();
    log.text.release();
    log.incoherent = incoherent;
    log.draining = false;
    log.snapshotting = false;
    log.idleArmed = false;
    if (const auto timer = log.idleTimer.load())
    {
        SetThreadpoolTimer(timer, nullptr, 0, 0);
    }
    log.idleStopping.store(false);
    log.classifier.Reset(true);
    log.continuable = false;
    log.continued = false;
    log.trusted = false;
    log.baselineExternalWrites = 0;
    log.baselineResizes = 0;
    log.stats = {};
    log.limits = {};
}

size_t InprocDirectWritePendingSize() noexcept
{
    return directWriteLog().text.size();
}

// Fail-closed guard for APIs that return conhost's buffer contents.
[[nodiscard]] HRESULT InprocDirectWriteCheckReadback() noexcept
{
    if (ServiceLocator::LocateGlobals().inprocSinkUtf16)
    {
        InprocDirectWriteSync();
        if (InprocDirectWriteIsIncoherent())
        {
            return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
        }
    }
    return S_OK;
}

// Applies what AdaptDispatch would have done to conhost's input-side state, for the modes the scanner reports.
// Disabling focus events or win32-input-mode (or RIS) must not reach the terminal unmodified, because conhost
// itself depends on them; like WriteCharsVT's injections, the re-enable sequence is inserted right after.
static void ApplyDirectMode(CONSOLE_INFORMATION& gci, InprocModeScanner::Event event, unsigned mode, bool enable, size_t end, std::vector<DirectInjection>& injections)
{
    using Mode = TerminalInput::Mode;
    auto& input = gci.GetActiveInputBuffer()->GetTerminalInput();

    switch (event)
    {
    case InprocModeScanner::Event::KeypadApplication:
    case InprocModeScanner::Event::KeypadNumeric:
        input.SetInputMode(Mode::Keypad, enable);
        return;
    case InprocModeScanner::Event::HardReset:
        input.ResetInputModes();
        input.UseMainScreenBuffer();
        gci.SetBracketedPasteMode(false);
        injections.push_back({ end, L"\x1b[?1004h\x1b[?9001h" });
        return;
    case InprocModeScanner::Event::PrivateMode:
        break;
    }

    switch (mode)
    {
    case 1:
        input.SetInputMode(Mode::CursorKey, enable);
        break;
    case 8:
        input.SetInputMode(Mode::AutoRepeat, enable);
        break;
    case 66:
        input.SetInputMode(Mode::Keypad, enable);
        break;
    case 67:
        input.SetInputMode(Mode::BackarrowKey, enable);
        break;
    case 1000:
        input.SetInputMode(Mode::DefaultMouseTracking, enable);
        break;
    case 1002:
        input.SetInputMode(Mode::ButtonEventMouseTracking, enable);
        break;
    case 1003:
        input.SetInputMode(Mode::AnyEventMouseTracking, enable);
        break;
    case 1005:
        input.SetInputMode(Mode::Utf8MouseEncoding, enable);
        break;
    case 1006:
        input.SetInputMode(Mode::SgrMouseEncoding, enable);
        break;
    case 1015:
        input.SetInputMode(Mode::UrxvtMouseEncoding, enable);
        break;
    case 1016:
        input.SetInputMode(Mode::SgrPixelMouseEncoding, enable);
        break;
    case 1004:
        input.SetInputMode(Mode::FocusEvent, enable);
        if (!enable)
        {
            injections.push_back({ end, L"\x1b[?1004h" });
        }
        break;
    case 1007:
        input.SetInputMode(Mode::AlternateScroll, enable);
        break;
    case 47:
    case 1047:
    case 1049:
        // Only the input side here; replaying the log (InprocDirectWriteSync) later switches conhost's buffer too.
        if (enable)
        {
            input.UseAlternateScreenBuffer();
        }
        else
        {
            input.UseMainScreenBuffer();
        }
        break;
    case 2004:
        gci.SetBracketedPasteMode(enable);
        break;
    case 9001:
        input.SetInputMode(Mode::Win32, enable);
        if (!enable)
        {
            injections.push_back({ end, L"\x1b[?9001h" });
        }
        break;
    default:
        break;
    }
}

static void WriteCharsDirect(SCREEN_INFORMATION& screenInfo, const std::wstring_view& str, Globals& g)
{
    auto& gci = g.getConsoleInformation();

    // Flush anything conhost already queued for the terminal, so the direct text stays in order behind it.
    if (auto writer = gci.GetVtWriterForBuffer(&screenInfo))
    {
        writer.Submit();
    }

    // Log the text as the client wrote it, so InprocDirectWriteSync() can replay it into conhost later.
    // conhost then applies its own LF translation and mode handling, exactly like the normal path would.
    // The tier 1 injections below are deliberately not logged: they're for the terminal only.
    // There's no eager parse anymore: conhost catches up at the next unlocked boundary that needs it (see
    // InprocDirectWriteCompact). hardChars only bounds memory for a client that floods without ever yielding.
    g.inprocCoherenceSync = &InprocDirectWriteSyncAndInvalidate;
    g.inprocCoherenceCompact = &InprocDirectWriteCompact;
    g.inprocCoherenceInvalidate = &InprocDirectWriteInvalidate;
    auto& log = directWriteLog();
    // The classifier examined all of str and found no ESC (see DirectWriteClassifier::Feed).
    auto classifiedNoEsc = false;
    // ...or found only sequences the tier 1 scanner ignores (see DirectWriteClassifier::ScanQuiet).
    auto classifiedQuiet = false;
    if (!log.incoherent && !log.text.empty() && log.text.size() + str.size() > log.limits.hardChars)
    {
        syncWithReason(ReplayReason::Hard);
    }
    if (!log.incoherent)
    {
        try
        {
            if (log.text.empty())
            {
                // The classifier's claims hold only for text that starts while conhost's parser is in ground, or
                // in the exact partial sequence the classifier saw the last replay end in (nothing parsed since).
                const auto& stateMachine = screenInfo.GetStateMachine(); const auto ground = stateMachine.IsGround(); const auto ansi = stateMachine.GetParserMode(StateMachine::Mode::Ansi); // VT52: ESC [ / ESC ] aren't CSI/OSC, so replay exactly (#10)
                log.continued = ansi && !ground && log.continuable && log.continuableGeneration == g.inprocGeneration &&
                                log.classifier.state != DirectWriteClassifier::State::Ground;
                if (log.continued)
                {
                    log.classifier.Continue();
                    log.stats.continuations++;
                }
                else
                {
                    log.classifier.Reset(ground && ansi);
                }
            }
            // Once past small batches, reserve one compaction cycle instead of repeatedly growing it. The headroom
            // lets the write that crosses compactChars fit, instead of growing the buffer 1.5x (and retaining that).
            constexpr size_t reserveHeadroomChars = 128 * 1024;
            const auto reserveChars = std::min(log.limits.compactChars, log.limits.retainChars);
            if (log.text.capacity() < reserveChars &&
                str.size() <= reserveChars - log.text.size() &&
                log.text.size() + str.size() > log.limits.trustChars)
            {
                log.text.reserve(reserveChars + reserveHeadroomChars);
            }
            log.text.append(str);
            log.writes++;
            // One timer per idle period: a streaming writer only bumps the count; the callback re-arms.
            armIdleRelease(log);
            const auto before = log.classifier.state;
            classifiedNoEsc = log.classifier.Feed(str);
            classifiedQuiet = classifiedNoEsc || DirectWriteClassifier::ScanQuiet(before, log.classifier);
        }
        catch (...)
        {
            classifiedNoEsc = false;
            classifiedQuiet = false;
            log.text.release();
            log.incoherent = true;
            log.trusted = false;
        }
    }

    // Tier 0: once the log is gone, conhost's cursor didn't move, so make GetConsoleScreenBufferInfo ask the terminal.
    if (log.incoherent)
    {
        screenInfo.SetConptyCursorPositionMayBeWrong();
    }

    // Tier 1. The console lock serializes all callers, so function-local statics are safe to reuse.
    static InprocModeScanner scanner;
    static std::vector<DirectInjection> injections;
    injections.clear();
    // In ground, Scan of classifier-quiet text is a no-op that ends in ground, so it's skipped (see ScanDirect).
    ScanDirect(scanner, classifiedQuiet, str, [&](InprocModeScanner::Event event, unsigned mode, bool enable, size_t end) {
        ApplyDirectMode(gci, event, mode, enable, end, injections);
    });

    // LF -> CRLF and tier 1 injections are applied in a reused scratch buffer, so the terminal still gets one call per write.
    const auto translateLF = WI_IsFlagClear(screenInfo.OutputMode, DISABLE_NEWLINE_AUTO_RETURN);
    static std::wstring scratch;
    if (!RewriteDirect(str, translateLF, injections, scratch))
    {
        g.inprocSinkUtf16(g.inprocSinkContext, str.data(), str.size());
        return;
    }
    g.inprocSinkUtf16(g.inprocSinkContext, scratch.data(), scratch.size());
}

// This is the main entrypoint for conhost to write VT to the buffer.
// This wrapper around StateMachine exists so that we can add the necessary ConPTY transformations.
void WriteCharsVT(SCREEN_INFORMATION& screenInfo, const std::wstring_view& str, std::string_view utf8)
{
    // In-process direct write: only client WriteConsole calls take the direct path (see DoWriteConsole).
    // Internal callers (scroll/clear shims, cooked read echo) parse here, so the log must be applied first.
    if (ServiceLocator::LocateGlobals().inprocSinkUtf16)
    {
        InprocDirectWriteSyncAndInvalidate();
    }

    auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
    auto& stateMachine = screenInfo.GetStateMachine();
    // If the given screenInfo is the alternate screen buffer, disabling the alternate screen buffer in this
    // VT payload will cause the pointer to be invalidated. We thus need to get all the information we need now.
    auto disableNewlineTranslation = WI_IsFlagSet(screenInfo.OutputMode, DISABLE_NEWLINE_AUTO_RETURN);
    // When switch between the main and alt-buffer SCREEN_INFORMATION::GetActiveBuffer()
    // may change, so get the VtIo reference now, just in case.
    auto writer = gci.GetVtWriterForBuffer(&screenInfo);

    const auto a11y = raiseAccessibilityEventsOnExit(screenInfo);
    const auto snap = screenInfo.SnapOnOutput();

    stateMachine.ProcessString(str);

    if (writer)
    {
        const auto& injections = stateMachine.GetInjections();

        // If the caller already has the text as well-formed UTF-8 and nothing needs to be injected into it,
        // we can forward it as is, instead of encoding the UTF-16 `str` again.
        if (!utf8.empty() && injections.empty())
        {
            if (disableNewlineTranslation)
            {
                writer.WriteUTF8(utf8);
            }
            else
            {
                writer.WriteUTF8TranslateCRLF(utf8);
            }
            writer.Submit();
            return;
        }

        size_t offset = 0;

        // DISABLE_NEWLINE_AUTO_RETURN not being set is equivalent to a LF -> CRLF translation.
        const auto write = [&](size_t beg, size_t end) {
            const auto chunk = til::safe_slice_abs(str, beg, end);
            if (disableNewlineTranslation)
            {
                writer.WriteUTF16(chunk);
            }
            else
            {
                writer.WriteUTF16TranslateCRLF(chunk);
            }
        };

        // When we encounter something like a RIS (hard reset), we must re-enable
        // modes that we rely on (like the Win32 Input Mode). To do this, the VT
        // parser tells us the positions of any such relevant VT sequences.
        for (const auto& injection : injections)
        {
            write(offset, injection.offset);
            offset = injection.offset;

            std::string_view sequence;
            switch (injection.type)
            {
            case InjectionType::RIS:
                sequence = "\x1b[?1004h\x1b[?9001h";
                break;
            case InjectionType::DECSET_FOCUS:
                sequence = "\x1b[?1004h";
                break;
            case InjectionType::W32IM:
                sequence = "\x1b[?9001h";
                break;
            case InjectionType::LNM:
                // LNM controls the LF/CRLF translation explicitly, so we don't need to do it anymore,
                // and we MUST not do it anymore, because now `disableNewlineTranslation` is stale.
                //
                // TODO: Technically speaking, we never need to translate newlines again until
                //       SetConsoleMode is called and it may be worth caching this information.
                disableNewlineTranslation = true;
                continue;
            default:
                assert(false);
                break;
            }

            writer.WriteUTF8(sequence);
        }

        write(offset, std::wstring_view::npos);
        writer.Submit();
    }
}

// Erases all contents of the given screenInfo, including the current screen and scrollback.
void WriteClearScreen(SCREEN_INFORMATION& screenInfo)
{
    WriteCharsVT(
        screenInfo,
        L"\x1b[H" // CUP to home
        L"\x1b[2J" // Erase in Display: clear the screen
        L"\x1b[3J" // Erase in Display: clear the scrollback buffer
    );
}

// Routine Description:
// - Takes the given text and inserts it into the given screen buffer.
// Note:
// - Console lock must be held when calling this routine
// - String has been translated to unicode at this point.
// Arguments:
// - pwchBuffer - wide character text to be inserted into buffer
// - pcbBuffer - byte count of pwchBuffer on the way in, number of bytes consumed on the way out.
// - screenInfo - Screen Information class to write the text into at the current cursor position
[[nodiscard]] HRESULT DoWriteConsole(SCREEN_INFORMATION& screenInfo, std::wstring_view str, std::string_view utf8)
try
{
    if (WI_IsAnyFlagClear(screenInfo.OutputMode, ENABLE_VIRTUAL_TERMINAL_PROCESSING | ENABLE_PROCESSED_OUTPUT))
    {
        WriteCharsLegacy(screenInfo, str, nullptr);
    }
    // In-process direct write, only for the active buffer: an inactive buffer's text must not reach the terminal.
    else if (auto& g = ServiceLocator::LocateGlobals(); g.inprocSinkUtf16 && &screenInfo.GetActiveBuffer() == &g.getConsoleInformation().GetActiveOutputBuffer())
    {
        WriteCharsDirect(screenInfo, str, g);
    }
    else
    {
        WriteCharsVT(screenInfo, str, utf8);
    }
    return S_OK;
}
CATCH_RETURN()

// Routine Description:
// - Writes non-Unicode formatted data into the given console output object.
// - This method will convert from the given input into wide characters before chain calling the wide character version of the function.
//   It uses the current Output Codepage for conversions (set via SetConsoleOutputCP).
// - NOTE: This may be blocked for various console states and will return a wait context pointer if necessary.
// Arguments:
// - context - the console output object to write the new text into
// - buffer - char/byte text buffer provided by client application to insert
// - read - character count of the number of characters (also bytes because A version) we were able to insert before returning
// - waiter - If we are blocked from writing now and need to wait, this is filled with contextual data for the server to restore the call later
// Return Value:
// - S_OK if successful.
// - S_OK if we need to wait (check if ppWaiter is not nullptr).
// - Or a suitable HRESULT code for math/string/memory failures.
[[nodiscard]] HRESULT ApiRoutines::WriteConsoleAImpl(IConsoleOutputObject& context,
                                                     const std::string_view buffer,
                                                     size_t& read,
                                                     CONSOLE_API_MSG* pWaitReplyMessage) noexcept
{
    try
    {
        // Ensure output variables are initialized.
        read = 0;

        if (buffer.empty())
        {
            return S_OK;
        }

        LockConsole();
        auto unlock{ wil::scope_exit([&] { UnlockConsole(); }) };

        auto& screenInfo{ context.GetActiveBuffer() };
        const auto& consoleInfo{ ServiceLocator::LocateGlobals().getConsoleInformation() };
        const auto codepage{ consoleInfo.OutputCP };
        auto leadByteCaptured{ false };
        auto leadByteConsumed{ false };
        // Reusing the buffer saves an allocation on every call. Like u8State, it's protected by the console lock.
        static std::wstring wstr;
        static til::u8state u8State{};
        wstr.clear();
        // The lock is still held when this runs, as it's declared after `unlock`.
        const auto trimBuffer = wil::scope_exit([&] {
            if (wstr.capacity() > 128 * 1024)
            {
                std::wstring{}.swap(wstr);
            }
        });
        std::string_view utf8;

        // Convert our input parameters to Unicode
        if (codepage == CP_UTF8)
        {
            RETURN_IF_FAILED(til::u8u16(buffer, wstr, u8State, &utf8));
            read = buffer.size();
        }
        else
        {
            // In case the codepage changes from UTF-8 to another,
            // we discard partials that might still be cached.
            u8State.reset();

            int mbPtrLength{};
            RETURN_IF_FAILED(SizeTToInt(buffer.size(), &mbPtrLength));

            // (buffer.size() + 2) I think because we might be shoving another unicode char
            // from screenInfo->WriteConsoleDbcsLeadByte in front
            // because we previously checked that buffer.size() fits into an int, +2 won't cause an overflow of size_t
            wstr.resize(buffer.size() + 2);

            auto wcPtr{ wstr.data() };
            auto mbPtr{ buffer.data() };
            size_t dbcsLength{};
            if (screenInfo.WriteConsoleDbcsLeadByte[0] != 0 && gsl::narrow_cast<byte>(*mbPtr) >= byte{ ' ' })
            {
                // there was a portion of a dbcs character stored from a previous
                // call so we take the 2nd half from mbPtr[0], put them together
                // and write the wide char to wcPtr[0]
                screenInfo.WriteConsoleDbcsLeadByte[1] = gsl::narrow_cast<byte>(*mbPtr);

                try
                {
                    const auto wFromComplemented{
                        ConvertToW(codepage, { reinterpret_cast<const char*>(screenInfo.WriteConsoleDbcsLeadByte), ARRAYSIZE(screenInfo.WriteConsoleDbcsLeadByte) })
                    };

                    FAIL_FAST_IF(wFromComplemented.size() != 1);
                    dbcsLength = sizeof(wchar_t);
                    wcPtr[0] = wFromComplemented.at(0);
                    mbPtr++;
                }
                catch (...)
                {
                    dbcsLength = 0;
                }

                // this looks weird to be always incrementing even if the conversion failed, but this is the
                // original behavior so it's left unchanged.
                wcPtr++;
                mbPtrLength--;

                // Note that we used a stored lead byte from a previous call in order to complete this write
                // Use this to offset the "number of bytes consumed" calculation at the end by -1 to account
                // for using a byte we had internally, not off the stream.
                leadByteConsumed = true;
            }

            screenInfo.WriteConsoleDbcsLeadByte[0] = 0;

            // if the last byte in mbPtr is a lead byte for the current code page,
            // save it for the next time this function is called and we can piece it
            // back together then
            if (mbPtrLength != 0 && CheckBisectStringA(const_cast<char*>(mbPtr), mbPtrLength, &consoleInfo.OutputCPInfo))
            {
                screenInfo.WriteConsoleDbcsLeadByte[0] = gsl::narrow_cast<byte>(mbPtr[mbPtrLength - 1]);
                mbPtrLength--;

                // Note that we captured a lead byte during this call, but won't actually draw it until later.
                // Use this to offset the "number of bytes consumed" calculation at the end by +1 to account
                // for taking a byte off the stream.
                leadByteCaptured = true;
            }

            if (mbPtrLength != 0)
            {
                // convert the remaining bytes in mbPtr to wide chars
                mbPtrLength = sizeof(wchar_t) * MultiByteToWideChar(codepage, 0, mbPtr, mbPtrLength, wcPtr, mbPtrLength);
            }

            wstr.resize((dbcsLength + mbPtrLength) / sizeof(wchar_t));
        }

        auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
        if (WI_IsAnyFlagSet(gci.Flags, (CONSOLE_SUSPENDED | CONSOLE_SELECTING | CONSOLE_SCROLLBAR_TRACKING)))
        {
            const auto waiter = new WriteData(screenInfo, std::move(wstr), gci.OutputCP);

            // If there is a waiter, then we need to stow some additional information in the wait structure so
            // we can synthesize the correct byte count later when the wait routine is triggered.
            if (CP_UTF8 != codepage)
            {
                // For non-UTF8 codepages, save the lead byte captured/consumed data so we can +1 or -1 the final decoded count
                // in the WaitData::Notify method later.
                waiter->SetLeadByteAdjustmentStatus(leadByteCaptured, leadByteConsumed);
            }
            else
            {
                // For UTF8 codepages, just remember the consumption count from the UTF-8 parser.
                waiter->SetUtf8ConsumedCharacters(read);
            }

            std::ignore = ConsoleWaitQueue::s_CreateWait(pWaitReplyMessage, waiter);
            return CONSOLE_STATUS_WAIT;
        }

        // Make the W version of the call
        const auto hr = DoWriteConsole(screenInfo, wstr, utf8);

        // Calculate how many bytes of the original A buffer were consumed in the W version of the call to satisfy mbBufferRead.
        // For UTF-8 conversions, we've already returned this information above.
        if (CP_UTF8 != codepage)
        {
            size_t mbBufferRead{};

            // Start by counting the number of A bytes we used in printing our W string to the screen.
            try
            {
                mbBufferRead = GetALengthFromW(codepage, wstr);
            }
            CATCH_LOG();

            // If we captured a byte off the string this time around up above, it means we didn't feed
            // it into the WriteConsoleW above, and therefore its consumption isn't accounted for
            // in the count we just made. Add +1 to compensate.
            if (leadByteCaptured)
            {
                mbBufferRead++;
            }

            // If we consumed an internally-stored lead byte this time around up above, it means that we
            // fed a byte into WriteConsoleW that wasn't a part of this particular call's request.
            // We need to -1 to compensate and tell the caller the right number of bytes consumed this request.
            if (leadByteConsumed)
            {
                mbBufferRead--;
            }

            read = mbBufferRead;
        }

        return hr;
    }
    CATCH_RETURN();
}

// Routine Description:
// - Writes Unicode formatted data into the given console output object.
// - NOTE: This may be blocked for various console states and will return a wait context pointer if necessary.
// Arguments:
// - OutContext - the console output object to write the new text into
// - pwsTextBuffer - wide character text buffer provided by client application to insert
// - cchTextBufferLength - text buffer counted in characters
// - pcchTextBufferRead - character count of the number of characters we were able to insert before returning
// - ppWaiter - If we are blocked from writing now and need to wait, this is filled with contextual data for the server to restore the call later
// Return Value:
// - S_OK if successful.
// - S_OK if we need to wait (check if ppWaiter is not nullptr).
// - Or a suitable HRESULT code for math/string/memory failures.
[[nodiscard]] HRESULT ApiRoutines::WriteConsoleWImpl(IConsoleOutputObject& context,
                                                     const std::wstring_view buffer,
                                                     size_t& read,
                                                     CONSOLE_API_MSG* pWaitReplyMessage) noexcept
{
    try
    {
        LockConsole();
        auto unlock = wil::scope_exit([&] { UnlockConsole(); });

        auto& gci = ServiceLocator::LocateGlobals().getConsoleInformation();
        if (WI_IsAnyFlagSet(gci.Flags, (CONSOLE_SUSPENDED | CONSOLE_SELECTING | CONSOLE_SCROLLBAR_TRACKING)))
        {
            std::ignore = ConsoleWaitQueue::s_CreateWait(pWaitReplyMessage, new WriteData(context, std::wstring{ buffer }, gci.OutputCP));
            return CONSOLE_STATUS_WAIT;
        }

        read = 0;
        auto Status = DoWriteConsole(context, buffer);
        read = buffer.size();
        return Status;
    }
    CATCH_RETURN();
}
