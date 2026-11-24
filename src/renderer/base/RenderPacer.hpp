// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <algorithm>
#include <chrono>
#include <optional>

namespace Microsoft::Console::Render
{
    // All timestamps are supplied by the caller, including in deterministic tests.
    // Requests must not update the deadline: one pending frame covers an entire burst.
    class RenderPacer
    {
    public:
        using Clock = std::chrono::steady_clock;
        using TimePoint = Clock::time_point;
        using Duration = std::chrono::nanoseconds;

        void Reset() noexcept
        {
            _lastStart.reset();
            _cost = Duration::zero();
        }

        void Record(const TimePoint start, const TimePoint ready) noexcept
        {
            _lastStart = start;
            _cost = std::clamp(std::chrono::duration_cast<Duration>(ready - start), Duration::zero(), _maximum);
        }

        [[nodiscard]] Duration Delay(const TimePoint now) noexcept
        {
            if (!_lastStart)
            {
                return Duration::zero();
            }

            const auto elapsed = std::chrono::duration_cast<Duration>(now - *_lastStart);
            const auto interval = std::clamp(_cost * 5 / 2, _minimum, _maximum);
            if (elapsed < Duration::zero() || elapsed >= interval)
            {
                Reset();
                return Duration::zero();
            }
            return interval - elapsed;
        }

    private:
        static constexpr Duration _minimum = std::chrono::milliseconds{ 16 };
        static constexpr Duration _maximum = std::chrono::milliseconds{ 100 };
        std::optional<TimePoint> _lastStart;
        Duration _cost{};
    };
}
