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
#include <string>
#include <string_view>
#include <thread>

class InprocOutputQueue
{
public:
    using Deliver = std::function<void(std::wstring_view)>;

    explicit InprocOutputQueue(size_t highWater = 512 * 1024, std::chrono::milliseconds maxProducerWait = std::chrono::milliseconds{ 50 }) :
        _highWater{ highWater },
        _maxProducerWait{ maxProducerWait }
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
        _ready.notify_one();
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
            {
                std::unique_lock guard{ _lock };
                _ready.wait(guard, [&] { return _stopped || !_pending.empty(); });
                if (_stopped)
                {
                    return;
                }
                chunk.clear();
                chunk.swap(_pending);
            }
            _drained.notify_all();
            try
            {
                deliver(chunk);
            }
            catch (...)
            {
            }
        }
    }

    std::mutex _lock;
    std::condition_variable _ready;
    std::condition_variable _drained;
    std::wstring _pending;
    std::thread _thread;
    size_t _highWater;
    std::chrono::milliseconds _maxProducerWait;
    bool _running = false;
    bool _stopped = false;
};
