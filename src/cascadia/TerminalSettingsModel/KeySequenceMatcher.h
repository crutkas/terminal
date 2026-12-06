/*++
Copyright (c) Microsoft Corporation
Licensed under the MIT license.

Module Name:
- KeySequenceMatcher.h

Abstract:
- Tracks a partially typed key sequence (the "ctrl+b" of "ctrl+b %") between keydowns.
- Header-only, so that TerminalApp's AppKeyBindings can use it at runtime and the
  settings model unit tests can exercise it without a TerminalPage.

--*/

#pragma once

#include <chrono>
#include <vector>

namespace Microsoft::Terminal::Settings::Model
{
    // Modifier keys get pressed on their own while typing the next chord of a
    // sequence (the shift of "shift+5"), so they can't be part of a sequence.
    constexpr bool IsModifierVkey(const int32_t vkey) noexcept
    {
        switch (vkey)
        {
        case VK_SHIFT:
        case VK_LSHIFT:
        case VK_RSHIFT:
        case VK_CONTROL:
        case VK_LCONTROL:
        case VK_RCONTROL:
        case VK_MENU:
        case VK_LMENU:
        case VK_RMENU:
        case VK_LWIN:
        case VK_RWIN:
            return true;
        default:
            return false;
        }
    }

    class KeySequenceMatcher
    {
    public:
        using Clock = std::chrono::steady_clock;

        // If the next chord of a sequence doesn't arrive in time, the sequence is
        // forgotten and that chord is handled like any other key.
        static constexpr std::chrono::milliseconds Timeout{ 2000 };

        enum class Outcome
        {
            // The chord isn't part of a sequence. Handle it as a single key chord.
            NotASequence,
            // The chord started, continued or cancelled a sequence. Swallow it.
            Consumed,
            // The chord completed a sequence. Run Result::command and swallow the chord.
            Matched,
            // Send the chord to the terminal as-is: a modifier key while a sequence
            // is pending, or the prefix pressed twice (like tmux's "ctrl+b ctrl+b").
            PassThrough,
        };

        struct Result
        {
            Outcome outcome{ Outcome::NotASequence };
            winrt::Microsoft::Terminal::Settings::Model::Command command{ nullptr };
        };

        bool IsPending() const noexcept
        {
            return !_pending.empty();
        }

        // A chord that is the start of a key sequence always waits for the next chord,
        // even if the same chord is also bound on its own. The longer binding wins.
        Result Process(const winrt::Microsoft::Terminal::Settings::Model::IActionMapView& actionMap,
                       const winrt::Microsoft::Terminal::Control::KeyChord& chord,
                       const Clock::time_point now)
        {
            if (!_pending.empty() && now - _lastChordTime > Timeout)
            {
                _pending.clear();
            }

            if (_pending.empty())
            {
                const winrt::array_view<const winrt::Microsoft::Terminal::Control::KeyChord> keys{ &chord, &chord + 1 };
                if (!actionMap.IsKeySequencePrefix(keys))
                {
                    return {};
                }
                _pending.push_back(chord);
                _lastChordTime = now;
                return { Outcome::Consumed };
            }

            if (IsModifierVkey(chord.Vkey()))
            {
                return { Outcome::PassThrough };
            }

            _pending.push_back(chord);
            if (actionMap.IsKeySequencePrefix(_pending))
            {
                _lastChordTime = now;
                return { Outcome::Consumed };
            }

            auto command = actionMap.GetActionByKeySequence(_pending);
            const auto repeatedPrefix = _pending.size() == 2 && _pending.front().Equals(chord);
            _pending.clear();

            if (command)
            {
                return { Outcome::Matched, std::move(command) };
            }
            // Anything else (including Esc) cancels the sequence and is swallowed, like in tmux.
            return { repeatedPrefix ? Outcome::PassThrough : Outcome::Consumed };
        }

    private:
        std::vector<winrt::Microsoft::Terminal::Control::KeyChord> _pending;
        Clock::time_point _lastChordTime{};
    };
}
