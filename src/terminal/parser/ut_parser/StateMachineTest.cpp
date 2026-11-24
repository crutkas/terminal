// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "precomp.h"
#include "WexTestClass.h"
#include "../../inc/consoletaeftemplates.hpp"

#include "stateMachine.hpp"

#include <random>

using namespace WEX::Common;
using namespace WEX::Logging;
using namespace WEX::TestExecution;

namespace Microsoft
{
    namespace Console
    {
        namespace VirtualTerminal
        {
            class StateMachineTest;
            class TestStateMachineEngine;
        };
    };
};

using namespace Microsoft::Console::VirtualTerminal;

class Microsoft::Console::VirtualTerminal::TestStateMachineEngine : public IStateMachineEngine
{
public:
    void ResetTestState()
    {
        printed.clear();
        passedThrough.clear();
        executed.clear();
        csiId = 0;
        csiParams.clear();
        dcsId = 0;
        dcsParams.clear();
        dcsDataString.clear();
        apcAccepted = true;
        apcAcceptLimit = SIZE_MAX;
        apcDispatchCount = 0;
        apcId = 0;
        apcDataString.clear();
        unknownSequenceCount = 0;
        crlfHandled = false;
        crlfThrows = false;
        crlfCount = 0;
        eventLog.clear();
    }

    void UnknownSequence() noexcept override
    {
        unknownSequenceCount++;
    }

    bool EncounteredWin32InputModeSequence() const noexcept override
    {
        return false;
    }

    bool ActionExecute(const wchar_t wch) override
    {
        executed += wch;
        eventLog += L'^';
        eventLog += wch;
        return true;
    };

    bool ActionExecuteCrLf() override
    {
        ++crlfCount;
        if (onCrLf)
        {
            onCrLf();
        }
        if (crlfThrows)
        {
            THROW_HR(E_UNEXPECTED);
        }
        return crlfHandled;
    }

    bool ActionExecuteFromEscape(const wchar_t /* wch */) override { return true; };
    bool ActionPrint(const wchar_t wch) override
    {
        eventLog += wch;
        return true;
    };
    bool ActionPrintString(const std::wstring_view string) override
    {
        printed += string;
        eventLog += string;
        return true;
    };

    bool ActionPassThroughString(const std::wstring_view string) override
    {
        passedThrough += string;
        return true;
    };

    bool ActionEscDispatch(const VTID /* id */) override { return true; };

    bool ActionVt52EscDispatch(const VTID /*id*/, const VTParameters /*parameters*/) override { return true; };

    bool ActionOscDispatch(const size_t /* parameter */, const std::wstring_view /* string */) override
    {
        if (pfnFlushToTerminal)
        {
            pfnFlushToTerminal();
            return true;
        }
        return true;
    };

    bool ActionSs3Dispatch(const wchar_t /* wch */, const VTParameters /* parameters */) override { return true; };

    // ActionCsiDispatch is the only method that's actually implemented.
    bool ActionCsiDispatch(const VTID id, const VTParameters parameters) override
    {
        const uint64_t idValue = id;
        eventLog += L'[' + std::to_wstring(idValue);
        for (size_t i = 0; i < parameters.size(); i++)
        {
            eventLog += L';' + std::to_wstring(parameters.at(i).value_or(0));
        }
        eventLog += L']';

        // If flush to terminal is registered for a test, then use it.
        if (pfnFlushToTerminal)
        {
            pfnFlushToTerminal();
            return true;
        }
        else
        {
            csiId = id;
            for (size_t i = 0; i < parameters.size(); i++)
            {
                csiParams.push_back(parameters.at(i).value_or(0));
            }
            return true;
        }
    }

    IStateMachineEngine::StringHandler ActionDcsDispatch(const VTID id, const VTParameters parameters) override
    {
        dcsId = id;
        for (size_t i = 0; i < parameters.size(); i++)
        {
            dcsParams.push_back(parameters.at(i).value_or(0));
        }
        dcsDataString.clear();
        return [=](const auto ch) { dcsDataString += ch; return true; };
    }

    IStateMachineEngine::StringHandler ActionApcDispatch(const VTID id) override
    {
        apcDispatchCount++;
        apcId = id;
        apcDataString.clear();
        if (!apcAccepted)
        {
            return nullptr;
        }
        return [=](const auto ch) {
            apcDataString += ch;
            return apcDataString.size() < apcAcceptLimit;
        };
    }

    // These will only be populated if ActionCsiDispatch is called.
    uint64_t csiId = 0;
    std::vector<size_t> csiParams;

    // Flush function for pass-through test.
    std::function<bool()> pfnFlushToTerminal;

    // Passed through string.
    std::wstring passedThrough;

    // Printed string.
    std::wstring printed;

    // Executed string.
    std::wstring executed;

    // These will only be populated if ActionDcsDispatch is called.
    uint64_t dcsId = 0;
    std::vector<size_t> dcsParams;
    std::wstring dcsDataString;

    // Controls how ActionApcDispatch responds, and records what it saw.
    bool apcAccepted = true;
    size_t apcAcceptLimit = SIZE_MAX;
    size_t apcDispatchCount = 0;
    uint64_t apcId = 0;
    std::wstring apcDataString;

    size_t unknownSequenceCount = 0;

    // Controls how ActionExecuteCrLf responds, and records how often it was called.
    bool crlfHandled = false;
    bool crlfThrows = false;
    size_t crlfCount = 0;
    std::function<void()> onCrLf;

    // Printed text (ActionPrint and ActionPrintString alike), executed controls (as ^c) and CSI dispatches with their
    // parameters, in order. Used only to compare different ways of feeding the same input.
    std::wstring eventLog;
};

namespace
{
    std::wstring EscapeForLog(const std::wstring_view text)
    {
        std::wstring out;
        for (const auto ch : text)
        {
            if (ch >= L' ' && ch < L'\x7f' && ch != L'\\' && ch != L'|')
            {
                out += ch;
            }
            else
            {
                wchar_t buffer[8]{};
                swprintf_s(buffer, L"\\x%04X", static_cast<unsigned int>(ch));
                out += buffer;
            }
        }
        return out;
    }

    std::wstring ParameterForLog(const VTParameter parameter)
    {
        return parameter.has_value() ? std::to_wstring(parameter.value()) : std::wstring{ L"-" };
    }

    // Records every engine call in order. Adjacent prints and adjacent pass-through strings are merged, so
    // that feeds which split the same input differently produce the same log.
    class RecordingStateMachineEngine : public IStateMachineEngine
    {
    public:
        void UnknownSequence() noexcept override
        {
            try
            {
                _Add(L'?', {}, false);
            }
            catch (...)
            {
            }
        }

        bool EncounteredWin32InputModeSequence() const noexcept override
        {
            return false;
        }

        bool ActionExecute(const wchar_t wch) override
        {
            _Add(L'x', { &wch, 1 }, false);
            return true;
        }

        bool ActionExecuteFromEscape(const wchar_t wch) override
        {
            _Add(L'e', { &wch, 1 }, false);
            return true;
        }

        bool ActionPrint(const wchar_t wch) override
        {
            _Add(L'p', { &wch, 1 }, true);
            return true;
        }

        bool ActionPrintString(const std::wstring_view string) override
        {
            _Add(L'p', string, true);
            return true;
        }

        bool ActionPassThroughString(const std::wstring_view string) override
        {
            _Add(L't', string, true);
            return true;
        }

        bool ActionEscDispatch(const VTID id) override
        {
            const uint64_t idValue = id;
            _Add(L'E', std::to_wstring(idValue), false);
            return true;
        }

        bool ActionVt52EscDispatch(const VTID id, const VTParameters /*parameters*/) override
        {
            const uint64_t idValue = id;
            _Add(L'5', std::to_wstring(idValue), false);
            return true;
        }

        bool ActionCsiDispatch(const VTID id, const VTParameters parameters) override
        {
            const uint64_t idValue = id;
            auto entry = std::to_wstring(idValue);
            entry += parameters.empty() ? L"()" : L"";
            for (size_t i = 0; i < parameters.size(); i++)
            {
                entry += L';' + ParameterForLog(parameters.at(i));
                const auto subParameters = parameters.subParamsFor(i);
                for (size_t j = 0; j < subParameters.size(); j++)
                {
                    entry += L':' + ParameterForLog(subParameters.at(j));
                }
            }
            if (probe)
            {
                entry += probe();
            }
            _Add(L'C', entry, false);
            if (flush)
            {
                flush();
            }
            return true;
        }

        StringHandler ActionDcsDispatch(const VTID id, const VTParameters /*parameters*/) override
        {
            const uint64_t idValue = id;
            _Add(L'D', std::to_wstring(idValue), false);
            return nullptr;
        }

        StringHandler ActionApcDispatch(const VTID id) override
        {
            const uint64_t idValue = id;
            _Add(L'A', std::to_wstring(idValue), false);
            return nullptr;
        }

        bool ActionOscDispatch(const size_t parameter, const std::wstring_view string) override
        {
            _Add(L'O', std::to_wstring(parameter) + L',' + std::wstring{ string }, false);
            return true;
        }

        bool ActionSs3Dispatch(const wchar_t wch, const VTParameters /*parameters*/) override
        {
            _Add(L'S', { &wch, 1 }, false);
            return true;
        }

        void Record(const wchar_t kind)
        {
            _Add(kind, {}, false);
        }

        std::wstring Joined() const
        {
            std::wstring out;
            for (const auto& [kind, text] : _events)
            {
                out += kind;
                out += EscapeForLog(text);
                out += L'|';
            }
            return out;
        }

        // Appended to each CSI dispatch entry; used to check machine state the engine can't see.
        std::function<std::wstring()> probe;
        // Called after each CSI dispatch is recorded, e.g. to pass the sequence through.
        std::function<bool()> flush;

    private:
        void _Add(const wchar_t kind, const std::wstring_view text, const bool merge)
        {
            if (merge && !_events.empty() && _events.back().first == kind)
            {
                _events.back().second += text;
            }
            else
            {
                _events.emplace_back(kind, std::wstring{ text });
            }
        }

        std::vector<std::pair<wchar_t, std::wstring>> _events;
    };
}

class Microsoft::Console::VirtualTerminal::StateMachineTest
{
    TEST_CLASS(StateMachineTest);

    TEST_CLASS_SETUP(ClassSetup)
    {
        return true;
    }

    TEST_CLASS_CLEANUP(ClassCleanup)
    {
        return true;
    }

    TEST_METHOD(TwoStateMachinesDoNotInterfereWithEachOther);

    TEST_METHOD(PassThroughUnhandled);
    TEST_METHOD(RunStorageBeforeEscape);
    TEST_METHOD(BulkTextPrint);
    TEST_METHOD(PassThroughUnhandledSplitAcrossWrites);
    TEST_METHOD(CsiPrefixDispatchAcrossWrites);
    TEST_METHOD(CsiPrefixPreservesPassthroughAndCallback);

    TEST_METHOD(DcsDataStringsReceivedByHandler);

    TEST_METHOD(ApcDataStringsReceivedByHandler);
    TEST_METHOD(ApcIdentifiersAreRoutedToTheEngine);
    TEST_METHOD(ApcHandlerRejectionBehavior);
    TEST_METHOD(ApcEntryRoutingBehavior);
    TEST_METHOD(ApcDataStringSplitAcrossWrites);
    TEST_METHOD(ApcDataStringIsOpaqueToTheParser);

    TEST_METHOD(VtParameterSubspanTest);

    TEST_METHOD(CrLfPairIsExecutedAsOneDispatch);
    TEST_METHOD(CsiFinalDispatchMatchesCharacterwiseProcessing);
    TEST_METHOD(CsiEntryFastPathMatchesSplitProcessing);
    TEST_METHOD(CsiEntryFastPathYieldsToCallbackInjection);
};

void StateMachineTest::TwoStateMachinesDoNotInterfereWithEachOther()
{
    auto firstEnginePtr{ std::make_unique<TestStateMachineEngine>() };
    // this dance is required because StateMachine presumes to take ownership of its engine.
    const auto& firstEngine{ *firstEnginePtr.get() };
    StateMachine firstStateMachine{ std::move(firstEnginePtr) };

    auto secondEnginePtr{ std::make_unique<TestStateMachineEngine>() };
    const auto& secondEngine{ *secondEnginePtr.get() };
    StateMachine secondStateMachine{ std::move(secondEnginePtr) };

    firstStateMachine.ProcessString(L"\x1b[12"); // partial sequence
    secondStateMachine.ProcessString(L"\x1b[3C"); // full sequence on second parser
    firstStateMachine.ProcessString(L";34m"); // completion to previous partial sequence on first parser

    std::vector<size_t> expectedFirstCsi{ 12u, 34u };
    std::vector<size_t> expectedSecondCsi{ 3u };

    VERIFY_ARE_EQUAL(expectedFirstCsi, firstEngine.csiParams);
    VERIFY_ARE_EQUAL(expectedSecondCsi, secondEngine.csiParams);
}

void StateMachineTest::PassThroughUnhandled()
{
    auto enginePtr{ std::make_unique<TestStateMachineEngine>() };
    // this dance is required because StateMachine presumes to take ownership of its engine.
    auto& engine{ *enginePtr.get() };
    StateMachine machine{ std::move(enginePtr) };

    // Hook up the passthrough function.
    engine.pfnFlushToTerminal = std::bind(&StateMachine::FlushToTerminal, &machine);

    machine.ProcessString(L"\x1b[?999h 12345 Hello World");

    VERIFY_ARE_EQUAL(String(L"\x1b[?999h"), String(engine.passedThrough.c_str()));
    VERIFY_ARE_EQUAL(String(L" 12345 Hello World"), String(engine.printed.c_str()));
}

void StateMachineTest::RunStorageBeforeEscape()
{
    auto enginePtr{ std::make_unique<TestStateMachineEngine>() };
    // this dance is required because StateMachine presumes to take ownership of its engine.
    auto& engine{ *enginePtr.get() };
    StateMachine machine{ std::move(enginePtr) };

    // Hook up the passthrough function.
    engine.pfnFlushToTerminal = std::bind(&StateMachine::FlushToTerminal, &machine);

    // Print a bunch of regular text to build up the run buffer before transitioning state.
    machine.ProcessString(L"12345 Hello World\x1b[?999h");

    // Then ensure the entire buffered run was printed all at once back to us.
    VERIFY_ARE_EQUAL(String(L"12345 Hello World"), String(engine.printed.c_str()));
    VERIFY_ARE_EQUAL(String(L"\x1b[?999h"), String(engine.passedThrough.c_str()));
}

void StateMachineTest::BulkTextPrint()
{
    auto enginePtr{ std::make_unique<TestStateMachineEngine>() };
    // this dance is required because StateMachine presumes to take ownership of its engine.
    auto& engine{ *enginePtr.get() };
    StateMachine machine{ std::move(enginePtr) };

    // Print a bunch of regular text to build up the run buffer before transitioning state.
    machine.ProcessString(L"12345 Hello World");

    // Then ensure the entire buffered run was printed all at once back to us.
    VERIFY_ARE_EQUAL(String(L"12345 Hello World"), String(engine.printed.c_str()));
}

void StateMachineTest::PassThroughUnhandledSplitAcrossWrites()
{
    auto enginePtr{ std::make_unique<TestStateMachineEngine>() };
    // this dance is required because StateMachine presumes to take ownership of its engine.
    auto& engine{ *enginePtr.get() };
    StateMachine machine{ std::move(enginePtr) };

    // Hook up the passthrough function.
    engine.pfnFlushToTerminal = std::bind(&StateMachine::FlushToTerminal, &machine);

    // Broken in two pieces (test case from GH#3081)
    machine.ProcessString(L"\x1b[?12");
    VERIFY_ARE_EQUAL(L"", engine.passedThrough); // nothing out yet
    VERIFY_ARE_EQUAL(L"", engine.printed);

    machine.ProcessString(L"34h");
    VERIFY_ARE_EQUAL(L"\x1b[?1234h", engine.passedThrough); // whole sequence out, no other output
    VERIFY_ARE_EQUAL(L"", engine.printed);

    engine.ResetTestState();

    // Three pieces
    machine.ProcessString(L"\x1b[?2");
    VERIFY_ARE_EQUAL(L"", engine.passedThrough); // nothing out yet
    VERIFY_ARE_EQUAL(L"", engine.printed);

    machine.ProcessString(L"34");
    VERIFY_ARE_EQUAL(L"", engine.passedThrough); // nothing out yet
    VERIFY_ARE_EQUAL(L"", engine.printed);

    machine.ProcessString(L"5h");
    VERIFY_ARE_EQUAL(L"\x1b[?2345h", engine.passedThrough); // whole sequence out, no other output
    VERIFY_ARE_EQUAL(L"", engine.printed);

    engine.ResetTestState();

    // Split during OSC terminator (test case from GH#3080)
    machine.ProcessString(L"\x1b]99;foo\x1b");
    VERIFY_ARE_EQUAL(L"", engine.passedThrough); // nothing out yet
    VERIFY_ARE_EQUAL(L"", engine.printed);

    machine.ProcessString(L"\\");
    VERIFY_ARE_EQUAL(L"\x1b]99;foo\x1b\\", engine.passedThrough);
    VERIFY_ARE_EQUAL(L"", engine.printed);
}

void StateMachineTest::CsiPrefixDispatchAcrossWrites()
{
    const std::wstring_view sequence{ L"\x1b[12;34H" };
    for (size_t split = 0; split <= sequence.size(); ++split)
    {
        auto enginePtr = std::make_unique<TestStateMachineEngine>();
        auto& engine = *enginePtr;
        StateMachine machine{ std::move(enginePtr) };
        machine.ProcessString(sequence.substr(0, split));
        machine.ProcessString(sequence.substr(split));

        const uint64_t expectedId = VTID("H");
        VERIFY_ARE_EQUAL(expectedId, engine.csiId);
        const std::vector<size_t> expected{ 12, 34 };
        VERIFY_ARE_EQUAL(expected, engine.csiParams);
        VERIFY_IS_TRUE(machine.IsProcessingLastCharacter());
    }
}

void StateMachineTest::CsiPrefixPreservesPassthroughAndCallback()
{
    const std::wstring_view sequence{ L"\x1b[?1234h" };
    for (size_t split = 0; split <= sequence.size(); ++split)
    {
        auto enginePtr = std::make_unique<TestStateMachineEngine>();
        auto& engine = *enginePtr;
        StateMachine machine{ std::move(enginePtr) };
        size_t callbacks = 0;
        engine.pfnFlushToTerminal = [&]() {
            VERIFY_IS_TRUE(machine.IsProcessingLastCharacter());
            return machine.FlushToTerminal();
        };
        machine.OnCsiComplete([&]() {
            ++callbacks;
            machine.ProcessString(L"callback");
        });
        machine.ProcessString(sequence.substr(0, split));
        machine.ProcessString(sequence.substr(split));
        machine.ProcessString(L"tail");

        VERIFY_ARE_EQUAL(sequence, std::wstring_view{ engine.passedThrough });
        VERIFY_ARE_EQUAL(L"callbacktail", engine.printed);
        VERIFY_ARE_EQUAL(size_t{ 1 }, callbacks);
    }
}

void StateMachineTest::DcsDataStringsReceivedByHandler()
{
    BEGIN_TEST_METHOD_PROPERTIES()
        TEST_METHOD_PROPERTY(L"Data:terminatorType", L"{ 0, 1, 2, 3 }")
    END_TEST_METHOD_PROPERTIES()

    size_t terminatorType;
    VERIFY_SUCCEEDED(TestData::TryGetValue(L"terminatorType", terminatorType));

    auto enginePtr{ std::make_unique<TestStateMachineEngine>() };
    // this dance is required because StateMachine presumes to take ownership of its engine.
    auto& engine{ *enginePtr.get() };
    StateMachine machine{ std::move(enginePtr) };

    uint64_t expectedCsiId = 0;
    std::wstring expectedExecuted = L"";

    std::wstring terminatorString;
    switch (terminatorType)
    {
    case 0:
        Log::Comment(L"Data string terminated with ST");
        terminatorString = L"\033\\";
        break;
    case 1:
        Log::Comment(L"Data string terminated with CSI sequence");
        terminatorString = L"\033[m";
        expectedCsiId = VTID(L'm');
        break;
    case 2:
        Log::Comment(L"Data string terminated with CAN");
        terminatorString = L"\030";
        expectedExecuted = L"\030";
        break;
    case 3:
        Log::Comment(L"Data string terminated with SUB");
        terminatorString = L"\032";
        expectedExecuted = L"\032";
        break;
    }

    // Output a DCS sequence terminated with the current test string
    machine.ProcessString(L"\033P1;2;3|data string");
    machine.ProcessString(terminatorString);
    machine.ProcessString(L"printed text");

    // Verify the sequence ID and parameters are received.
    VERIFY_ARE_EQUAL(VTID("|"), engine.dcsId);
    VERIFY_ARE_EQUAL(std::vector<size_t>({ 1, 2, 3 }), engine.dcsParams);

    // Verify that the data string is received (ESC terminated).
    VERIFY_ARE_EQUAL(L"data string\033", engine.dcsDataString);

    // Verify the characters following the sequence are printed.
    VERIFY_ARE_EQUAL(L"printed text", engine.printed);

    // Verify the CSI sequence was received (if expected).
    VERIFY_ARE_EQUAL(expectedCsiId, engine.csiId);

    // Verify the control characters were executed (if expected).
    VERIFY_ARE_EQUAL(expectedExecuted, engine.executed);
}

void StateMachineTest::ApcDataStringsReceivedByHandler()
{
    BEGIN_TEST_METHOD_PROPERTIES()
        TEST_METHOD_PROPERTY(L"Data:terminatorType", L"{ 0, 1, 2, 3 }")
    END_TEST_METHOD_PROPERTIES()

    size_t terminatorType;
    VERIFY_SUCCEEDED(TestData::TryGetValue(L"terminatorType", terminatorType));

    auto enginePtr{ std::make_unique<TestStateMachineEngine>() };
    // this dance is required because StateMachine presumes to take ownership of its engine.
    auto& engine{ *enginePtr.get() };
    StateMachine machine{ std::move(enginePtr) };

    uint64_t expectedCsiId = 0;
    std::wstring expectedExecuted = L"";
    // Unlike DCS, an APC handler is told how the string ended, so it can
    // distinguish "commit what you have" from "throw it away".
    std::wstring expectedFinalCharacter = L"\033";

    std::wstring terminatorString;
    switch (terminatorType)
    {
    case 0:
        Log::Comment(L"Data string terminated with ST");
        terminatorString = L"\033\\";
        break;
    case 1:
        Log::Comment(L"Data string terminated with CSI sequence");
        terminatorString = L"\033[m";
        expectedCsiId = VTID(L'm');
        break;
    case 2:
        Log::Comment(L"Data string cancelled with CAN");
        terminatorString = L"\030";
        expectedExecuted = L"\030";
        expectedFinalCharacter = L"\030";
        break;
    case 3:
        Log::Comment(L"Data string cancelled with SUB");
        terminatorString = L"\032";
        expectedExecuted = L"\032";
        expectedFinalCharacter = L"\030";
        break;
    }

    // Output an APC sequence terminated with the current test string
    machine.ProcessString(L"\033_Gdata string");
    machine.ProcessString(terminatorString);
    machine.ProcessString(L"printed text");

    // Verify the application identifier is received.
    VERIFY_ARE_EQUAL(VTID("G"), engine.apcId);

    // Verify that the data string is received, along with the character that
    // ended it. Note the identifier is not repeated in the data.
    VERIFY_ARE_EQUAL(L"data string" + expectedFinalCharacter, engine.apcDataString);

    // Verify the characters following the sequence are printed.
    VERIFY_ARE_EQUAL(L"printed text", engine.printed);

    // Verify the CSI sequence was received (if expected).
    VERIFY_ARE_EQUAL(expectedCsiId, engine.csiId);

    // Verify the control characters were executed (if expected).
    VERIFY_ARE_EQUAL(expectedExecuted, engine.executed);
}

void StateMachineTest::ApcIdentifiersAreRoutedToTheEngine()
{
    auto enginePtr{ std::make_unique<TestStateMachineEngine>() };
    auto& engine{ *enginePtr.get() };
    StateMachine machine{ std::move(enginePtr) };

    // The character after the APC introducer names the application the string
    // is addressed to, in the same way a DCS is identified by its final byte.
    // Two different applications must not be confused for each other.
    machine.ProcessString(L"\033_Gfirst\033\\");
    VERIFY_ARE_EQUAL(VTID("G"), engine.apcId);
    VERIFY_ARE_EQUAL(L"first\033", engine.apcDataString);

    machine.ProcessString(L"\033_Qsecond\033\\");
    VERIFY_ARE_EQUAL(VTID("Q"), engine.apcId);
    VERIFY_ARE_EQUAL(L"second\033", engine.apcDataString);

    VERIFY_ARE_EQUAL(size_t{ 2 }, engine.apcDispatchCount);
    VERIFY_ARE_EQUAL(L"", engine.printed);
}

void StateMachineTest::ApcHandlerRejectionBehavior()
{
    // A handler can bail out of a string in two ways, and they report different
    // things back to the app. Declining outright leaves the sequence unclaimed -
    // an unknown sequence, just as before APC was dispatched at all. Claiming and
    // then stopping early keeps ownership, so nothing is reported.
    {
        auto enginePtr{ std::make_unique<TestStateMachineEngine>() };
        auto& engine{ *enginePtr.get() };
        StateMachine machine{ std::move(enginePtr) };

        // An engine that doesn't recognise the application returns no handler. The
        // string then behaves exactly as it did before APC was dispatched at all:
        // swallowed up to its terminator, with nothing printed.
        engine.apcAccepted = false;
        machine.ProcessString(L"\033_Zdata string\033\\printed text");

        VERIFY_ARE_EQUAL(VTID("Z"), engine.apcId);
        VERIFY_ARE_EQUAL(size_t{ 1 }, engine.apcDispatchCount);
        VERIFY_ARE_EQUAL(L"", engine.apcDataString);
        VERIFY_ARE_EQUAL(L"printed text", engine.printed);
        // Nobody claimed it, so it really was an unknown sequence - the same thing
        // that was reported before APC strings were dispatched at all.
        VERIFY_ARE_EQUAL(size_t{ 1 }, engine.unknownSequenceCount);

        // And the parser is genuinely back in a good state afterwards.
        engine.apcAccepted = true;
        machine.ProcessString(L"\033_Gagain\033\\");
        VERIFY_ARE_EQUAL(VTID("G"), engine.apcId);
        VERIFY_ARE_EQUAL(L"again\033", engine.apcDataString);
    }

    {
        auto enginePtr{ std::make_unique<TestStateMachineEngine>() };
        auto& engine{ *enginePtr.get() };
        StateMachine machine{ std::move(enginePtr) };

        // A handler that returns false has given up on the rest of the string. It
        // must not be called again, and the remainder must not reach the screen.
        engine.apcAcceptLimit = 4;
        machine.ProcessString(L"\033_Gdata string\033\\printed text");

        VERIFY_ARE_EQUAL(L"data", engine.apcDataString);
        VERIFY_ARE_EQUAL(L"printed text", engine.printed);
        // The string was recognised and claimed, so it is not an unknown sequence.
        // Reporting one would tell conhost its cursor position may be wrong and
        // force a needless ConPTY resync.
        VERIFY_ARE_EQUAL(size_t{ 0 }, engine.unknownSequenceCount);
    }
}

void StateMachineTest::ApcDataStringSplitAcrossWrites()
{
    auto enginePtr{ std::make_unique<TestStateMachineEngine>() };
    auto& engine{ *enginePtr.get() };
    StateMachine machine{ std::move(enginePtr) };

    // A payload can be arbitrarily long, so it arrives across several writes.
    // Each one must reach the handler as it is received rather than being
    // buffered up in the state machine waiting for a terminator.
    machine.ProcessString(L"\033_Gdata");
    VERIFY_ARE_EQUAL(VTID("G"), engine.apcId);
    VERIFY_ARE_EQUAL(L"data", engine.apcDataString);

    machine.ProcessString(L" and more");
    VERIFY_ARE_EQUAL(L"data and more", engine.apcDataString);

    machine.ProcessString(L"\033\\printed text");
    VERIFY_ARE_EQUAL(L"data and more\033", engine.apcDataString);

    VERIFY_ARE_EQUAL(size_t{ 1 }, engine.apcDispatchCount);
    VERIFY_ARE_EQUAL(L"printed text", engine.printed);
}

void StateMachineTest::ApcDataStringIsOpaqueToTheParser()
{
    auto enginePtr{ std::make_unique<TestStateMachineEngine>() };
    auto& engine{ *enginePtr.get() };
    StateMachine machine{ std::move(enginePtr) };

    // An APC string is application data in an encoding only its handler knows.
    // The parser must not filter it down to what looks like text: a handler that
    // is silently handed a shortened string cannot tell a malformed payload from
    // one that was never sent, and will report the wrong thing back to the app.
    machine.ProcessString(L"\033_Gok\u00FF\u2603\uFFFD\x7Fdone\033\\");
    VERIFY_ARE_EQUAL(VTID("G"), engine.apcId);
    VERIFY_ARE_EQUAL(L"ok\u00FF\u2603\uFFFD\x7Fdone\033", engine.apcDataString);
    VERIFY_ARE_EQUAL(size_t{ 1 }, engine.apcDispatchCount);
}

void StateMachineTest::ApcEntryRoutingBehavior()
{
    // ApcEntry only routes once it has an identifier byte to route on. With none
    // at all the string is dropped; a control character can't name an application
    // either, so it's skipped while we wait for one that can - the same thing
    // DcsEntry does with them.
    {
        auto enginePtr{ std::make_unique<TestStateMachineEngine>() };
        auto& engine{ *enginePtr.get() };
        StateMachine machine{ std::move(enginePtr) };

        // There is nothing to route on, so no engine is asked, and the string is
        // dropped when its terminator arrives.
        machine.ProcessString(L"\033_\033\\printed text");

        VERIFY_ARE_EQUAL(size_t{ 0 }, engine.apcDispatchCount);
        VERIFY_ARE_EQUAL(L"printed text", engine.printed);
    }

    {
        auto enginePtr{ std::make_unique<TestStateMachineEngine>() };
        auto& engine{ *enginePtr.get() };
        StateMachine machine{ std::move(enginePtr) };

        // The control characters are skipped while we wait for an identifier that
        // can name an application, then routing proceeds as normal.
        machine.ProcessString(L"\033_\a\177Gdata string\033\\");

        VERIFY_ARE_EQUAL(VTID("G"), engine.apcId);
        VERIFY_ARE_EQUAL(size_t{ 1 }, engine.apcDispatchCount);
        VERIFY_ARE_EQUAL(L"data string\033", engine.apcDataString);
        VERIFY_ARE_EQUAL(L"", engine.printed);
        VERIFY_ARE_EQUAL(L"", engine.executed);
    }
}

void StateMachineTest::VtParameterSubspanTest()
{
    const auto parameterList = std::vector<VTParameter>{ 12, 34, 56, 78 };
    const auto parameterSpan = VTParameters{ parameterList.data(), parameterList.size() };

    {
        Log::Comment(L"Subspan from 0 gives all the parameters");
        const auto subspan = parameterSpan.subspan(0);
        VERIFY_ARE_EQUAL(4u, subspan.size());
        VERIFY_ARE_EQUAL(12, subspan.at(0));
        VERIFY_ARE_EQUAL(34, subspan.at(1));
        VERIFY_ARE_EQUAL(56, subspan.at(2));
        VERIFY_ARE_EQUAL(78, subspan.at(3));
    }
    {
        Log::Comment(L"Subspan from 2 gives the last 2 parameters");
        const auto subspan = parameterSpan.subspan(2);
        VERIFY_ARE_EQUAL(2u, subspan.size());
        VERIFY_ARE_EQUAL(56, subspan.at(0));
        VERIFY_ARE_EQUAL(78, subspan.at(1));
    }
    {
        Log::Comment(L"Subspan at the end of the range gives 1 omitted value");
        const auto subspan = parameterSpan.subspan(4);
        VERIFY_ARE_EQUAL(1u, subspan.size());
        VERIFY_IS_FALSE(subspan.at(0).has_value());
    }
    {
        Log::Comment(L"Subspan past the end of the range gives 1 omitted value");
        const auto subspan = parameterSpan.subspan(6);
        VERIFY_ARE_EQUAL(1u, subspan.size());
        VERIFY_IS_FALSE(subspan.at(0).has_value());
    }
}

void StateMachineTest::CrLfPairIsExecutedAsOneDispatch()
{
    struct Case
    {
        std::wstring_view input;
        bool handled;
        std::wstring_view printed;
        std::wstring_view executed;
        size_t pairs;
    };
    static constexpr Case cases[] = {
        { L"ab\r\ncd", true, L"abcd", L"", 1 },
        { L"ab\r\ncd", false, L"abcd", L"\r\n", 1 },
        { L"\r\n\r\n", true, L"", L"", 2 },
        { L"\r\r\n", true, L"", L"\r", 1 },
        { L"\n\r", true, L"", L"\n\r", 0 },
        { L"a\r", true, L"a", L"\r", 0 },
        { L"\r\x1b[m\n", true, L"", L"\r\n", 0 },
        { L"\x1b[1m\r\nx", true, L"x", L"", 1 },
    };
    for (const auto& c : cases)
    {
        auto enginePtr = std::make_unique<TestStateMachineEngine>();
        auto& engine = *enginePtr;
        engine.crlfHandled = c.handled;
        StateMachine machine{ std::move(enginePtr) };
        machine.ProcessString(c.input);
        VERIFY_ARE_EQUAL(c.printed, std::wstring_view{ engine.printed });
        VERIFY_ARE_EQUAL(c.executed, std::wstring_view{ engine.executed });
        VERIFY_ARE_EQUAL(c.pairs, engine.crlfCount);
    }

    {
        Log::Comment(L"A pair split across writes is executed separately");
        auto enginePtr = std::make_unique<TestStateMachineEngine>();
        auto& engine = *enginePtr;
        engine.crlfHandled = true;
        StateMachine machine{ std::move(enginePtr) };
        machine.ProcessString(L"a\r");
        machine.ProcessString(L"\nb");
        VERIFY_ARE_EQUAL(L"ab", engine.printed);
        VERIFY_ARE_EQUAL(L"\r\n", engine.executed);
        VERIFY_ARE_EQUAL(0u, engine.crlfCount);
    }
    {
        Log::Comment(L"The engine sees the LF's last-character state");
        auto enginePtr = std::make_unique<TestStateMachineEngine>();
        auto& engine = *enginePtr;
        engine.crlfHandled = true;
        StateMachine machine{ std::move(enginePtr) };
        std::vector<bool> lastCharacter;
        engine.onCrLf = [&]() { lastCharacter.push_back(machine.IsProcessingLastCharacter()); };
        machine.ProcessString(L"\r\nx\r\n");
        VERIFY_ARE_EQUAL(2u, lastCharacter.size());
        VERIFY_IS_FALSE(lastCharacter[0]);
        VERIFY_IS_TRUE(lastCharacter[1]);
    }
    {
        Log::Comment(L"An exception consumes the pair and parsing continues");
        auto enginePtr = std::make_unique<TestStateMachineEngine>();
        auto& engine = *enginePtr;
        engine.crlfThrows = true;
        StateMachine machine{ std::move(enginePtr) };
        machine.ProcessString(L"a\r\nb");
        VERIFY_ARE_EQUAL(L"ab", engine.printed);
        VERIFY_ARE_EQUAL(L"", engine.executed);
        VERIFY_ARE_EQUAL(1u, engine.crlfCount);
    }
    {
        Log::Comment(L"An input engine never fuses");
        auto enginePtr = std::make_unique<TestStateMachineEngine>();
        auto& engine = *enginePtr;
        engine.crlfHandled = true;
        StateMachine machine{ std::move(enginePtr), true };
        machine.ProcessString(L"a\r\nb");
        VERIFY_ARE_EQUAL(0u, engine.crlfCount);
    }
}

void StateMachineTest::CsiFinalDispatchMatchesCharacterwiseProcessing()
{
    static constexpr std::wstring_view inputs[] = {
        L"\x1b[5H",
        L"\x1b[5;10Hx",
        L"\x1b[?25hy",
        L"\x1b[0c",
        L"\x1b[>1;2cz",
        L"\x1b[1:2mw",
        L"\x1b[5 qv",
        L"\x1b[12\x18u",
        L"\x1b[1\x1a;2Ht",
        L"\x1b[3\r;4Hs",
        L"\x1b[1\x1b[2Jr",
        L"\x1b[1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19;20;21;22;23;24;25;26;27;28;29;30;31;32;33;34mq",
        L"\x1b[!p",
        L"a\x1b[Kb\x1b[2Ac\x1b[3;5Hd\x1b[m\x1b[3be",
    };
    // Reference: ProcessCharacter one character at a time, which never takes a ProcessString fast path. (A
    // one-character ProcessString still dispatches a CSI final byte through the fast path, so it is a candidate.)
    enum class Feed
    {
        Reference,
        Whole,
        OneCharStrings,
    };
    const auto run = [](const std::wstring_view input, const Feed feed) {
        auto enginePtr = std::make_unique<TestStateMachineEngine>();
        auto& engine = *enginePtr;
        StateMachine machine{ std::move(enginePtr) };
        machine.OnCsiComplete([&]() { engine.eventLog += L"<cb>"; });
        switch (feed)
        {
        case Feed::Reference:
            for (const auto& ch : input)
            {
                machine.ProcessCharacter(ch);
            }
            break;
        case Feed::Whole:
            machine.ProcessString(input);
            break;
        case Feed::OneCharStrings:
            for (const auto& ch : input)
            {
                machine.ProcessString({ &ch, 1 });
            }
            break;
        }
        return engine.eventLog;
    };
    for (const auto input : inputs)
    {
        const auto reference = run(input, Feed::Reference);
        VERIFY_ARE_EQUAL(reference, run(input, Feed::Whole));
        VERIFY_ARE_EQUAL(reference, run(input, Feed::OneCharStrings));
    }

    // OnCsiComplete is one-shot: it fires for the first CSI completed after registration.
    {
        Log::Comment(L"A final byte in the middle of a write is not the last character");
        StateMachine machine{ std::make_unique<TestStateMachineEngine>() };
        std::vector<bool> lastCharacter;
        machine.OnCsiComplete([&]() { lastCharacter.push_back(machine.IsProcessingLastCharacter()); });
        machine.ProcessString(L"\x1b[5H\x1b[5;10H");
        VERIFY_ARE_EQUAL(1u, lastCharacter.size());
        VERIFY_IS_FALSE(lastCharacter[0]);
    }
    {
        Log::Comment(L"A final byte at the end of a write is the last character");
        StateMachine machine{ std::make_unique<TestStateMachineEngine>() };
        std::vector<bool> lastCharacter;
        machine.ProcessString(L"\x1b[5H");
        machine.OnCsiComplete([&]() { lastCharacter.push_back(machine.IsProcessingLastCharacter()); });
        machine.ProcessString(L"\x1b[5;10H");
        VERIFY_ARE_EQUAL(1u, lastCharacter.size());
        VERIFY_IS_TRUE(lastCharacter[0]);
    }
}

void StateMachineTest::CsiEntryFastPathMatchesSplitProcessing()
{
    // ProcessString enters CSI from ground with a fused fast path when ESC [ is in one string, and seeds the first
    // parameter or dispatches a parameterless final right there. Feeding the same text in one-character strings never
    // takes that entry (it needs ESC and [ together), so it is the reference. Everything the engine sees, and the
    // parser state left behind, must be identical for the whole string and for any other split.
    std::vector<std::wstring> corpus{
        L"\x1b[",
        L"a\x1b[",
        L"\x1b[5H",
        L"\x1b[;5H",
        L"\x1b[;",
        L"\x1b[5",
        L"\x1b[:5m",
        L"\x1b[?25h\x1b[?25l",
        L"\x1b[<0;10;20M",
        L"\x1b[=1c",
        L"\x1b[>0c",
        L"\x1b[ q\x1b[!p\x1b[$p",
        L"\x1b[\x08m\x1b[\x18m\x1b[\x1a;2H\x1b[\x1b[1m\x1b[\x7f;2H",
        L"\x1b[m\x1b[H\x1b[@\x1b[~\x1b[`",
        L"\x1b[\xD83D\xDE00",
        L"\x1b[\xD83D",
        L"\x1b[1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19;20;21;22;23;24;25;26;27;28;29;30;31;32;33;34;35;36;37;38;39;40m",
        L"\x1b[;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;H",
        L"\x1b[99999999999;70000H\x1b[65535;65536H\x1b[0065535m",
        L"\x1b[38:2:1:2:3m\x1b[4:3;38:5:1:2:3:4:5:6:7:8m\x1b[1::2;:3m",
        L"\x1b[1;1H\x1b[2J\x1b[K\x1b[0;1;31m\x1b[1K\x1b[0J\x1b[3;7r",
        L"\x1b[;H\x1b[;;m\x1b[0m\x1b[m",
        L"ab\r\ncd\x1b[5;10Hef\x1b[mgh\r\n",
    };

    // ESC [ followed by every ASCII character, then by a few non-ASCII ones.
    for (wchar_t ch = 0; ch < 0x80; ch++)
    {
        corpus.push_back(std::wstring{ L"x\x1b[" } + ch + L"5;6Hy\x1b[" + ch);
    }
    for (const auto ch : { L'\x80', L'\xA0', L'\xD800', L'\xDBFF', L'\xDC00', L'\xFFFF' })
    {
        corpus.push_back(std::wstring{ L"x\x1b[" } + ch + L"5;6Hy");
    }

    // Random CSI-heavy text.
    std::mt19937 rng{ 0x0101u };
    const auto pick = [&](const int lo, const int hi) { return std::uniform_int_distribution<int>{ lo, hi }(rng); };
    const auto pickFrom = [&](const std::wstring_view choices) { return til::at(choices, static_cast<size_t>(pick(0, static_cast<int>(choices.size()) - 1))); };
    for (auto n = 0; n < 400; n++)
    {
        std::wstring text;
        const auto elements = pick(1, 25);
        for (auto e = 0; e < elements; e++)
        {
            switch (pick(0, 9))
            {
            case 0:
                for (auto k = pick(1, 5); k > 0; k--)
                {
                    text += pickFrom(L"abcxyz019[;:");
                }
                break;
            case 1:
                text += pick(0, 1) ? std::wstring{ L"\r\n" } : std::wstring{ pickFrom(L"\r\n\b\t\a") };
                break;
            case 7:
                text += pick(0, 1) ? std::wstring{ L"\x1b" } + pickFrom(L"78MDE=>c") : std::wstring{ L"\x1b(B" };
                break;
            case 8:
                text += pick(0, 1) ? L"\xD83D\xDE00" : L"\xD83D";
                break;
            case 9:
                text += L"\x1b[";
                text += static_cast<wchar_t>(pick(0, 0x7f));
                break;
            default:
            {
                text += L"\x1b[";
                if (pick(0, 5) == 0)
                {
                    text += pickFrom(L"?<=>");
                }
                const auto parameters = pick(0, 9) == 0 ? pick(30, 40) : pick(0, 4);
                for (auto k = 0; k < parameters; k++)
                {
                    if (k > 0)
                    {
                        text += pick(0, 5) == 0 ? L':' : L';';
                    }
                    switch (pick(0, 5))
                    {
                    case 0:
                        break;
                    case 1:
                        text += std::to_wstring(pick(0, 9));
                        break;
                    case 2:
                        text += std::to_wstring(pick(10, 99));
                        break;
                    case 3:
                        text += std::to_wstring(pick(0, 99999));
                        break;
                    case 4:
                        text += L"99999999999";
                        break;
                    default:
                        text += std::to_wstring(pick(1, 3));
                        break;
                    }
                }
                if (pick(0, 9) == 0)
                {
                    text += pickFrom(L" !$\x18\x1a\x7f\b\x1b");
                }
                text += pickFrom(L"HmJKABCDfrq@~`pt");
                break;
            }
            }
        }
        corpus.push_back(std::move(text));
    }

    const auto stateOf = [](const StateMachine& machine) {
        std::wstring out = L"state=" + std::to_wstring(static_cast<int>(machine._state)) + L" p=";
        for (const auto& parameter : machine._parameters)
        {
            out += ParameterForLog(parameter) + L',';
        }
        out += L" sp=";
        for (const auto& parameter : machine._subParameters)
        {
            out += ParameterForLog(parameter) + L',';
        }
        out += L" ranges=";
        for (const auto& [start, end] : machine._subParameterRanges)
        {
            out += std::to_wstring(start) + L'-' + std::to_wstring(end) + L',';
        }
        out += L" overflow=" + std::to_wstring(machine._parameterLimitOverflowed) + std::to_wstring(machine._subParameterLimitOverflowed);
        out += L" counter=" + std::to_wstring(machine._subParameterCounter);
        out += L" cached=" + (machine._cachedSequence ? L'"' + EscapeForLog(*machine._cachedSequence) + L'"' : std::wstring{ L"none" });
        return out;
    };

    // chunkSizes empty means the whole string at once; otherwise the sizes repeat until the input is consumed.
    const auto run = [&](const std::wstring_view input, const std::vector<size_t>& chunkSizes, const bool flush) {
        auto enginePtr = std::make_unique<RecordingStateMachineEngine>();
        auto& engine = *enginePtr;
        StateMachine machine{ std::move(enginePtr) };
        engine.probe = [&]() {
            // The last-character flag must describe the final byte being dispatched within the current string.
            const auto atEnd = machine._runOffset + machine._runSize == machine._currentString.size();
            std::wstring out = machine.IsProcessingLastCharacter() == atEnd ? L"" : L" LAST-CHARACTER-MISMATCH";
            out += L" overflow=" + std::to_wstring(machine._parameterLimitOverflowed) + std::to_wstring(machine._subParameterLimitOverflowed);
            return out;
        };
        if (flush)
        {
            engine.flush = [&]() { return machine.FlushToTerminal(); };
        }
        // OnCsiComplete is one-shot, so re-register on every completion to record all of them.
        std::function<void()> onCsiComplete;
        onCsiComplete = [&]() {
            engine.Record(L'c');
            machine.OnCsiComplete(onCsiComplete);
        };
        machine.OnCsiComplete(onCsiComplete);

        if (chunkSizes.empty())
        {
            machine.ProcessString(input);
        }
        else
        {
            size_t offset = 0;
            for (size_t k = 0; offset < input.size(); k++)
            {
                const auto size = (std::min)(til::at(chunkSizes, k % chunkSizes.size()), input.size() - offset);
                machine.ProcessString(input.substr(offset, size));
                offset += size;
            }
        }
        return engine.Joined() + L" # " + stateOf(machine);
    };

    size_t comparisons = 0;
    for (const auto& input : corpus)
    {
        std::vector<std::vector<size_t>> feeds;
        feeds.emplace_back();
        for (auto k = 0; k < 4; k++)
        {
            std::vector<size_t> sizes;
            for (auto s = 0; s < 8; s++)
            {
                sizes.push_back(static_cast<size_t>(pick(1, 7)));
            }
            feeds.push_back(std::move(sizes));
        }
        // Split right after every ESC [, so that the CSI entry state is carried into the next string.
        {
            std::vector<size_t> sizes;
            size_t last = 0;
            for (size_t pos = 0; pos + 1 < input.size(); pos++)
            {
                if (til::at(input, pos) == L'\x1b' && til::at(input, pos + 1) == L'[')
                {
                    sizes.push_back(pos + 2 - last);
                    last = pos + 2;
                }
            }
            if (!sizes.empty())
            {
                sizes.push_back(input.size() + 1);
                feeds.push_back(std::move(sizes));
            }
        }

        for (const auto flush : { false, true })
        {
            const auto reference = run(input, { 1 }, flush);
            for (const auto& sizes : feeds)
            {
                const auto actual = run(input, sizes, flush);
                comparisons++;
                constexpr std::wstring_view mismatch{ L"LAST-CHARACTER-MISMATCH" };
                if (actual != reference || actual.find(mismatch) != std::wstring::npos || reference.find(mismatch) != std::wstring::npos)
                {
                    std::wstring split;
                    for (const auto size : sizes)
                    {
                        split += std::to_wstring(size) + L',';
                    }
                    Log::Comment(NoThrowString().Format(L"input \"%s\" split {%s} flush %d", EscapeForLog(input).c_str(), split.c_str(), flush));
                    VERIFY_ARE_EQUAL(reference, actual);
                    VERIFY_IS_TRUE(actual.find(mismatch) == std::wstring::npos);
                    VERIFY_IS_TRUE(reference.find(mismatch) == std::wstring::npos);
                }
            }
        }
    }
    Log::Comment(NoThrowString().Format(L"%zu inputs, %zu comparisons", corpus.size(), comparisons));
}

void StateMachineTest::CsiEntryFastPathYieldsToCallbackInjection()
{
    // The CSI-complete callback may inject a string into the parser. If that leaves a sequence open, the rest of the
    // caller's string continues that sequence, exactly as when the final byte arrives on its own (the one-character
    // reference, which never takes the fused ESC [ entry). The cached partial sequence legitimately depends on the
    // split, so it is compared against the character-wise result for the whole string separately.
    struct Case
    {
        std::wstring_view input;
        std::wstring_view injection;
        std::wstring_view wholeCached; // empty = none
    };
    static constexpr Case cases[]{
        // Incomplete injection with remaining caller input: "31m" completes the injected CSI.
        { L"\x1b[m31mX", L"\x1b[", L"" },
        { L"a\x1b[Hb\x1b[2J", L"\x1b[", L"" },
        { L"\x1b[m[5HX", L"\x1b", L"" },
        { L"\x1b[m5", L"\x1b[", L"\x1b[\x1b[m5" },
        // Incomplete injection at the caller's end: the caller's run is kept and cached after the injected one.
        { L"\x1b[m", L"\x1b[", L"\x1b[\x1b[m" },
        { L"x\x1b[H", L"\x1b[1", L"\x1b[1\x1b[H" },
        // Completed injections.
        { L"\x1b[mA\x1b[2J", L"\x1b[1m", L"" },
        { L"\x1b[m", L"\x1b[1m", L"" },
    };

    const auto run = [](const Case& c, const std::vector<size_t>& chunkSizes, std::wstring* cached) {
        auto enginePtr = std::make_unique<RecordingStateMachineEngine>();
        auto& engine = *enginePtr;
        StateMachine machine{ std::move(enginePtr) };
        engine.probe = [&]() {
            const auto atEnd = machine._runOffset + machine._runSize == machine._currentString.size();
            return machine.IsProcessingLastCharacter() == atEnd ? std::wstring{} : std::wstring{ L" LAST-CHARACTER-MISMATCH" };
        };
        // One-shot: inject on the first CSI completion only.
        machine.OnCsiComplete([&]() {
            engine.Record(L'c');
            machine.ProcessString(c.injection);
        });
        if (chunkSizes.empty())
        {
            machine.ProcessString(c.input);
        }
        else
        {
            size_t offset = 0;
            for (size_t k = 0; offset < c.input.size(); k++)
            {
                const auto size = (std::min)(til::at(chunkSizes, k % chunkSizes.size()), c.input.size() - offset);
                machine.ProcessString(c.input.substr(offset, size));
                offset += size;
            }
        }
        if (cached)
        {
            *cached = machine._cachedSequence ? EscapeForLog(*machine._cachedSequence) : std::wstring{};
        }
        std::wstring out = engine.Joined() + L" # state=" + std::to_wstring(static_cast<int>(machine._state)) + L" p=";
        for (const auto& parameter : machine._parameters)
        {
            out += ParameterForLog(parameter) + L',';
        }
        return out;
    };

    for (const auto& c : cases)
    {
        const auto reference = run(c, { 1 }, nullptr);
        std::wstring cached;
        const auto whole = run(c, {}, &cached);
        Log::Comment(NoThrowString().Format(L"input \"%s\" injection \"%s\"", EscapeForLog(c.input).c_str(), EscapeForLog(c.injection).c_str()));
        VERIFY_ARE_EQUAL(reference, whole);
        VERIFY_ARE_EQUAL(EscapeForLog(c.wholeCached), cached);
        VERIFY_IS_TRUE(whole.find(L"LAST-CHARACTER-MISMATCH") == std::wstring::npos);
        for (const auto& sizes : std::vector<std::vector<size_t>>{ { 2 }, { 3 }, { 2, 1 }, { 3, 2 } })
        {
            VERIFY_ARE_EQUAL(reference, run(c, sizes, nullptr));
        }
    }
}
