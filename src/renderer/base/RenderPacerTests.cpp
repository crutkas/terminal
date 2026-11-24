// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

// Standalone: cl /nologo /std:c++20 /EHsc /W4 /WX RenderPacerTests.cpp
#include "RenderPacer.hpp"

#include <atomic>
#include <cstdio>

using Microsoft::Console::Render::RenderPacer;
using namespace std::chrono_literals;

static int failures;
static int checks;

#define CHECK(expression)                                                   \
    do                                                                      \
    {                                                                       \
        ++checks;                                                           \
        if (!(expression))                                                  \
        {                                                                   \
            std::printf("FAIL line %d: %s\n", __LINE__, #expression);        \
            ++failures;                                                     \
        }                                                                   \
    } while (false)

static RenderPacer::TimePoint At(const std::chrono::milliseconds time)
{
    return RenderPacer::TimePoint{} + time;
}

int main()
{
    RenderPacer pacer;
    CHECK(pacer.Delay(At(1000ms)) == 0ns);
    pacer.Record(At(1000ms), At(1002ms));
    CHECK(pacer.Delay(At(1002ms)) == 14ms);
    CHECK(pacer.Delay(At(1015ms)) == 1ms);
    CHECK(pacer.Delay(At(1016ms)) == 0ns);

    pacer.Record(At(2000ms), At(2030ms));
    CHECK(pacer.Delay(At(2030ms)) == 45ms);
    CHECK(pacer.Delay(At(2074ms)) == 1ms);
    CHECK(pacer.Delay(At(2075ms)) == 0ns);

    pacer.Record(At(3000ms), At(3080ms));
    CHECK(pacer.Delay(At(3080ms)) == 20ms);
    CHECK(pacer.Delay(At(3100ms)) == 0ns);
    pacer.Record(At(4000ms), At(4400ms));
    CHECK(pacer.Delay(At(4400ms)) == 0ns);

    // The sample includes asynchronous completion, not just the 2 ms submission.
    pacer.Record(At(5000ms), At(5030ms));
    CHECK(pacer.Delay(At(5030ms)) == 45ms);
    CHECK(pacer.Delay(At(5500ms)) == 0ns);
    CHECK(pacer.Delay(At(5501ms)) == 0ns);
    pacer.Record(At(5500ms), At(5502ms));
    CHECK(pacer.Delay(At(5502ms)) == 14ms);

    pacer.Record(At(6000ms), At(6030ms));
    pacer.Reset();
    CHECK(pacer.Delay(At(6030ms)) == 0ns);
    pacer.Record(At(7000ms), At(6999ms));
    CHECK(pacer.Delay(At(7000ms)) == 16ms);
    pacer.Record(At(7000ms), At(7002ms));
    CHECK(pacer.Delay(At(6999ms)) == 0ns);
    CHECK(pacer.Delay(At(7000ms)) == 0ns);

    // Match Renderer: notifications stay coalesced until PaintFrame acquires
    // the console lock. Requests while pacing must not push the deadline out.
    std::atomic<bool> redraw{ false };
    auto wakes = 0;
    const auto notify = [&]() {
        if (!redraw.exchange(true, std::memory_order_relaxed))
        {
            ++wakes;
        }
    };
    pacer.Record(At(8000ms), At(8030ms));
    for (auto ms = 30; ms < 75; ++ms)
    {
        notify();
        CHECK(pacer.Delay(At(8000ms + std::chrono::milliseconds{ ms })) == std::chrono::milliseconds{ 75 - ms });
    }
    CHECK(wakes == 1);
    CHECK(pacer.Delay(At(8075ms)) == 0ns);
    redraw.store(false, std::memory_order_relaxed);
    notify();
    CHECK(wakes == 2);

    // Sweep costs and elapsed times, including both clamp boundaries.
    for (auto cost = 0; cost <= 150; ++cost)
    {
        for (auto elapsed = cost; elapsed <= 200; ++elapsed)
        {
            pacer.Record(At(10000ms), At(10000ms + std::chrono::milliseconds{ cost }));
            const auto delay = pacer.Delay(At(10000ms + std::chrono::milliseconds{ elapsed }));
            // Use nanoseconds so that odd millisecond costs retain the half millisecond.
            const auto interval = std::clamp(std::chrono::nanoseconds{ std::chrono::milliseconds{ cost } } * 5 / 2, 16000000ns, 100000000ns);
            CHECK(delay == std::max(0ns, interval - std::chrono::milliseconds{ elapsed }));
            CHECK(delay <= 100ms);
        }
    }

    std::printf("RenderPacer: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
