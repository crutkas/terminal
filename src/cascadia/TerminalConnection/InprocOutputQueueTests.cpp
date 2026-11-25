// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

// Standalone offline test for the direct-write delivery queue (GH#14000 prototype).
// Build: cl /nologo /std:c++17 /EHsc /W4 /WX /I . InprocOutputQueueTests.cpp && InprocOutputQueueTests.exe
// It models the two facts that broke 0.0.4.91: output produced before the terminal subscribes
// (Prestart) must not be lost, and the terminal's replies (DA1) need conhost's console lock, which the
// producer holds while it writes.
#include "InprocOutputQueue.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <string>

using namespace std::chrono_literals;

static int g_failures = 0;
#define CHECK(x)                                                                \
    do                                                                          \
    {                                                                           \
        if (!(x))                                                               \
        {                                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);            \
            ++g_failures;                                                       \
        }                                                                       \
    } while (0)

// A fake terminal: records everything delivered to it (its "parser") and answers DA1 synchronously
// through WriteInput, like ControlCore::_connectionOutputHandler does.
struct FakeTerminal
{
    std::mutex lock;
    std::condition_variable changed;
    std::wstring received;
    std::function<void(std::wstring_view)> writeInput;

    void Output(std::wstring_view text)
    {
        {
            std::lock_guard guard{ lock };
            received.append(text);
        }
        changed.notify_all();
        if (writeInput && text.find(L"\x1b[c") != std::wstring_view::npos)
        {
            writeInput(L"\x1b[?61;4;6;7;14;21;22;23;24;28;32;42c");
        }
    }

    bool WaitFor(std::wstring_view needle, std::chrono::milliseconds timeout)
    {
        std::unique_lock guard{ lock };
        return changed.wait_for(guard, timeout, [&] { return received.find(needle) != std::wstring::npos; });
    }
};

// A fake conhost: a console lock, plus an input thread that must take the console lock to accept
// input (like VtInputThread). WriteInput blocks until the input was accepted, which is the worst case
// for an overlapped pipe write that is still pending.
struct FakeConhost
{
    std::mutex consoleLock;
    std::mutex inputLock;
    std::condition_variable inputChanged;
    std::deque<std::wstring> inbox;
    std::wstring accepted;
    bool quit = false;
    std::thread inputThread{ [this] { _inputThread(); } };

    ~FakeConhost()
    {
        {
            std::lock_guard guard{ inputLock };
            quit = true;
        }
        inputChanged.notify_all();
        inputThread.join();
    }

    void WriteInput(std::wstring_view text)
    {
        std::unique_lock guard{ inputLock };
        inbox.emplace_back(text);
        inputChanged.notify_all();
        inputChanged.wait(guard, [&] { return quit || inbox.empty(); });
    }

    bool WaitAccepted(std::wstring_view needle, std::chrono::milliseconds timeout)
    {
        std::unique_lock guard{ inputLock };
        return inputChanged.wait_for(guard, timeout, [&] { return accepted.find(needle) != std::wstring::npos; });
    }

    void _inputThread()
    {
        std::unique_lock guard{ inputLock };
        for (;;)
        {
            inputChanged.wait(guard, [&] { return quit || !inbox.empty(); });
            if (quit)
            {
                return;
            }
            auto text = std::move(inbox.front());
            guard.unlock();
            {
                const std::lock_guard console{ consoleLock };
                guard.lock();
                accepted.append(text);
                inbox.pop_front();
            }
            inputChanged.notify_all();
        }
    }
};

// 0.0.4.91 lost everything conhost wrote between Prestart() and the terminal subscribing.
static void OutputBeforeStartIsDelivered()
{
    InprocOutputQueue queue;
    FakeTerminal terminal;
    queue.Push(L"\x1b[?1004h");
    queue.Push(L"Microsoft Windows\r\n");
    queue.Push(L"\x1b" L"7\x1b[2;50H\x1b[48;2;224;16;176m    \x1b[0m\x1b" L"8");
    queue.Start([&](std::wstring_view t) { terminal.Output(t); });
    CHECK(terminal.WaitFor(L"\x1b[0m\x1b" L"8", 5s));
    std::lock_guard guard{ terminal.lock };
    CHECK(terminal.received == L"\x1b[?1004hMicrosoft Windows\r\n\x1b" L"7\x1b[2;50H\x1b[48;2;224;16;176m    \x1b[0m\x1b" L"8");
}

// The client's DA1 query is produced under the console lock, and the terminal's reply needs the console
// lock to be accepted. The push must not wait for the reply; the reply lands once the lock is released.
static void Da1RoundTrip()
{
    FakeConhost conhost;
    FakeTerminal terminal;
    terminal.writeInput = [&](std::wstring_view t) { conhost.WriteInput(t); };
    InprocOutputQueue queue;
    queue.Start([&](std::wstring_view t) { terminal.Output(t); });
    {
        const std::lock_guard console{ conhost.consoleLock };
        queue.Push(L"\x1b[c");
        // The reply cannot be accepted while we hold the console lock, but the push must not wait for it.
        CHECK(terminal.WaitFor(L"\x1b[c", 5s));
    }
    CHECK(conhost.WaitAccepted(L"\x1b[?61;", 5s));
    queue.Stop();
}

// Backpressure while holding the console lock must stay bounded even when the consumer is stuck
// waiting for the console lock (the lock-order cycle that would otherwise deadlock).
static void BackpressureCannotDeadlock()
{
    FakeConhost conhost;
    FakeTerminal terminal;
    terminal.writeInput = [&](std::wstring_view t) { conhost.WriteInput(t); };
    InprocOutputQueue queue{ 16, 20ms };
    queue.Start([&](std::wstring_view t) { terminal.Output(t); });
    const auto begin = std::chrono::steady_clock::now();
    {
        const std::lock_guard console{ conhost.consoleLock };
        queue.Push(L"\x1b[c");
        CHECK(terminal.WaitFor(L"\x1b[c", 5s));
        for (int i = 0; i < 20; ++i)
        {
            queue.Push(L"0123456789abcdefghij");
        }
    }
    CHECK(std::chrono::steady_clock::now() - begin < 5s);
    CHECK(conhost.WaitAccepted(L"\x1b[?61;", 5s));
    CHECK(terminal.WaitFor(std::wstring(L"0123456789abcdefghij") + L"0123456789abcdefghij", 5s));
    queue.Stop();
}

// Bulk output arrives complete and in order across many producer calls.
static void BulkOrdering()
{
    InprocOutputQueue queue{ 4096, 1000ms };
    FakeTerminal terminal;
    std::atomic<size_t> deliveries{ 0 };
    queue.Start([&](std::wstring_view t) { ++deliveries; terminal.Output(t); });
    std::wstring expected;
    for (int i = 0; i < 20000; ++i)
    {
        auto line = std::to_wstring(i) + L"\r\n";
        expected += line;
        queue.Push(line);
    }
    queue.Push(L"<END>");
    CHECK(terminal.WaitFor(L"<END>", 10s));
    std::lock_guard guard{ terminal.lock };
    CHECK(terminal.received == expected + L"<END>");
    CHECK(deliveries.load() >= 1);
}

// After Stop() nothing is delivered and producers don't block (Close() contract).
static void StopIsFinal()
{
    InprocOutputQueue queue{ 1, 10s };
    std::atomic<int> calls{ 0 };
    queue.Start([&](std::wstring_view) { ++calls; });
    queue.Stop();
    const auto begin = std::chrono::steady_clock::now();
    queue.Push(L"late");
    queue.Push(L"later");
    CHECK(std::chrono::steady_clock::now() - begin < 1s);
    std::this_thread::sleep_for(50ms);
    CHECK(calls.load() == 0);
    queue.Start([&](std::wstring_view) { ++calls; });
    queue.Push(L"after restart");
    std::this_thread::sleep_for(50ms);
    CHECK(calls.load() == 0);
}

// Lazy coherence (v4): WaitIdle returns only once every push was delivered AND the delivery returned, and
// IsIdleAt detects any push or delivery after that point (the snapshot's epoch binding).
static void WaitIdleBindsToPushes()
{
    InprocOutputQueue queue{ 1 << 20, 50ms };
    std::mutex gate;
    std::unique_lock held{ gate };
    std::atomic<int> entered{ 0 };
    std::wstring received;
    queue.Push(L"a");
    queue.Start([&](std::wstring_view t) {
        ++entered;
        std::lock_guard g{ gate };
        received.append(t);
    });
    // The delivery is in flight (blocked): not idle, so WaitIdle times out.
    for (int i = 0; i < 500 && entered.load() == 0; ++i)
    {
        std::this_thread::sleep_for(1ms);
    }
    CHECK(entered.load() == 1);
    CHECK(!queue.WaitIdle(20ms).has_value());
    held.unlock();
    const auto first = queue.WaitIdle(5s);
    CHECK(first.has_value() && *first == 1);
    CHECK(received == L"a");
    CHECK(queue.IsIdleAt(1));
    queue.Push(L"b");
    CHECK(!queue.IsIdleAt(1));
    const auto second = queue.WaitIdle(5s);
    CHECK(second.has_value() && *second == 2);
    CHECK(!queue.IsIdleAt(1));
    CHECK(queue.IsIdleAt(2));
    queue.Stop();
    CHECK(!queue.IsIdleAt(2));
    CHECK(!queue.WaitIdle(10ms).has_value());
}

// Every situation where the queue can't vouch for the terminal's state yields nullopt rather than blocking.
static void WaitIdleFailsClosed()
{
    {
        InprocOutputQueue queue;
        CHECK(!queue.WaitIdle(10ms).has_value()); // not started
    }
    {
        InprocOutputQueue queue;
        std::atomic<bool> fromDelivery{ true };
        queue.Start([&](std::wstring_view) { fromDelivery = queue.WaitIdle(1s).has_value(); });
        queue.Push(L"x");
        CHECK(queue.WaitIdle(5s).has_value());
        CHECK(!fromDelivery.load()); // the delivery thread can't wait for itself
    }
    {
        InprocOutputQueue queue;
        queue.Start([&](std::wstring_view t) {
            if (t.find(L"throw") != std::wstring_view::npos)
            {
                throw 1;
            }
        });
        queue.Push(L"ok");
        CHECK(queue.WaitIdle(5s).has_value());
        queue.Push(L"throw");
        std::this_thread::sleep_for(50ms);
        CHECK(!queue.WaitIdle(1s).has_value()); // partially applied output: faulted for good
        queue.Push(L"ok");
        std::this_thread::sleep_for(50ms);
        CHECK(!queue.WaitIdle(1s).has_value());
    }
    {
        // Stop() wakes a waiter instead of leaving it for the full timeout.
        InprocOutputQueue queue;
        std::mutex gate;
        std::unique_lock held{ gate };
        queue.Start([&](std::wstring_view) { std::lock_guard g{ gate }; });
        queue.Push(L"x");
        std::optional<uint64_t> result{ 0 };
        const auto begin = std::chrono::steady_clock::now();
        std::thread waiter{ [&] { result = queue.WaitIdle(10s); } };
        std::this_thread::sleep_for(50ms);
        std::thread stopper{ [&] { queue.Stop(); } };
        std::this_thread::sleep_for(50ms);
        held.unlock();
        waiter.join();
        stopper.join();
        CHECK(!result.has_value());
        CHECK(std::chrono::steady_clock::now() - begin < 5s);
    }
}

// Buffers that grew past the high-water mark are released only after an idle period, not while output streams,
// and output after a release is still delivered.
static void IdleReleasesLargeBuffers()
{
    InprocOutputQueue queue{ 64, 50ms, 100ms };
    FakeTerminal terminal;
    queue.Start([&](std::wstring_view t) { terminal.Output(t); });
    const std::wstring big(256, L'x');
    for (int i = 0; i < 10; ++i)
    {
        queue.Push(big);
        std::this_thread::sleep_for(10ms);
    }
    CHECK(queue.WaitIdle(5s).has_value());
    CHECK(queue.IdleReleases() == 0);
    std::this_thread::sleep_for(500ms);
    CHECK(queue.IdleReleases() == 1);
    // Small buffers aren't released, so a quiet session doesn't keep waking up.
    queue.Push(L"small<END>");
    CHECK(terminal.WaitFor(L"small<END>", 5s));
    std::this_thread::sleep_for(300ms);
    CHECK(queue.IdleReleases() == 1);
    queue.Stop();
}

int main()
{
    OutputBeforeStartIsDelivered();
    Da1RoundTrip();
    BackpressureCannotDeadlock();
    BulkOrdering();
    StopIsFinal();
    WaitIdleBindsToPushes();
    WaitIdleFailsClosed();
    IdleReleasesLargeBuffers();
    std::printf("InprocOutputQueueTests: %s (%d failures)\n", g_failures ? "FAILED" : "all passed", g_failures);
    return g_failures ? 1 : 0;
}
