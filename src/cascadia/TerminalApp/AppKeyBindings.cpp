// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "AppKeyBindings.h"

#include "AppKeyBindings.g.cpp"

using namespace winrt::Microsoft::Terminal;
using namespace winrt::TerminalApp;
using namespace winrt::Microsoft::Terminal::Control;

namespace winrt::TerminalApp::implementation
{
    bool AppKeyBindings::TryKeyChord(const KeyChord& kc)
    {
        if (_keySequences)
        {
            using Outcome = ::Microsoft::Terminal::Settings::Model::KeySequenceMatcher::Outcome;
            const auto result = _keySequences->Process(_actionMap, kc, std::chrono::steady_clock::now());
            switch (result.outcome)
            {
            case Outcome::Matched:
                // The rest of the sequence was swallowed already. Swallow the last chord
                // too, even if the action didn't apply, instead of typing it into the shell.
                _dispatch.DoAction(result.command.ActionAndArgs());
                return true;
            case Outcome::Consumed:
                return true;
            case Outcome::PassThrough:
                return false;
            case Outcome::NotASequence:
                break;
            }
        }

        if (const auto cmd{ _actionMap.GetActionByKeyChord(kc) })
        {
            return _dispatch.DoAction(cmd.ActionAndArgs());
        }
        return false;
    }

    bool AppKeyBindings::IsKeyChordExplicitlyUnbound(const KeyChord& kc)
    {
        return _actionMap.IsKeyChordExplicitlyUnbound(kc);
    }

    void AppKeyBindings::SetDispatch(const winrt::TerminalApp::ShortcutActionDispatch& dispatch)
    {
        _dispatch = dispatch;
    }

    void AppKeyBindings::SetActionMap(const winrt::Microsoft::Terminal::Settings::Model::IActionMapView& actionMap)
    {
        _actionMap = actionMap;

        _keySequences.reset();
        if (_actionMap && _actionMap.HasKeySequences())
        {
            _keySequences.emplace();
        }
    }
}
