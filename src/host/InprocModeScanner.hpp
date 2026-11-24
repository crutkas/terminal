// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

// In-process direct-write prototype (GH#14000), tier 1: direct-written output bypasses conhost's
// StateMachine, so conhost's input-side state (DECCKM, keypad, mouse, focus, win32-input-mode,
// bracketed paste, alt-buffer) would go stale and VT-input clients (vim, less) get the wrong key
// encodings. This scanner only looks for the handful of sequences that change that state:
//   ESC [ ? Pm h / ESC [ ? Pm l, ESC = (DECKPAM), ESC > (DECKPNM), ESC c (RIS).
// Everything else is skipped with a single search for ESC, so bulk text costs ~one memchr.
// It keeps its state across calls, because a sequence may be split over two writes.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <string_view>

class InprocModeScanner
{
public:
    enum class Event : uint8_t
    {
        PrivateMode, // mode = DEC private mode number, enable = h/l
        KeypadApplication, // ESC =
        KeypadNumeric, // ESC >
        HardReset, // ESC c
    };

    // onEvent(Event event, unsigned mode, bool enable, size_t end) where `end` is the offset into
    // `text` just past the sequence's final character.
    template<typename F>
    void Scan(const std::wstring_view text, F&& onEvent)
    {
        const auto data = text.data();
        const auto size = text.size();
        size_t i = 0;

        while (i < size)
        {
            if (_state == State::Ground)
            {
                const auto esc = std::wmemchr(data + i, L'\x1b', size - i);
                if (!esc)
                {
                    return;
                }
                i = static_cast<size_t>(esc - data) + 1;
                _state = State::Escape;
                continue;
            }

            const auto ch = data[i++];

            if (ch == L'\x1b')
            {
                _state = State::Escape;
                continue;
            }
            if (ch == L'\x18' || ch == L'\x1a') // CAN / SUB abort any sequence
            {
                _state = State::Ground;
                continue;
            }

            switch (_state)
            {
            case State::Escape:
                switch (ch)
                {
                case L'[':
                    _state = State::CsiEntry;
                    break;
                case L'=':
                    _state = State::Ground;
                    onEvent(Event::KeypadApplication, 0u, true, i);
                    break;
                case L'>':
                    _state = State::Ground;
                    onEvent(Event::KeypadNumeric, 0u, false, i);
                    break;
                case L'c':
                    _state = State::Ground;
                    onEvent(Event::HardReset, 0u, false, i);
                    break;
                default:
                    _state = State::Ground;
                    break;
                }
                break;
            case State::CsiEntry:
                if (ch == L'?')
                {
                    _state = State::CsiPrivate;
                    _count = 0;
                    _value = 0;
                    _hasValue = false;
                }
                else if (ch >= L' ')
                {
                    // Not a DEC private sequence; nothing in it can contain ESC, so just resume searching.
                    _state = State::Ground;
                }
                break;
            case State::CsiPrivate:
                if (ch >= L'0' && ch <= L'9')
                {
                    _value = _value * 10 + (ch - L'0');
                    if (_value > 65535)
                    {
                        _value = 65535;
                    }
                    _hasValue = true;
                }
                else if (ch == L';')
                {
                    _push();
                }
                else if (ch == L'h' || ch == L'l')
                {
                    _push();
                    _state = State::Ground;
                    const auto count = _count < MaxParams ? _count : MaxParams;
                    for (size_t p = 0; p < count; ++p)
                    {
                        onEvent(Event::PrivateMode, _params[p], ch == L'h', i);
                    }
                }
                else if (ch < L' ')
                {
                    // C0 controls inside a sequence are executed by the parser but don't abort it.
                }
                else
                {
                    // Intermediates, sub-parameters (':') or another final byte: not a mode change we track.
                    _state = State::Ground;
                }
                break;
            default:
                _state = State::Ground;
                break;
            }
        }
    }

    // In ground, scanning text without ESC changes nothing and reports nothing.
    bool IsGround() const noexcept
    {
        return _state == State::Ground;
    }

private:
    enum class State : uint8_t
    {
        Ground,
        Escape,
        CsiEntry,
        CsiPrivate,
    };

    static constexpr size_t MaxParams = 16;

    void _push() noexcept
    {
        if (_count < MaxParams)
        {
            // An empty parameter defaults to 0, which no tracked mode uses.
            _params[_count] = _hasValue ? _value : 0;
        }
        ++_count;
        _value = 0;
        _hasValue = false;
    }

    State _state = State::Ground;
    bool _hasValue = false;
    size_t _count = 0;
    unsigned _value = 0;
    unsigned _params[MaxParams]{};
};
