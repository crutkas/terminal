/*++
Copyright (c) Microsoft Corporation
Licensed under the MIT license.

Module Name:
- _stream.h

Abstract:
- Process stream written content into the text buffer

Author:
- KazuM Jun.09.1997

Revision History:
- Remove FE/Non-FE separation in preparation for refactoring. (MiNiksa, 2014)
--*/

#pragma once

#include "writeData.hpp"

void WriteCharsLegacy(SCREEN_INFORMATION& screenInfo, const std::wstring_view& str, til::CoordType* psScrollY);
// `utf8` is optional. If it's not empty, it must be well-formed UTF-8 that is exactly the same text as `str`.
// It allows for forwarding the text to ConPTY without encoding `str` again.
void WriteCharsVT(SCREEN_INFORMATION& screenInfo, const std::wstring_view& str, std::string_view utf8 = {});
void WriteClearScreen(SCREEN_INFORMATION& screenInfo);

// In-process direct-write prototype: text written by the direct path reaches the terminal without
// conhost parsing it. It is logged, and conhost catches up lazily, only before something reads or modifies
// conhost's state (see ApiSorter/IoSorter): either by parsing the log (exact replay), or, when the log only
// contains allowlisted sequences and conhost was proven to match the terminal, by adopting the terminal's
// screen snapshot (O(screen) instead of O(bytes)). If logging or replay fails, conhost's buffer is
// incoherent for the rest of the session and buffer readback fails closed.
void InprocDirectWriteSync() noexcept;
// Sync, then forget the proof that conhost matches the terminal (for paths where conhost mutates itself).
void InprocDirectWriteSyncAndInvalidate() noexcept;
void InprocDirectWriteInvalidate() noexcept;
// Must be called without the console lock (it's a no-op otherwise). needsCoherence: conhost's state is about
// to be read or modified; otherwise this only bounds the log's memory and establishes trust.
void InprocDirectWriteCompact(bool needsCoherence) noexcept;
bool InprocDirectWriteIsIncoherent() noexcept;
bool InprocDirectWriteIsTrusted() noexcept;
// Drains, then returns ERROR_NOT_SUPPORTED if conhost's buffer can't be trusted (fail closed for readback APIs).
[[nodiscard]] HRESULT InprocDirectWriteCheckReadback() noexcept;
// Test hooks: forget the log (optionally marking conhost incoherent; also resets stats and limits), the pending
// log length, counters and tunables.
void InprocDirectWriteReset(bool incoherent = false) noexcept;
size_t InprocDirectWritePendingSize() noexcept;
// Published in this order (after the count) through InprocConptySetStatsBlock.
struct InprocDirectWriteStats
{
    uint64_t replays = 0;
    uint64_t replayedChars = 0;
    // replays by reason: a locked internal path (readback API, legacy write, PTY signal, ...) needed conhost's state;
    // an unlocked boundary needed it, or the log was ineligible / too small for a snapshot; establishing trust;
    // a snapshot couldn't be used; the hardChars memory backstop inside a write.
    uint64_t replaysLocked = 0;
    uint64_t replaysBoundary = 0;
    uint64_t replaysTrust = 0;
    uint64_t replaysFallback = 0;
    uint64_t replaysHard = 0;
    uint64_t snapshots = 0;
    uint64_t snapshotChars = 0;
    uint64_t trustAttempts = 0;
    uint64_t trustEstablished = 0;
    uint64_t fallbacks = 0;
    // An eligible log ended mid-sequence at a boundary that didn't need coherence: left for a later boundary.
    uint64_t deferrals = 0;
    // A log that started mid-sequence after a replay, but stayed classifiable (see DirectWriteClassifier).
    uint64_t continuations = 0;
    // The log's buffer was released after idleReleaseMs without writes.
    uint64_t idleReleases = 0;
    // The idle timer found a non-empty log and compacted it (snapshot or exact replay) before releasing.
    uint64_t idleCompactions = 0;
};
struct InprocDirectWriteLimits
{
    // Pending wchar_t above which an unlocked boundary compacts even without a reader.
    size_t compactChars = 4 * 1024 * 1024;
    // Below this, an untrusted log is just replayed on demand; at or above it, a trust attempt is made.
    size_t trustChars = 64 * 1024;
    // Below this, a trusted log is replayed on demand rather than asking the terminal for a snapshot.
    size_t replayChars = 64 * 1024;
    // Backstop for writers that never reach an unlocked boundary: exact replay inside the write.
    size_t hardChars = 16 * 1024 * 1024;
    // Keep cleared log buffers up to this capacity; release larger allocations at compaction/replay.
    size_t retainChars = 8 * 1024 * 1024;
    uint32_t providerTimeoutMs = 2000;
    // Once no write arrived for this long, compact a non-empty log and release its buffer (above trustChars).
    // 0 disables it. Off by default; the in-proc host enables it (a threadpool timer takes the console lock).
    uint32_t idleReleaseMs = 0;
};
InprocDirectWriteStats InprocDirectWriteGetStats() noexcept;
InprocDirectWriteLimits& InprocDirectWriteGetLimits() noexcept;
// Called at rundown before the console lock is taken for good, and never with it held (fail-fast otherwise).
// Under the console lock, stops the idle timer for good and detaches it from writers; then, unlocked, drops a
// pending callback, waits for running ones and closes the timer. On return the idle timer is quiescent.
void InprocDirectWriteStopIdleRelease() noexcept;
// NOTE: console lock must be held when calling this routine
// String has been translated to unicode at this point.
// `utf8` is the same as for WriteCharsVT.
[[nodiscard]] HRESULT DoWriteConsole(SCREEN_INFORMATION& screenInfo, std::wstring_view str, std::string_view utf8 = {});
