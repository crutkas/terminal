// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"

#include "../TerminalSettingsModel/ColorScheme.h"
#include "../TerminalSettingsModel/CascadiaSettings.h"
#include "../TerminalSettingsModel/ActionMap.h"
#include "../TerminalSettingsModel/KeyChordSerialization.h"
#include "../TerminalSettingsModel/KeySequenceMatcher.h"
#include "JsonTestClass.h"
#include "TestUtils.h"

using namespace Microsoft::Console;
using namespace winrt::Microsoft::Terminal::Settings::Model;
using namespace winrt::Microsoft::Terminal::Control;
using namespace WEX::Logging;
using namespace WEX::TestExecution;
using namespace WEX::Common;
using namespace std::chrono_literals;
using VirtualKeyModifiers = winrt::Windows::System::VirtualKeyModifiers;
using KeySequenceMatcher = ::Microsoft::Terminal::Settings::Model::KeySequenceMatcher;
using KeySequenceOutcome = KeySequenceMatcher::Outcome;
using KeySequence = std::vector<KeyChord>;

namespace SettingsModelUnitTests
{
    class KeyBindingsTests : public JsonTestClass
    {
        TEST_CLASS(KeyBindingsTests);

        TEST_METHOD(KeyChords);
        TEST_METHOD(ManyKeysSameAction);
        TEST_METHOD(LayerKeybindings);
        TEST_METHOD(HashDeduplication);
        TEST_METHOD(HashContentArgs);
        TEST_METHOD(UnbindKeybindings);
        TEST_METHOD(LayerScancodeKeybindings);
        TEST_METHOD(TestExplicitUnbind);
        TEST_METHOD(TestArbitraryArgs);
        TEST_METHOD(TestSplitPaneArgs);
        TEST_METHOD(TestStringOverload);
        TEST_METHOD(TestSetTabColorArgs);
        TEST_METHOD(TestScrollArgs);
        TEST_METHOD(TestToggleCommandPaletteArgs);
        TEST_METHOD(TestMoveTabArgs);
        TEST_METHOD(TestGetKeyBindingForAction);
        TEST_METHOD(KeybindingsWithoutVkey);

        TEST_METHOD(KeySequenceSerialization);
        TEST_METHOD(KeySequenceLayering);
        TEST_METHOD(KeySequenceDispatch);
        TEST_METHOD(KeySequenceConflicts);
        TEST_METHOD(SingleChordsUnchangedWithoutKeySequences);
        TEST_METHOD(KeySequencesForAction);
    };

    void KeyBindingsTests::KeyChords()
    {
        struct testCase
        {
            VirtualKeyModifiers modifiers;
            int32_t vkey;
            int32_t scanCode;
            std::wstring_view expected;
        };

        static constexpr std::array testCases{
            testCase{
                VirtualKeyModifiers::None,
                'A',
                0,
                L"a",
            },
            testCase{
                VirtualKeyModifiers::Control,
                'A',
                0,
                L"ctrl+a",
            },
            testCase{
                VirtualKeyModifiers::Control | VirtualKeyModifiers::Shift,
                VK_OEM_PLUS,
                0,
                L"ctrl+shift+plus",
            },
            testCase{
                VirtualKeyModifiers::Control | VirtualKeyModifiers::Menu | VirtualKeyModifiers::Shift | VirtualKeyModifiers::Windows,
                255,
                0,
                L"win+ctrl+alt+shift+vk(255)",
            },
            testCase{
                VirtualKeyModifiers::Control | VirtualKeyModifiers::Menu | VirtualKeyModifiers::Shift | VirtualKeyModifiers::Windows,
                0,
                123,
                L"win+ctrl+alt+shift+sc(123)",
            },
        };

        for (const auto& tc : testCases)
        {
            Log::Comment(NoThrowString().Format(L"Testing case:\"%s\"", tc.expected.data()));

            const auto actualString = KeyChordSerialization::ToString({ tc.modifiers, tc.vkey, tc.scanCode });
            VERIFY_ARE_EQUAL(tc.expected, actualString);

            auto expectedVkey = tc.vkey;
            if (!expectedVkey)
            {
                expectedVkey = MapVirtualKeyW(tc.scanCode, MAPVK_VSC_TO_VK_EX);
            }

            const auto actualKeyChord = KeyChordSerialization::FromString(actualString);
            VERIFY_ARE_EQUAL(tc.modifiers, actualKeyChord.Modifiers());
            VERIFY_ARE_EQUAL(expectedVkey, actualKeyChord.Vkey());
            VERIFY_ARE_EQUAL(tc.scanCode, actualKeyChord.ScanCode());
        }
    }

    void KeyBindingsTests::ManyKeysSameAction()
    {
        const std::string bindings0String{ R"([ { "command": "copy", "keys": ["ctrl+c"] } ])" };
        const std::string bindings1String{ R"([ { "command": "copy", "keys": ["enter"] } ])" };
        const std::string bindings2String{ R"([
            { "command": "paste", "keys": ["ctrl+v"] },
            { "command": "paste", "keys": ["ctrl+shift+v"] }
        ])" };

        const auto bindings0Json = VerifyParseSucceeded(bindings0String);
        const auto bindings1Json = VerifyParseSucceeded(bindings1String);
        const auto bindings2Json = VerifyParseSucceeded(bindings2String);

        auto actionMap = winrt::make_self<implementation::ActionMap>();
        VERIFY_ARE_EQUAL(0u, actionMap->_KeyMap.size());

        actionMap->LayerJson(bindings0Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());

        actionMap->LayerJson(bindings1Json, OriginTag::None);
        VERIFY_ARE_EQUAL(2u, actionMap->_KeyMap.size());

        actionMap->LayerJson(bindings2Json, OriginTag::None);
        VERIFY_ARE_EQUAL(4u, actionMap->_KeyMap.size());
    }

    void KeyBindingsTests::LayerKeybindings()
    {
        const std::string bindings0String{ R"([ { "command": "copy", "keys": ["ctrl+c"] } ])" };
        const std::string bindings1String{ R"([ { "command": "paste", "keys": ["ctrl+c"] } ])" };
        const std::string bindings2String{ R"([ { "command": "copy", "keys": ["enter"] } ])" };

        const auto bindings0Json = VerifyParseSucceeded(bindings0String);
        const auto bindings1Json = VerifyParseSucceeded(bindings1String);
        const auto bindings2Json = VerifyParseSucceeded(bindings2String);

        auto actionMap = winrt::make_self<implementation::ActionMap>();
        VERIFY_ARE_EQUAL(0u, actionMap->_KeyMap.size());

        actionMap->LayerJson(bindings0Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());

        actionMap->LayerJson(bindings1Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());

        actionMap->LayerJson(bindings2Json, OriginTag::None);
        VERIFY_ARE_EQUAL(2u, actionMap->_KeyMap.size());
    }

    void KeyBindingsTests::HashDeduplication()
    {
        const auto actionMap = winrt::make_self<implementation::ActionMap>();
        actionMap->LayerJson(VerifyParseSucceeded(R"([ { "command": "splitPane", "keys": ["ctrl+c"] } ])"), OriginTag::User);
        actionMap->LayerJson(VerifyParseSucceeded(R"([ { "command": "splitPane", "keys": ["ctrl+c"] } ])"), OriginTag::User);
        VERIFY_ARE_EQUAL(1u, actionMap->_ActionMap.size());
    }

    void KeyBindingsTests::HashContentArgs()
    {
        Log::Comment(L"These are two actions with different content args. They should have different generated IDs for their terminal args.");
        const auto actionMap = winrt::make_self<implementation::ActionMap>();
        actionMap->LayerJson(VerifyParseSucceeded(R"([ { "command": { "action": "newTab",            } , "keys": ["ctrl+c"]       } ])"), OriginTag::User);
        actionMap->LayerJson(VerifyParseSucceeded(R"([ { "command": { "action": "newTab", "index": 0 } , "keys": ["ctrl+shift+c"] } ])"), OriginTag::User);
        VERIFY_ARE_EQUAL(2u, actionMap->_ActionMap.size());

        KeyChord ctrlC{ VirtualKeyModifiers::Control, static_cast<int32_t>('C'), 0 };
        KeyChord ctrlShiftC{ VirtualKeyModifiers::Control | VirtualKeyModifiers::Shift, static_cast<int32_t>('C'), 0 };

        auto hashFromKey = [&](auto& kc) {
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::NewTab, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().template as<NewTabArgs>();
            VERIFY_IS_NOT_NULL(realArgs.ContentArgs());
            const auto terminalArgs{ realArgs.ContentArgs().template try_as<NewTerminalArgs>() };
            return terminalArgs.Hash();
        };

        const auto hashOne = hashFromKey(ctrlC);
        const auto hashTwo = hashFromKey(ctrlShiftC);

        VERIFY_ARE_NOT_EQUAL(hashOne, hashTwo);
    }

    void KeyBindingsTests::UnbindKeybindings()
    {
        const std::string bindings0String{ R"([ { "command": "copy", "keys": ["ctrl+c"] } ])" };
        const std::string bindings1String{ R"([ { "command": "paste", "keys": ["ctrl+c"] } ])" };
        const std::string bindings2String{ R"([ { "command": "unbound", "keys": ["ctrl+c"] } ])" };
        const std::string bindings3String{ R"([ { "command": null, "keys": ["ctrl+c"] } ])" };
        const std::string bindings4String{ R"([ { "command": "garbage", "keys": ["ctrl+c"] } ])" };
        const std::string bindings5String{ R"([ { "command": 5, "keys": ["ctrl+c"] } ])" };

        const auto bindings0Json = VerifyParseSucceeded(bindings0String);
        const auto bindings1Json = VerifyParseSucceeded(bindings1String);
        const auto bindings2Json = VerifyParseSucceeded(bindings2String);
        const auto bindings3Json = VerifyParseSucceeded(bindings3String);
        const auto bindings4Json = VerifyParseSucceeded(bindings4String);
        const auto bindings5Json = VerifyParseSucceeded(bindings5String);

        auto actionMap = winrt::make_self<implementation::ActionMap>();
        VERIFY_ARE_EQUAL(0u, actionMap->_KeyMap.size());

        actionMap->LayerJson(bindings0Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());

        actionMap->LayerJson(bindings1Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());

        Log::Comment(NoThrowString().Format(
            L"Try unbinding a key using `\"unbound\"` to unbind the key"));
        actionMap->LayerJson(bindings2Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());
        VERIFY_IS_NULL(actionMap->GetActionByKeyChord({ VirtualKeyModifiers::Control, static_cast<int32_t>('C'), 0 }));

        Log::Comment(NoThrowString().Format(
            L"Try unbinding a key using `null` to unbind the key"));
        // First add back a good binding
        actionMap->LayerJson(bindings0Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());
        // Then try layering in the bad setting
        actionMap->LayerJson(bindings3Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());
        VERIFY_IS_NULL(actionMap->GetActionByKeyChord({ VirtualKeyModifiers::Control, static_cast<int32_t>('C'), 0 }));

        Log::Comment(NoThrowString().Format(
            L"Try unbinding a key using an unrecognized command to unbind the key"));
        // First add back a good binding
        actionMap->LayerJson(bindings0Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());
        // Then try layering in the bad setting
        actionMap->LayerJson(bindings4Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());
        VERIFY_IS_NULL(actionMap->GetActionByKeyChord({ VirtualKeyModifiers::Control, static_cast<int32_t>('C'), 0 }));

        Log::Comment(NoThrowString().Format(
            L"Try unbinding a key using a straight up invalid value to unbind the key"));
        // First add back a good binding
        actionMap->LayerJson(bindings0Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());
        // Then try layering in the bad setting
        actionMap->LayerJson(bindings5Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());
        VERIFY_IS_NULL(actionMap->GetActionByKeyChord({ VirtualKeyModifiers::Control, static_cast<int32_t>('C'), 0 }));

        Log::Comment(NoThrowString().Format(
            L"Try unbinding a key that wasn't bound at all"));
        actionMap->LayerJson(bindings2Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());
        VERIFY_IS_NULL(actionMap->GetActionByKeyChord({ VirtualKeyModifiers::Control, static_cast<int32_t>('C'), 0 }));
    }

    void KeyBindingsTests::TestExplicitUnbind()
    {
        const std::string bindings0String{ R"([ { "command": "copy", "keys": ["ctrl+c"] } ])" };
        const std::string bindings1String{ R"([ { "command": "unbound", "keys": ["ctrl+c"] } ])" };
        const std::string bindings2String{ R"([ { "command": "copy", "keys": ["ctrl+c"] } ])" };

        const auto bindings0Json = VerifyParseSucceeded(bindings0String);
        const auto bindings1Json = VerifyParseSucceeded(bindings1String);
        const auto bindings2Json = VerifyParseSucceeded(bindings2String);

        const KeyChord keyChord{ VirtualKeyModifiers::Control, static_cast<int32_t>('C'), 0 };

        auto actionMap = winrt::make_self<implementation::ActionMap>();
        VERIFY_IS_FALSE(actionMap->IsKeyChordExplicitlyUnbound(keyChord));

        actionMap->LayerJson(bindings0Json, OriginTag::User);
        VERIFY_IS_FALSE(actionMap->IsKeyChordExplicitlyUnbound(keyChord));

        actionMap->LayerJson(bindings1Json, OriginTag::User);
        VERIFY_IS_TRUE(actionMap->IsKeyChordExplicitlyUnbound(keyChord));

        actionMap->LayerJson(bindings2Json, OriginTag::User);
        VERIFY_IS_FALSE(actionMap->IsKeyChordExplicitlyUnbound(keyChord));
    }

    void KeyBindingsTests::TestArbitraryArgs()
    {
        const std::string bindings0String{ R"([
            { "command": "copy", "id": "Test.CopyNoArgs", "keys": ["ctrl+c"] },
            { "command": { "action": "copy", "singleLine": false }, "id": "Test.CopyMultiline", "keys": ["ctrl+shift+c"] },
            { "command": { "action": "copy", "singleLine": true }, "id": "Test.CopySingleline", "keys": ["alt+shift+c"] },

            { "command": "newTab", "id": "Test.NewTabNoArgs", "keys": ["ctrl+t"] },
            { "command": { "action": "newTab", "index": 0 }, "id": "Test.NewTab0", "keys": ["ctrl+shift+t"] },
            { "command": { "action": "newTab", "index": 11 }, "id": "Test.NewTab11", "keys": ["ctrl+shift+y"] },

            { "command": { "action": "copy", "madeUpBool": true }, "id": "Test.CopyFakeArgs", "keys": ["ctrl+b"] },
            { "command": { "action": "copy" }, "id": "Test.CopyNullArgs", "keys": ["ctrl+shift+b"] },

            { "command": { "action": "adjustFontSize", "delta": 1 }, "id": "Test.EnlargeFont", "keys": ["ctrl+f"] },
            { "command": { "action": "adjustFontSize", "delta": -1 }, "id": "Test.ReduceFont", "keys": ["ctrl+g"] }

        ])" };

        const auto bindings0Json = VerifyParseSucceeded(bindings0String);

        auto actionMap = winrt::make_self<implementation::ActionMap>();
        VERIFY_ARE_EQUAL(0u, actionMap->_KeyMap.size());
        actionMap->LayerJson(bindings0Json, OriginTag::None);
        VERIFY_ARE_EQUAL(10u, actionMap->_KeyMap.size());

        {
            Log::Comment(NoThrowString().Format(
                L"Verify that `copy` without args parses as Copy(SingleLine=false)"));
            KeyChord kc{ true, false, false, false, static_cast<int32_t>('C'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            const auto& realArgs = actionAndArgs.Args().as<CopyTextArgs>();
            // Verify the args have the expected value
            VERIFY_IS_FALSE(realArgs.SingleLine());
        }

        {
            Log::Comment(NoThrowString().Format(
                L"Verify that `copy` with args parses them correctly"));
            KeyChord kc{ true, false, true, false, static_cast<int32_t>('C'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            const auto& realArgs = actionAndArgs.Args().as<CopyTextArgs>();
            // Verify the args have the expected value
            VERIFY_IS_FALSE(realArgs.SingleLine());
        }

        {
            Log::Comment(NoThrowString().Format(
                L"Verify that `copy` with args parses them correctly"));
            KeyChord kc{ false, true, true, false, static_cast<int32_t>('C'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            const auto& realArgs = actionAndArgs.Args().as<CopyTextArgs>();
            // Verify the args have the expected value
            VERIFY_IS_TRUE(realArgs.SingleLine());
        }

        {
            Log::Comment(NoThrowString().Format(
                L"Verify that `newTab` without args parses as NewTab(Index=null)"));
            KeyChord kc{ true, false, false, false, static_cast<int32_t>('T'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::NewTab, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<NewTabArgs>();
            // Verify the args have the expected value
            VERIFY_IS_NOT_NULL(realArgs.ContentArgs());
            const auto terminalArgs{ realArgs.ContentArgs().try_as<NewTerminalArgs>() };
            VERIFY_IS_NOT_NULL(terminalArgs);
            VERIFY_IS_NULL(terminalArgs.ProfileIndex());
        }
        {
            Log::Comment(NoThrowString().Format(
                L"Verify that `newTab` parses args correctly"));
            KeyChord kc{ true, false, true, false, static_cast<int32_t>('T'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::NewTab, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<NewTabArgs>();
            // Verify the args have the expected value
            VERIFY_IS_NOT_NULL(realArgs.ContentArgs());
            const auto terminalArgs{ realArgs.ContentArgs().try_as<NewTerminalArgs>() };
            VERIFY_IS_NOT_NULL(terminalArgs);
            VERIFY_IS_NOT_NULL(terminalArgs.ProfileIndex());
            VERIFY_ARE_EQUAL(0, terminalArgs.ProfileIndex().Value());
        }
        {
            Log::Comment(NoThrowString().Format(
                L"Verify that `newTab` with an index greater than the legacy "
                L"args afforded parses correctly"));
            KeyChord kc{ true, false, true, false, static_cast<int32_t>('Y'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::NewTab, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<NewTabArgs>();
            // Verify the args have the expected value
            VERIFY_IS_NOT_NULL(realArgs.ContentArgs());
            const auto terminalArgs{ realArgs.ContentArgs().try_as<NewTerminalArgs>() };
            VERIFY_IS_NOT_NULL(terminalArgs);
            VERIFY_IS_NOT_NULL(terminalArgs.ProfileIndex());
            VERIFY_ARE_EQUAL(11, terminalArgs.ProfileIndex().Value());
        }

        {
            Log::Comment(NoThrowString().Format(
                L"Verify that `copy` ignores args it doesn't understand"));
            KeyChord kc{ true, false, true, false, static_cast<int32_t>('B'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::CopyText, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<CopyTextArgs>();
            // Verify the args have the expected value
            VERIFY_IS_FALSE(realArgs.SingleLine());
        }

        {
            Log::Comment(NoThrowString().Format(
                L"Verify that `copy` null as it's `args` parses as the default option"));
            KeyChord kc{ true, false, true, false, static_cast<int32_t>('B'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::CopyText, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<CopyTextArgs>();
            // Verify the args have the expected value
            VERIFY_IS_FALSE(realArgs.SingleLine());
        }

        {
            Log::Comment(NoThrowString().Format(
                L"Verify that `adjustFontSize` with a positive delta parses args correctly"));
            KeyChord kc{ true, false, false, false, static_cast<int32_t>('F'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::AdjustFontSize, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<AdjustFontSizeArgs>();
            // Verify the args have the expected value
            VERIFY_ARE_EQUAL(1, realArgs.Delta());
        }

        {
            Log::Comment(NoThrowString().Format(
                L"Verify that `adjustFontSize` with a negative delta parses args correctly"));
            KeyChord kc{ true, false, false, false, static_cast<int32_t>('G'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::AdjustFontSize, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<AdjustFontSizeArgs>();
            // Verify the args have the expected value
            VERIFY_ARE_EQUAL(-1, realArgs.Delta());
        }
    }

    void KeyBindingsTests::TestSplitPaneArgs()
    {
        const std::string bindings0String{ R"([
            { "keys": ["ctrl+d"], "id": "Test.SplitPaneVertical", "command": { "action": "splitPane", "split": "vertical" } },
            { "keys": ["ctrl+e"], "id": "Test.SplitPaneHorizontal", "command": { "action": "splitPane", "split": "horizontal" } },
            { "keys": ["ctrl+g"], "id": "Test.SplitPane", "command": { "action": "splitPane" } },
            { "keys": ["ctrl+h"], "id": "Test.SplitPaneAuto", "command": { "action": "splitPane", "split": "auto" } }
        ])" };

        const auto bindings0Json = VerifyParseSucceeded(bindings0String);

        auto actionMap = winrt::make_self<implementation::ActionMap>();
        VERIFY_ARE_EQUAL(0u, actionMap->_KeyMap.size());
        actionMap->LayerJson(bindings0Json, OriginTag::None);
        VERIFY_ARE_EQUAL(4u, actionMap->_KeyMap.size());

        {
            KeyChord kc{ true, false, false, false, static_cast<int32_t>('D'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::SplitPane, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<SplitPaneArgs>();
            // Verify the args have the expected value
            VERIFY_ARE_EQUAL(SplitDirection::Right, realArgs.SplitDirection());
        }
        {
            KeyChord kc{ true, false, false, false, static_cast<int32_t>('E'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::SplitPane, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<SplitPaneArgs>();
            // Verify the args have the expected value
            VERIFY_ARE_EQUAL(SplitDirection::Down, realArgs.SplitDirection());
        }
        {
            KeyChord kc{ true, false, false, false, static_cast<int32_t>('G'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::SplitPane, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<SplitPaneArgs>();
            // Verify the args have the expected value
            VERIFY_ARE_EQUAL(SplitDirection::Automatic, realArgs.SplitDirection());
        }
        {
            KeyChord kc{ true, false, false, false, static_cast<int32_t>('H'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::SplitPane, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<SplitPaneArgs>();
            // Verify the args have the expected value
            VERIFY_ARE_EQUAL(SplitDirection::Automatic, realArgs.SplitDirection());
        }
    }

    void KeyBindingsTests::TestSetTabColorArgs()
    {
        const std::string bindings0String{ R"([
            { "keys": ["ctrl+c"], "id": "Test.SetTabColorNull", "command": { "action": "setTabColor", "color": null } },
            { "keys": ["ctrl+d"], "id": "Test.SetTabColor", "command": { "action": "setTabColor", "color": "#123456" } },
            { "keys": ["ctrl+f"], "id": "Test.SetTabColorNoArgs", "command": "setTabColor" },
        ])" };

        const auto bindings0Json = VerifyParseSucceeded(bindings0String);

        auto actionMap = winrt::make_self<implementation::ActionMap>();
        VERIFY_ARE_EQUAL(0u, actionMap->_KeyMap.size());
        actionMap->LayerJson(bindings0Json, OriginTag::None);
        VERIFY_ARE_EQUAL(3u, actionMap->_KeyMap.size());

        {
            KeyChord kc{ true, false, false, false, static_cast<int32_t>('C'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::SetTabColor, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<SetTabColorArgs>();
            // Verify the args have the expected value
            VERIFY_IS_NULL(realArgs.TabColor());
        }
        {
            KeyChord kc{ true, false, false, false, static_cast<int32_t>('D'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::SetTabColor, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<SetTabColorArgs>();
            // Verify the args have the expected value
            VERIFY_IS_NOT_NULL(realArgs.TabColor());
            // Remember that COLORREFs are actually BBGGRR order, while the string is in #RRGGBB order
            VERIFY_ARE_EQUAL(til::color(0x563412), til::color(realArgs.TabColor().Value()));
        }
        {
            KeyChord kc{ true, false, false, false, static_cast<int32_t>('F'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::SetTabColor, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<SetTabColorArgs>();
            // Verify the args have the expected value
            VERIFY_IS_NULL(realArgs.TabColor());
        }
    }

    void KeyBindingsTests::TestStringOverload()
    {
        const std::string bindings0String{ R"([
            { "command": "copy", "id": "Test.Copy", "keys": "ctrl+c" }
        ])" };

        const auto bindings0Json = VerifyParseSucceeded(bindings0String);

        auto actionMap = winrt::make_self<implementation::ActionMap>();
        VERIFY_ARE_EQUAL(0u, actionMap->_KeyMap.size());
        actionMap->LayerJson(bindings0Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());

        {
            KeyChord kc{ true, false, false, false, static_cast<int32_t>('C'), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            const auto& realArgs = actionAndArgs.Args().as<CopyTextArgs>();
            // Verify the args have the expected value
            VERIFY_IS_FALSE(realArgs.SingleLine());
        }
    }

    void KeyBindingsTests::TestScrollArgs()
    {
        const std::string bindings0String{ R"([
            { "keys": ["up"], "id": "Test.ScrollUp0", "command": "scrollUp" },
            { "keys": ["down"], "id": "Test.ScrollDown0", "command": "scrollDown" },
            { "keys": ["ctrl+up"], "id": "Test.ScrollUp1", "command": { "action": "scrollUp" } },
            { "keys": ["ctrl+down"], "id": "Test.ScrollDown1", "command": { "action": "scrollDown" } },
            { "keys": ["ctrl+shift+up"], "id": "Test.ScrollUp2", "command": { "action": "scrollUp", "rowsToScroll": 10 } },
            { "keys": ["ctrl+shift+down"], "id": "Test.ScrollDown2", "command": { "action": "scrollDown", "rowsToScroll": 10 } }
        ])" };

        const auto bindings0Json = VerifyParseSucceeded(bindings0String);

        auto actionMap = winrt::make_self<implementation::ActionMap>();
        VERIFY_ARE_EQUAL(0u, actionMap->_KeyMap.size());
        actionMap->LayerJson(bindings0Json, OriginTag::None);
        VERIFY_ARE_EQUAL(6u, actionMap->_KeyMap.size());

        {
            KeyChord kc{ false, false, false, false, static_cast<int32_t>(VK_UP), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::ScrollUp, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<ScrollUpArgs>();
            // Verify the args have the expected value
            VERIFY_IS_NULL(realArgs.RowsToScroll());
        }
        {
            KeyChord kc{ false, false, false, false, static_cast<int32_t>(VK_DOWN), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::ScrollDown, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<ScrollDownArgs>();
            // Verify the args have the expected value
            VERIFY_IS_NULL(realArgs.RowsToScroll());
        }
        {
            KeyChord kc{ true, false, false, false, static_cast<int32_t>(VK_UP), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::ScrollUp, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<ScrollUpArgs>();
            // Verify the args have the expected value
            VERIFY_IS_NULL(realArgs.RowsToScroll());
        }
        {
            KeyChord kc{ true, false, false, false, static_cast<int32_t>(VK_DOWN), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::ScrollDown, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<ScrollDownArgs>();
            // Verify the args have the expected value
            VERIFY_IS_NULL(realArgs.RowsToScroll());
        }
        {
            KeyChord kc{ true, false, true, false, static_cast<int32_t>(VK_UP), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::ScrollUp, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<ScrollUpArgs>();
            // Verify the args have the expected value
            VERIFY_IS_NOT_NULL(realArgs.RowsToScroll());
            VERIFY_ARE_EQUAL(10u, realArgs.RowsToScroll().Value());
        }
        {
            KeyChord kc{ true, false, true, false, static_cast<int32_t>(VK_DOWN), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::ScrollDown, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<ScrollDownArgs>();
            // Verify the args have the expected value
            VERIFY_IS_NOT_NULL(realArgs.RowsToScroll());
            VERIFY_ARE_EQUAL(10u, realArgs.RowsToScroll().Value());
        }
        {
            const std::string bindingsInvalidString{ R"([{ "keys": ["up"], "command": { "action": "scrollDown", "rowsToScroll": -1 } }])" };
            const auto bindingsInvalidJson = VerifyParseSucceeded(bindingsInvalidString);
            auto invalidActionMap = winrt::make_self<implementation::ActionMap>();
            VERIFY_ARE_EQUAL(0u, invalidActionMap->_KeyMap.size());
            VERIFY_THROWS(invalidActionMap->LayerJson(bindingsInvalidJson, OriginTag::None);, std::exception);
        }
    }

    void KeyBindingsTests::TestMoveTabArgs()
    {
        const std::string bindings0String{ R"([
            { "keys": ["up"], "id": "Test.MoveTabUp", "command": { "action": "moveTab", "direction": "forward" } },
            { "keys": ["down"], "id": "Test.MoveTabDown", "command": { "action": "moveTab", "direction": "backward" } }
        ])" };

        const auto bindings0Json = VerifyParseSucceeded(bindings0String);

        auto actionMap = winrt::make_self<implementation::ActionMap>();
        VERIFY_ARE_EQUAL(0u, actionMap->_KeyMap.size());
        actionMap->LayerJson(bindings0Json, OriginTag::None);
        VERIFY_ARE_EQUAL(2u, actionMap->_KeyMap.size());

        {
            KeyChord kc{ false, false, false, false, static_cast<int32_t>(VK_UP), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::MoveTab, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<MoveTabArgs>();
            // Verify the args have the expected value
            VERIFY_ARE_EQUAL(realArgs.Direction(), MoveTabDirection::Forward);
        }
        {
            KeyChord kc{ false, false, false, false, static_cast<int32_t>(VK_DOWN), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::MoveTab, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<MoveTabArgs>();
            // Verify the args have the expected value
            VERIFY_ARE_EQUAL(realArgs.Direction(), MoveTabDirection::Backward);
        }
        {
            const std::string bindingsInvalidString{ R"([{ "keys": ["up"], "command": "moveTab" }])" };
            auto actionMapNoArgs = winrt::make_self<implementation::ActionMap>();
            actionMapNoArgs->LayerJson(bindingsInvalidString, OriginTag::None);
            VERIFY_ARE_EQUAL(0u, actionMapNoArgs->_KeyMap.size());
        }
        {
            const std::string bindingsInvalidString{ R"([{ "keys": ["up"], "command": { "action": "moveTab", "direction": "bad" } }])" };
            const auto bindingsInvalidJson = VerifyParseSucceeded(bindingsInvalidString);
            auto invalidActionMap = winrt::make_self<implementation::ActionMap>();
            VERIFY_ARE_EQUAL(0u, invalidActionMap->_KeyMap.size());
            VERIFY_THROWS(invalidActionMap->LayerJson(bindingsInvalidJson, OriginTag::None);, std::exception);
        }
    }

    void KeyBindingsTests::TestToggleCommandPaletteArgs()
    {
        const std::string bindings0String{ R"([
            { "keys": ["up"], "id": "Test.CmdPal", "command": "commandPalette" },
            { "keys": ["ctrl+up"], "id": "Test.CmdPalActionMode", "command": { "action": "commandPalette", "launchMode" : "action" } },
            { "keys": ["ctrl+shift+up"], "id": "Test.CmdPalLineMode", "command": { "action": "commandPalette", "launchMode" : "commandLine" } }
        ])" };

        const auto bindings0Json = VerifyParseSucceeded(bindings0String);

        auto actionMap = winrt::make_self<implementation::ActionMap>();
        VERIFY_ARE_EQUAL(0u, actionMap->_KeyMap.size());
        actionMap->LayerJson(bindings0Json, OriginTag::None);
        VERIFY_ARE_EQUAL(3u, actionMap->_KeyMap.size());

        {
            KeyChord kc{ false, false, false, false, static_cast<int32_t>(VK_UP), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::ToggleCommandPalette, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<ToggleCommandPaletteArgs>();
            // Verify the args have the expected value
            VERIFY_ARE_EQUAL(realArgs.LaunchMode(), CommandPaletteLaunchMode::Action);
        }
        {
            KeyChord kc{ true, false, false, false, static_cast<int32_t>(VK_UP), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::ToggleCommandPalette, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<ToggleCommandPaletteArgs>();
            // Verify the args have the expected value
            VERIFY_ARE_EQUAL(realArgs.LaunchMode(), CommandPaletteLaunchMode::Action);
        }
        {
            KeyChord kc{ true, false, true, false, static_cast<int32_t>(VK_UP), 0 };
            auto actionAndArgs = ::TestUtils::GetActionAndArgs(*actionMap, kc);
            VERIFY_ARE_EQUAL(ShortcutAction::ToggleCommandPalette, actionAndArgs.Action());
            const auto& realArgs = actionAndArgs.Args().as<ToggleCommandPaletteArgs>();
            // Verify the args have the expected value
            VERIFY_ARE_EQUAL(realArgs.LaunchMode(), CommandPaletteLaunchMode::CommandLine);
        }
        {
            const std::string bindingsInvalidString{ R"([{ "keys": ["up"], "command": { "action": "commandPalette", "launchMode": "bad" } }])" };
            const auto bindingsInvalidJson = VerifyParseSucceeded(bindingsInvalidString);
            auto invalidActionMap = winrt::make_self<implementation::ActionMap>();
            VERIFY_ARE_EQUAL(0u, invalidActionMap->_KeyMap.size());
            VERIFY_THROWS(invalidActionMap->LayerJson(bindingsInvalidJson, OriginTag::None);, std::exception);
        }
    }

    void KeyBindingsTests::TestGetKeyBindingForAction()
    {
        const std::string bindings0String{ R"([ { "command": "closeWindow", "id": "Test.CloseWindow", "keys": "ctrl+a" } ])" };
        const std::string bindings1String{ R"([ { "command": { "action": "copy", "singleLine": true }, "id": "Test.Copy", "keys": "ctrl+b" } ])" };
        const std::string bindings2String{ R"([ { "command": { "action": "newTab", "index": 0 }, "id": "Test.NewTab", "keys": "ctrl+c" } ])" };
        const std::string bindings3String{ R"([ { "command": "commandPalette", "id": "Test.CmdPal", "keys": "ctrl+shift+p" } ])" };

        const auto bindings0Json = VerifyParseSucceeded(bindings0String);
        const auto bindings1Json = VerifyParseSucceeded(bindings1String);
        const auto bindings2Json = VerifyParseSucceeded(bindings2String);
        const auto bindings3Json = VerifyParseSucceeded(bindings3String);

        auto VerifyKeyChordEquality = [](const KeyChord& expected, const KeyChord& actual) {
            if (expected)
            {
                VERIFY_IS_NOT_NULL(actual);
                VERIFY_ARE_EQUAL(expected.Modifiers(), actual.Modifiers());
                VERIFY_ARE_EQUAL(expected.Vkey(), actual.Vkey());
            }
            else
            {
                VERIFY_IS_NULL(actual);
            }
        };

        auto actionMap = winrt::make_self<implementation::ActionMap>();
        VERIFY_ARE_EQUAL(0u, actionMap->_KeyMap.size());

        {
            Log::Comment(L"simple command: no args");
            actionMap->LayerJson(bindings0Json, OriginTag::None);
            VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());
            const auto& kbd{ actionMap->GetKeyBindingForAction(L"Test.CloseWindow") };
            VerifyKeyChordEquality({ VirtualKeyModifiers::Control, static_cast<int32_t>('A'), 0 }, kbd);
        }
        {
            Log::Comment(L"command with args");
            actionMap->LayerJson(bindings1Json, OriginTag::None);
            VERIFY_ARE_EQUAL(2u, actionMap->_KeyMap.size());

            const auto& kbd{ actionMap->GetKeyBindingForAction(L"Test.Copy") };
            VerifyKeyChordEquality({ VirtualKeyModifiers::Control, static_cast<int32_t>('B'), 0 }, kbd);
        }
        {
            Log::Comment(L"command with new terminal args");
            actionMap->LayerJson(bindings2Json, OriginTag::None);
            VERIFY_ARE_EQUAL(3u, actionMap->_KeyMap.size());

            const auto& kbd{ actionMap->GetKeyBindingForAction(L"Test.NewTab") };
            VerifyKeyChordEquality({ VirtualKeyModifiers::Control, static_cast<int32_t>('C'), 0 }, kbd);
        }
        {
            Log::Comment(L"command with hidden args");
            actionMap->LayerJson(bindings3Json, OriginTag::None);
            VERIFY_ARE_EQUAL(4u, actionMap->_KeyMap.size());

            const auto& kbd{ actionMap->GetKeyBindingForAction(L"Test.CmdPal") };
            VerifyKeyChordEquality({ VirtualKeyModifiers::Control | VirtualKeyModifiers::Shift, static_cast<int32_t>('P'), 0 }, kbd);
        }
    }

    void KeyBindingsTests::LayerScancodeKeybindings()
    {
        Log::Comment(L"Layering a keybinding with a character literal on top of"
                     L" an equivalent sc() key should replace it.");

        // Wrap the first one in `R"!(...)!"` because it has `()` internally.
        const std::string bindings0String{ R"!([ { "command": "quakeMode", "keys":"win+sc(41)" } ])!" };
        const std::string bindings1String{ R"([ { "keys": "win+`", "command": { "action": "globalSummon", "monitor": "any" } } ])" };
        const std::string bindings2String{ R"([ { "keys": "ctrl+shift+`", "command": { "action": "quakeMode" } } ])" };

        const auto bindings0Json = VerifyParseSucceeded(bindings0String);
        const auto bindings1Json = VerifyParseSucceeded(bindings1String);
        const auto bindings2Json = VerifyParseSucceeded(bindings2String);

        auto actionMap = winrt::make_self<implementation::ActionMap>();
        VERIFY_ARE_EQUAL(0u, actionMap->_KeyMap.size());

        actionMap->LayerJson(bindings0Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size());

        actionMap->LayerJson(bindings1Json, OriginTag::None);
        VERIFY_ARE_EQUAL(1u, actionMap->_KeyMap.size(), L"Layering the second action should replace the first one.");

        actionMap->LayerJson(bindings2Json, OriginTag::None);
        VERIFY_ARE_EQUAL(2u, actionMap->_KeyMap.size());
    }

    void KeyBindingsTests::KeybindingsWithoutVkey()
    {
        const auto json = VerifyParseSucceeded(R"!([{"command": "quakeMode", "id": "Test.NoVKey", "keys":"shift+sc(255)"}])!");

        const auto actionMap = winrt::make_self<implementation::ActionMap>();
        actionMap->LayerJson(json, OriginTag::None);

        const auto action = actionMap->GetActionByKeyChord({ VirtualKeyModifiers::Shift, 0, 255 });
        VERIFY_IS_NOT_NULL(action);
    }

    static KeyChord Chord(const VirtualKeyModifiers modifiers, const int32_t vkey)
    {
        return KeyChord{ modifiers, vkey, 0 };
    }

    static void VerifyKeySequence(const KeySequence& expected, const KeySequence& actual)
    {
        VERIFY_ARE_EQUAL(expected.size(), actual.size());
        for (size_t i = 0; i < expected.size() && i < actual.size(); ++i)
        {
            VERIFY_ARE_EQUAL(expected[i].Modifiers(), actual[i].Modifiers());
            VERIFY_ARE_EQUAL(expected[i].Vkey(), actual[i].Vkey());
        }
    }

    void KeyBindingsTests::KeySequenceSerialization()
    {
        const auto ctrlB = Chord(VirtualKeyModifiers::Control, 'B');

        Log::Comment(L"Key sequences round-trip through their string form");
        struct testCase
        {
            std::wstring_view text;
            KeySequence keys;
        };
        const std::array testCases{
            testCase{ L"ctrl+b shift+5", { ctrlB, Chord(VirtualKeyModifiers::Shift, '5') } },
            testCase{ L"ctrl+b x", { ctrlB, Chord(VirtualKeyModifiers::None, 'X') } },
            testCase{ L"ctrl+b up", { ctrlB, Chord(VirtualKeyModifiers::None, VK_UP) } },
            testCase{ L"ctrl+b space", { ctrlB, Chord(VirtualKeyModifiers::None, VK_SPACE) } },
            testCase{ L"ctrl+k ctrl+c alt+shift+plus", { Chord(VirtualKeyModifiers::Control, 'K'), Chord(VirtualKeyModifiers::Control, 'C'), Chord(VirtualKeyModifiers::Menu | VirtualKeyModifiers::Shift, VK_OEM_PLUS) } },
        };
        for (const auto& tc : testCases)
        {
            Log::Comment(NoThrowString().Format(L"Testing case:\"%s\"", tc.text.data()));
            const auto keys = implementation::KeyChordSerialization::KeySequenceFromString(tc.text);
            VerifyKeySequence(tc.keys, keys);
            const auto text = implementation::KeyChordSerialization::KeySequenceToString(keys);
            VERIFY_ARE_EQUAL(tc.text, std::wstring_view{ text });
        }

        Log::Comment(L"A character is matched as the key that types it, like it is for single key chords");
        const auto percent = implementation::KeyChordSerialization::KeySequenceFromString(L"ctrl+b %");
        VerifyKeySequence({ ctrlB, KeyChordSerialization::FromString(L"%") }, percent);

        Log::Comment(L"Extra spaces between chords are ignored");
        VerifyKeySequence({ ctrlB, Chord(VirtualKeyModifiers::None, 'X') }, implementation::KeyChordSerialization::KeySequenceFromString(L"  ctrl+b   x "));

        Log::Comment(L"Strings that aren't sequences of 2+ valid chords aren't key sequences");
        for (const auto text : { L"", L" ", L"ctrl+b", L"ctrl+ ", L"ctrl+b garbage", L"ctrl+b vk(16)", L"ctrl+b+x", L"ctrl x", L"ctrl+b ctrl", L"ctrl+b shift+" })
        {
            Log::Comment(NoThrowString().Format(L"Testing case:\"%s\"", text));
            VERIFY_IS_TRUE(implementation::KeyChordSerialization::KeySequenceFromString(text).empty());
        }

        Log::Comment(L"Single key chords parse exactly like before");
        const auto ctrlSpace = KeyChordSerialization::FromString(L"ctrl+ ");
        VERIFY_ARE_EQUAL(VirtualKeyModifiers::Control, ctrlSpace.Modifiers());
        VERIFY_ARE_EQUAL(VK_SPACE, ctrlSpace.Vkey());
    }

    void KeyBindingsTests::KeySequenceLayering()
    {
        const auto json = VerifyParseSucceeded(R"([
            { "command": "closePane", "id": "Test.ClosePane" },
            { "command": { "action": "splitPane", "split": "right" }, "id": "Test.SplitRight" },
            { "keys": "ctrl+b shift+5", "id": "Test.SplitRight" },
            { "keys": ["ctrl+b x"], "id": "Test.ClosePane" },
            { "command": "nextTab", "keys": "ctrl+b n" },
            { "command": "prevTab", "keys": ["ctrl+b", "p"] }
        ])");

        const auto actionMap = winrt::make_self<implementation::ActionMap>();
        const auto warnings = actionMap->LayerJson(json, OriginTag::User);

        Log::Comment(L"An array of several strings is still a warning, not a key sequence");
        VERIFY_ARE_EQUAL(1u, warnings.size());
        VERIFY_ARE_EQUAL(SettingsLoadWarnings::TooManyKeysForChord, warnings.at(0));

        VERIFY_ARE_EQUAL(0u, actionMap->_KeyMap.size());
        VERIFY_ARE_EQUAL(3u, actionMap->_KeySequenceMap.size());
        VERIFY_IS_TRUE(actionMap->HasKeySequences());

        const auto ctrlB = Chord(VirtualKeyModifiers::Control, 'B');
        const auto shift5 = Chord(VirtualKeyModifiers::Shift, '5');
        const auto x = Chord(VirtualKeyModifiers::None, 'X');
        const auto n = Chord(VirtualKeyModifiers::None, 'N');

        VERIFY_IS_TRUE(actionMap->IsKeySequencePrefix(KeySequence{ ctrlB }));
        VERIFY_IS_FALSE(actionMap->IsKeySequencePrefix(KeySequence{ x }));
        VERIFY_IS_FALSE(actionMap->IsKeySequencePrefix(KeySequence{ ctrlB, x }));
        VERIFY_IS_NULL(actionMap->GetActionByKeyChord(ctrlB));
        VERIFY_ARE_EQUAL(L"Test.SplitRight", actionMap->GetActionByKeySequence(KeySequence{ ctrlB, shift5 }).ID());
        VERIFY_ARE_EQUAL(L"Test.ClosePane", actionMap->GetActionByKeySequence(KeySequence{ ctrlB, x }).ID());
        VERIFY_ARE_EQUAL(ShortcutAction::NextTab, actionMap->GetActionByKeySequence(KeySequence{ ctrlB, n }).ActionAndArgs().Action());
        VERIFY_IS_NULL(actionMap->GetActionByKeySequence(KeySequence{ ctrlB }));

        Log::Comment(L"Key sequences serialize like key chords, and load back the same");
        const auto keybindingsJson = actionMap->KeyBindingsToJson();
        VERIFY_ARE_EQUAL(3u, keybindingsJson.size());

        const auto reloaded = winrt::make_self<implementation::ActionMap>();
        reloaded->LayerJson(actionMap->ToJson(), OriginTag::User);
        reloaded->LayerJson(keybindingsJson, OriginTag::User);
        VERIFY_ARE_EQUAL(3u, reloaded->_KeySequenceMap.size());
        for (const auto& [keys, cmdID] : actionMap->_KeySequenceMap)
        {
            VERIFY_ARE_EQUAL(cmdID, reloaded->GetActionByKeySequence(keys).ID());
        }

        Log::Comment(L"Copies keep their key sequences");
        VERIFY_ARE_EQUAL(L"Test.ClosePane", actionMap->Copy()->GetActionByKeySequence(KeySequence{ ctrlB, x }).ID());

        Log::Comment(L"\"id\": null unbinds a key sequence");
        actionMap->LayerJson(VerifyParseSucceeded(R"([ { "keys": "ctrl+b x", "id": null } ])"), OriginTag::User);
        VERIFY_IS_NULL(actionMap->GetActionByKeySequence(KeySequence{ ctrlB, x }));
        VERIFY_IS_TRUE(actionMap->IsKeySequencePrefix(KeySequence{ ctrlB }));

        Log::Comment(L"Adding or deleting the command of a key sequence updates the key sequence");
        const auto lateMap = winrt::make_self<implementation::ActionMap>();
        lateMap->LayerJson(VerifyParseSucceeded(R"([ { "keys": "ctrl+b x", "id": "Test.Late" } ])"), OriginTag::User);
        VERIFY_IS_FALSE(lateMap->HasKeySequences());
        lateMap->LayerJson(VerifyParseSucceeded(R"([ { "command": "closePane", "id": "Test.Late" } ])"), OriginTag::User);
        VERIFY_IS_TRUE(lateMap->HasKeySequences());
        lateMap->DeleteUserCommand(L"Test.Late");
        VERIFY_IS_FALSE(lateMap->IsKeySequencePrefix(KeySequence{ ctrlB }));
    }

    void KeyBindingsTests::KeySequenceDispatch()
    {
        const auto json = VerifyParseSucceeded(R"([
            { "command": "closePane", "id": "Test.ClosePane", "keys": "ctrl+b x" },
            { "command": "nextTab", "id": "Test.NextTab", "keys": "ctrl+k ctrl+c n" },
            { "command": "newTab", "id": "Test.NewTab", "keys": "ctrl+t" }
        ])");
        const auto actionMap = winrt::make_self<implementation::ActionMap>();
        actionMap->LayerJson(json, OriginTag::User);
        const auto view = actionMap.as<IActionMapView>();

        const auto ctrlB = Chord(VirtualKeyModifiers::Control, 'B');
        const auto ctrlK = Chord(VirtualKeyModifiers::Control, 'K');
        const auto ctrlC = Chord(VirtualKeyModifiers::Control, 'C');
        const auto ctrlT = Chord(VirtualKeyModifiers::Control, 'T');
        const auto x = Chord(VirtualKeyModifiers::None, 'X');
        const auto n = Chord(VirtualKeyModifiers::None, 'N');
        const auto q = Chord(VirtualKeyModifiers::None, 'Q');
        const auto esc = Chord(VirtualKeyModifiers::None, VK_ESCAPE);
        const auto shift = Chord(VirtualKeyModifiers::Shift, VK_SHIFT);

        KeySequenceMatcher matcher;
        auto now = KeySequenceMatcher::Clock::now();

        Log::Comment(L"The prefix is swallowed, a lone modifier passes through, and the next chord runs the action");
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, ctrlB, now).outcome);
        VERIFY_IS_TRUE(matcher.IsPending());
        VERIFY_ARE_EQUAL(KeySequenceOutcome::PassThrough, matcher.Process(view, shift, now += 100ms).outcome);
        VERIFY_IS_TRUE(matcher.IsPending());
        auto result = matcher.Process(view, x, now += 100ms);
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Matched, result.outcome);
        VERIFY_ARE_EQUAL(L"Test.ClosePane", result.command.ID());
        VERIFY_IS_FALSE(matcher.IsPending());

        Log::Comment(L"Single key chords and keys after a finished sequence aren't affected");
        VERIFY_ARE_EQUAL(KeySequenceOutcome::NotASequence, matcher.Process(view, ctrlT, now).outcome);
        VERIFY_ARE_EQUAL(KeySequenceOutcome::NotASequence, matcher.Process(view, x, now).outcome);

        Log::Comment(L"Sequences can be longer than 2 chords");
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, ctrlK, now).outcome);
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, ctrlC, now += 100ms).outcome);
        result = matcher.Process(view, n, now += 100ms);
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Matched, result.outcome);
        VERIFY_ARE_EQUAL(L"Test.NextTab", result.command.ID());

        Log::Comment(L"Esc cancels the sequence and is swallowed");
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, ctrlB, now).outcome);
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, esc, now += 100ms).outcome);
        VERIFY_IS_FALSE(matcher.IsPending());
        VERIFY_ARE_EQUAL(KeySequenceOutcome::NotASequence, matcher.Process(view, x, now).outcome);

        Log::Comment(L"A key that doesn't continue the sequence cancels it and is swallowed");
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, ctrlB, now).outcome);
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, q, now += 100ms).outcome);
        VERIFY_IS_FALSE(matcher.IsPending());
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, ctrlK, now).outcome);
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, x, now += 100ms).outcome);
        VERIFY_IS_FALSE(matcher.IsPending());

        Log::Comment(L"Pressing the prefix twice sends the prefix to the shell");
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, ctrlB, now).outcome);
        VERIFY_ARE_EQUAL(KeySequenceOutcome::PassThrough, matcher.Process(view, ctrlB, now += 100ms).outcome);
        VERIFY_IS_FALSE(matcher.IsPending());

        Log::Comment(L"The next chord still matches right at the timeout");
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, ctrlB, now).outcome);
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Matched, matcher.Process(view, x, now += KeySequenceMatcher::Timeout).outcome);

        Log::Comment(L"After the timeout the sequence is forgotten and the next chord is handled normally");
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, ctrlB, now).outcome);
        VERIFY_ARE_EQUAL(KeySequenceOutcome::NotASequence, matcher.Process(view, x, now += KeySequenceMatcher::Timeout + 1ms).outcome);
        VERIFY_IS_FALSE(matcher.IsPending());

        Log::Comment(L"After a timeout, the prefix starts a new sequence");
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, ctrlB, now).outcome);
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, ctrlB, now += KeySequenceMatcher::Timeout + 1ms).outcome);
        VERIFY_ARE_EQUAL(KeySequenceOutcome::Matched, matcher.Process(view, x, now += 100ms).outcome);
    }

    void KeyBindingsTests::KeySequenceConflicts()
    {
        const auto ctrlB = Chord(VirtualKeyModifiers::Control, 'B');
        const auto x = Chord(VirtualKeyModifiers::None, 'X');
        const auto y = Chord(VirtualKeyModifiers::None, 'Y');
        const auto now = KeySequenceMatcher::Clock::now();

        {
            Log::Comment(L"A key chord that's also the start of a key sequence is shadowed: the sequence wins");
            const auto actionMap = winrt::make_self<implementation::ActionMap>();
            actionMap->LayerJson(VerifyParseSucceeded(R"([
                { "command": "newTab", "id": "Test.NewTab", "keys": "ctrl+b" },
                { "command": "closePane", "id": "Test.ClosePane", "keys": "ctrl+b x" }
            ])"),
                                 OriginTag::User);
            VERIFY_IS_TRUE(actionMap->HasShadowedKeyBindings());

            const auto view = actionMap.as<IActionMapView>();
            KeySequenceMatcher matcher;
            VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, ctrlB, now).outcome);
            const auto result = matcher.Process(view, x, now);
            VERIFY_ARE_EQUAL(KeySequenceOutcome::Matched, result.outcome);
            VERIFY_ARE_EQUAL(L"Test.ClosePane", result.command.ID());

            Log::Comment(L"Unbinding the key chord resolves the conflict");
            actionMap->LayerJson(VerifyParseSucceeded(R"([ { "keys": "ctrl+b", "id": null } ])"), OriginTag::User);
            VERIFY_IS_FALSE(actionMap->HasShadowedKeyBindings());
        }
        {
            Log::Comment(L"A key chord of a parent layer is shadowed too");
            const auto parent = winrt::make_self<implementation::ActionMap>();
            parent->LayerJson(VerifyParseSucceeded(R"([ { "command": "newTab", "id": "Test.NewTab", "keys": "ctrl+b" } ])"), OriginTag::InBox);
            const auto child = winrt::make_self<implementation::ActionMap>();
            child->LayerJson(VerifyParseSucceeded(R"([ { "command": "closePane", "id": "Test.ClosePane", "keys": "ctrl+b x" } ])"), OriginTag::User);
            child->AddLeastImportantParent(parent);
            VERIFY_IS_TRUE(child->HasShadowedKeyBindings());
        }
        {
            Log::Comment(L"A key sequence that's the start of a longer one is shadowed: the longer one wins");
            const auto actionMap = winrt::make_self<implementation::ActionMap>();
            actionMap->LayerJson(VerifyParseSucceeded(R"([
                { "command": "newTab", "id": "Test.NewTab", "keys": "ctrl+b x" },
                { "command": "closePane", "id": "Test.ClosePane", "keys": "ctrl+b x y" }
            ])"),
                                 OriginTag::User);
            VERIFY_IS_TRUE(actionMap->HasShadowedKeyBindings());

            const auto view = actionMap.as<IActionMapView>();
            KeySequenceMatcher matcher;
            VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, ctrlB, now).outcome);
            VERIFY_ARE_EQUAL(KeySequenceOutcome::Consumed, matcher.Process(view, x, now).outcome);
            const auto result = matcher.Process(view, y, now);
            VERIFY_ARE_EQUAL(KeySequenceOutcome::Matched, result.outcome);
            VERIFY_ARE_EQUAL(L"Test.ClosePane", result.command.ID());
        }
        {
            Log::Comment(L"Unbound key sequences and ones whose command doesn't exist don't start a sequence");
            const auto actionMap = winrt::make_self<implementation::ActionMap>();
            actionMap->LayerJson(VerifyParseSucceeded(R"([
                { "command": "newTab", "id": "Test.NewTab", "keys": "ctrl+b" },
                { "command": "closePane", "id": "Test.ClosePane", "keys": "ctrl+b x" },
                { "keys": "ctrl+b y", "id": "Test.DoesNotExist" },
                { "keys": "ctrl+b x", "id": null }
            ])"),
                                 OriginTag::User);
            VERIFY_IS_FALSE(actionMap->HasKeySequences());
            VERIFY_IS_FALSE(actionMap->HasShadowedKeyBindings());
            VERIFY_IS_FALSE(actionMap->IsKeySequencePrefix(KeySequence{ ctrlB }));

            const auto view = actionMap.as<IActionMapView>();
            KeySequenceMatcher matcher;
            VERIFY_ARE_EQUAL(KeySequenceOutcome::NotASequence, matcher.Process(view, ctrlB, now).outcome);
        }
    }

    void KeyBindingsTests::SingleChordsUnchangedWithoutKeySequences()
    {
        const auto json = VerifyParseSucceeded(R"([
            { "command": "copy", "id": "Test.Copy", "keys": "ctrl+c" },
            { "command": "paste", "id": "Test.Paste", "keys": ["ctrl+v"] },
            { "command": { "action": "splitPane", "split": "right" }, "id": "Test.SplitRight", "keys": "alt+shift+plus" },
            { "command": "nextTab", "id": "Test.NextTab", "keys": "ctrl+ " },
            { "keys": "ctrl+shift+w", "id": null }
        ])");
        const auto actionMap = winrt::make_self<implementation::ActionMap>();
        VERIFY_ARE_EQUAL(0u, actionMap->LayerJson(json, OriginTag::User).size());

        VERIFY_ARE_EQUAL(5u, actionMap->_KeyMap.size());
        VERIFY_ARE_EQUAL(0u, actionMap->_KeySequenceMap.size());
        VERIFY_IS_FALSE(actionMap->HasKeySequences());
        VERIFY_IS_FALSE(actionMap->HasShadowedKeyBindings());
        VERIFY_ARE_EQUAL(actionMap->_KeyMap.size(), actionMap->KeyBindingsToJson().size());
        VERIFY_ARE_EQUAL(L"Test.NextTab", actionMap->GetActionByKeyChord(Chord(VirtualKeyModifiers::Control, VK_SPACE)).ID());

        const auto view = actionMap.as<IActionMapView>();
        KeySequenceMatcher matcher;
        for (const auto& [keys, cmdID] : actionMap->_KeyMap)
        {
            VERIFY_IS_FALSE(actionMap->IsKeySequencePrefix(KeySequence{ keys }));
            VERIFY_ARE_EQUAL(KeySequenceOutcome::NotASequence, matcher.Process(view, keys, KeySequenceMatcher::Clock::now()).outcome);
            VERIFY_IS_FALSE(matcher.IsPending());
        }
    }

    static void VerifyKeySequences(const winrt::Windows::Foundation::Collections::IVector<winrt::Windows::Foundation::Collections::IVector<KeyChord>>& actual, const std::vector<KeySequence>& expected)
    {
        VERIFY_ARE_EQUAL(expected.size(), static_cast<size_t>(actual.Size()));
        for (uint32_t i = 0; i < actual.Size(); ++i)
        {
            const auto keys = actual.GetAt(i);
            VERIFY_ARE_EQUAL(expected[i].size(), static_cast<size_t>(keys.Size()));
            for (uint32_t j = 0; j < keys.Size(); ++j)
            {
                VERIFY_IS_TRUE(keys.GetAt(j).Equals(expected[i][j]));
            }
        }
    }

    // What the settings UI lists under a command: every key sequence that runs it, across layers, in a stable order.
    void KeyBindingsTests::KeySequencesForAction()
    {
        const auto parent = winrt::make_self<implementation::ActionMap>();
        parent->LayerJson(VerifyParseSucceeded(R"([
            { "command": "closePane", "id": "Test.ClosePane", "keys": "ctrl+w" },
            { "keys": "ctrl+b x", "id": "Test.ClosePane" },
            { "keys": "ctrl+a x", "id": "Test.ClosePane" }
        ])"),
                          OriginTag::InBox);
        const auto child = winrt::make_self<implementation::ActionMap>();
        child->LayerJson(VerifyParseSucceeded(R"([
            { "keys": "ctrl+a x", "id": null },
            { "keys": "ctrl+b ctrl+x", "id": "Test.ClosePane" },
            { "command": "nextTab", "id": "Test.NextTab", "keys": "ctrl+b n" },
            { "keys": "ctrl+b q", "id": "Test.Missing" }
        ])"),
                         OriginTag::User);
        child->AddLeastImportantParent(parent);

        const auto ctrlA = Chord(VirtualKeyModifiers::Control, 'A');
        const auto ctrlB = Chord(VirtualKeyModifiers::Control, 'B');
        const auto ctrlX = Chord(VirtualKeyModifiers::Control, 'X');
        const auto x = Chord(VirtualKeyModifiers::None, 'X');

        Log::Comment(L"Inherited and own sequences, minus the one the child unbound, ordered chord by chord");
        VerifyKeySequences(child->AllKeySequencesForAction(L"Test.ClosePane"), { { ctrlB, x }, { ctrlB, ctrlX } });
        VERIFY_ARE_EQUAL(1u, child->AllKeySequencesForAction(L"Test.NextTab").Size());

        Log::Comment(L"A sequence whose command doesn't exist isn't listed anywhere, and single chords aren't sequences");
        VERIFY_ARE_EQUAL(0u, child->AllKeySequencesForAction(L"Test.Missing").Size());
        VERIFY_ARE_EQUAL(1u, child->AllKeyBindingsForAction(L"Test.ClosePane").Size());

        Log::Comment(L"The parent alone still lists the sequence the child unbound");
        VerifyKeySequences(parent->AllKeySequencesForAction(L"Test.ClosePane"), { { ctrlA, x }, { ctrlB, x } });
    }
}
