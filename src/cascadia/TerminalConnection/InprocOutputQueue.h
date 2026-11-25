// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

// Direct-write prototype (GH#14000): hands output from conhost's threads to the terminal.
//
// The producer side runs on conhost's threads WITH the console lock held, so it must never call into
// the terminal directly: TerminalPage prestarts the connection before ControlCore subscribes to
// TerminalOutput (output raised then is lost), and the terminal's replies (DA1, DSR, ...) are written
// back synchronously from the output handler, which needs conhost's input thread, which needs the
// console lock. So producers only append here, and a single consumer thread delivers in order.
//
// Output produced before Start() is buffered (like a pipe would) and delivered once started.
// Producers get backpressure (like a full pipe) but only for a bounded time, so they can't deadlock.
#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

class InprocOutputQueue
{
public:
    using Deliver = std::function<void(std::wstring_view)>;

    explicit InprocOutputQueue(size_t highWater = 512 * 1024, std::chrono::milliseconds maxProducerWait = std::chrono::milliseconds{ 50 }, std::chrono::milliseconds idleRelease = std::chrono::milliseconds{ 1000 }) :
        _highWater{ highWater },
        _maxProducerWait{ maxProducerWait },
        _idleRelease{ idleRelease }
    {
    }

    ~InprocOutputQueue()
    {
        Stop();
    }

    InprocOutputQueue(const InprocOutputQueue&) = delete;
    InprocOutputQueue& operator=(const InprocOutputQueue&) = delete;

    // Producer (conhost thread, console lock held).
    void Push(std::wstring_view text)
    {
        if (text.empty())
        {
            return;
        }
        std::unique_lock guard{ _lock };
        if (_stopped)
        {
            return;
        }
        if (_running && _pending.size() >= _highWater)
        {
            _drained.wait_for(guard, _maxProducerWait, [&] { return _stopped || _pending.size() < _highWater; });
            if (_stopped)
            {
                return;
            }
        }
        _pending.append(text);
        _pushed++;
        _ready.notify_one();
    }

    // Lazy coherence (v4): waits until everything pushed so far was delivered and the delivery returned, and
    // returns that push count. The caller binds a terminal snapshot to it by checking IsIdleAt() afterwards: if
    // nothing was pushed or delivered in between, the snapshot reflects exactly these pushes. nullopt on timeout,
    // when stopped, not started, after a failed delivery, or when called from the delivery thread (would deadlock).
    std::optional<uint64_t> WaitIdle(std::chrono::milliseconds timeout)
    {
        std::unique_lock guard{ _lock };
        if (!_running || _stopped || _faulted || _thread.get_id() == std::this_thread::get_id())
        {
            return std::nullopt;
        }
        if (!_idle.wait_for(guard, timeout, [&] { return _stopped || _faulted || (_delivered == _pushed && !_delivering); }))
        {
            return std::nullopt;
        }
        if (_stopped || _faulted)
        {
            return std::nullopt;
        }
        return _pushed;
    }

    bool IsIdleAt(const uint64_t pushes)
    {
        std::lock_guard guard{ _lock };
        return !_stopped && !_faulted && !_delivering && _pushed == pushes && _delivered == pushes;
    }

    // How often idle delivery released swap buffers grown past the high-water mark.
    uint64_t IdleReleases()
    {
        std::lock_guard guard{ _lock };
        return _idleReleases;
    }

    // Starts delivering (including anything buffered so far) on a dedicated thread.
    void Start(Deliver deliver)
    {
        std::lock_guard guard{ _lock };
        if (_running || _stopped)
        {
            return;
        }
        _running = true;
        _thread = std::thread{ [this, deliver = std::move(deliver)] { _run(deliver); } };
    }

    // Drops undelivered output, waits for an in-flight delivery to return and joins the thread.
    // After this returns, Deliver is never called again and Push() is a no-op.
    void Stop()
    {
        {
            std::lock_guard guard{ _lock };
            _stopped = true;
            _pending.clear();
        }
        _ready.notify_all();
        _drained.notify_all();
        _idle.notify_all();
        if (_thread.joinable() && _thread.get_id() != std::this_thread::get_id())
        {
            _thread.join();
        }
        else if (_thread.joinable())
        {
            _thread.detach();
        }
    }

private:
    void _run(const Deliver& deliver)
    {
        std::wstring chunk;
        for (;;)
        {
            uint64_t covered = 0;
            {
                std::unique_lock guard{ _lock };
                const auto wake = [&] { return _stopped || !_pending.empty(); };
                // Swap buffers that grew past the high-water mark during a burst are given back once idle.
                if ((chunk.capacity() > _highWater || _pending.capacity() > _highWater) &&
                    !_ready.wait_for(guard, _idleRelease, wake))
                {
                    if (chunk.capacity() > _highWater)
                    {
                        chunk = std::wstring{};
                    }
                    if (_pending.capacity() > _highWater)
                    {
                        _pending = std::wstring{};
                    }
                    _idleReleases++;
                }
                _ready.wait(guard, wake);
                if (_stopped)
                {
                    return;
                }
                chunk.clear();
                chunk.swap(_pending);
                covered = _pushed;
                _delivering = true;
            }
            _drained.notify_all();
            auto ok = true;
            try
            {
                deliver(chunk);
            }
            catch (...)
            {
                ok = false;
            }
            {
                std::lock_guard guard{ _lock };
                _delivering = false;
                _delivered = covered;
                // The terminal may have applied only part of the chunk: never vouch for its state again.
                _faulted = _faulted || !ok;
            }
            _idle.notify_all();
        }
    }

    std::mutex _lock;
    std::condition_variable _ready;
    std::condition_variable _drained;
    std::condition_variable _idle;
    uint64_t _pushed = 0;
    uint64_t _delivered = 0;
    bool _delivering = false;
    bool _faulted = false;
    uint64_t _idleReleases = 0;
    std::wstring _pending;
    std::thread _thread;
    size_t _highWater;
    std::chrono::milliseconds _maxProducerWait;
    std::chrono::milliseconds _idleRelease;
    bool _running = false;
    bool _stopped = false;
};
