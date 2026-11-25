// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

/*
Module Name:
- stateMachine.hpp

Abstract:
- This declares the entire state machine for handling Virtual Terminal Sequences
- The design is based from the specifications at http://vt100.net
- The actual implementation of actions decoded by the StateMachine should be
  implemented in an IStateMachineEngine.
*/

#pragma once

#include "IStateMachineEngine.hpp"
#include "tracing.hpp"
#include <memory>

namespace Microsoft::Console::VirtualTerminal
{
    // The DEC STD 070 reference recommends supporting up to at least 16384
    // for parameter values. 65535 is what XTerm and VTE support.
    // GH#12977: We must use 65535 to properly parse win32-input-mode
    // sequences, which transmit the UTF-16 character value as a parameter.
    constexpr VTInt MAX_PARAMETER_VALUE = 65535;

    // The DEC STD 070 reference requires that a minimum of 16 parameter values
    // are supported, but most modern terminal emulators will allow around twice
    // that number.
    constexpr size_t MAX_PARAMETER_COUNT = 32;

    // Sub parameter limit for each parameter.
    constexpr size_t MAX_SUBPARAMETER_COUNT = 6;
    // we limit ourself to 256 sub parameters because we use bytes to store
    // the their indexes.
    static_assert(MAX_PARAMETER_COUNT * MAX_SUBPARAMETER_COUNT <= 256);

    // When we encounter something like a RIS (hard reset), ConPTY must re-enable
    // modes that it relies on (like the Win32 Input Mode). To do this, the VT
    // parser tells it the positions of any such relevant VT sequences.
    enum class InjectionType : size_t
    {
        RIS, // Focus Event Mode + Win32 Input Mode
        DECSET_FOCUS, // CSI ? 1004 h
        W32IM, // CSI ? 9001 h
        LNM, // Let the terminal handle newline translation

        Count,
    };

    struct Injection
    {
        InjectionType type;
        size_t offset;
    };

    class StateMachine final
    {
#ifdef UNIT_TESTING
        friend class OutputEngineTest;
        friend class InputEngineTest;
        friend class StateMachineTest;
#endif

    public:
        template<typename T>
        StateMachine(std::unique_ptr<T> engine) noexcept :
            StateMachine(std::move(engine), std::is_same_v<T, class InputStateMachineEngine>)
        {
        }
        StateMachine(std::unique_ptr<IStateMachineEngine> engine, const bool isEngineForInput) noexcept;

        enum class Mode : size_t
        {
            AcceptC1,
            Ansi,
        };

        void SetParserMode(const Mode mode, const bool enabled) noexcept;
        bool GetParserMode(const Mode mode) const noexcept;

        void ProcessCharacter(const wchar_t wch);
        void ProcessString(const std::wstring_view string);
        bool IsProcessingLastCharacter() const noexcept;
        // True between sequences (no partial ESC/CSI/OSC/DCS/... is pending).
        bool IsGround() const noexcept { return _state == VTStates::Ground; }

        void InjectSequence(InjectionType type);
        const til::small_vector<Injection, 8>& GetInjections() const noexcept;

        void OnCsiComplete(const std::function<void()> callback);
        void ResetState() noexcept;
        bool FlushToTerminal();

        const IStateMachineEngine& Engine() const noexcept;
        IStateMachineEngine& Engine() noexcept;

    private:
        void _ActionExecute(const wchar_t wch);
        bool _ActionExecuteCrLf();
        void _ActionExecuteFromEscape(const wchar_t wch);
        void _ActionPrint(const wchar_t wch);
        void _ActionPrintString(const std::wstring_view string);
        void _ActionEscDispatch(const wchar_t wch);
        void _ActionVt52EscDispatch(const wchar_t wch);
        void _ActionCollect(const wchar_t wch) noexcept;
        void _ActionParam(const wchar_t wch);
        void _ActionSubParam(const wchar_t wch);
        void _ActionCsiDispatch(const wchar_t wch);
        void _ActionOscParam(const wchar_t wch) noexcept;
        void _ActionOscPut(const wchar_t wch);
        void _ActionOscDispatch();
        void _ActionSs3Dispatch(const wchar_t wch);
        void _ActionDcsDispatch(const wchar_t wch);
        void _ActionApcDispatch(const wchar_t wch);

        void _ActionClear() noexcept;
        void _ActionIgnore() noexcept;
        void _ActionInterrupt(const bool terminated);

        void _EnterGround() noexcept;
        void _EnterEscape() noexcept;
        void _EnterEscapeIntermediate() noexcept;
        void _EnterCsiEntry() noexcept;
        void _EnterCsiParam() noexcept;
        void _EnterCsiSubParam() noexcept;
        void _EnterCsiIgnore() noexcept;
        void _EnterCsiIntermediate() noexcept;
        void _EnterOscParam() noexcept;
        void _EnterOscString() noexcept;
        void _EnterOscTermination() noexcept;
        void _EnterSs3Entry() noexcept;
        void _EnterSs3Param() noexcept;
        void _EnterVt52Param() noexcept;
        void _EnterDcsEntry() noexcept;
        void _EnterDcsParam() noexcept;
        void _EnterDcsIgnore() noexcept;
        void _EnterDcsIntermediate() noexcept;
        void _EnterDcsPassThrough() noexcept;
        void _EnterSosPmString(const bool preserveCachedSequence) noexcept;
        void _EnterApcEntry(const bool preserveCachedSequence) noexcept;
        void _EnterApcPassThrough() noexcept;
        void _EnterApcIgnore() noexcept;

        void _EventGround(const wchar_t wch);
        void _EventEscape(const wchar_t wch);
        void _EventEscapeIntermediate(const wchar_t wch);
        void _EventCsiEntry(const wchar_t wch);
        void _EventCsiIntermediate(const wchar_t wch);
        void _EventCsiIgnore(const wchar_t wch);
        void _EventCsiParam(const wchar_t wch);
        void _EventCsiSubParam(const wchar_t wch);
        void _EventOscParam(const wchar_t wch);
        void _EventOscString(const wchar_t wch);
        void _EventOscTermination(const wchar_t wch);
        void _EventSs3Entry(const wchar_t wch);
        void _EventSs3Param(const wchar_t wch);
        void _EventVt52Param(const wchar_t wch);
        void _EventDcsEntry(const wchar_t wch);
        void _EventDcsIgnore() noexcept;
        void _EventDcsIntermediate(const wchar_t wch);
        void _EventDcsParam(const wchar_t wch);
        void _EventDcsPassThrough(const wchar_t wch);
        void _EventSosPmString(const wchar_t wch) noexcept;
        void _EventApcEntry(const wchar_t wch);
        void _EventApcPassThrough(const wchar_t wch);
        void _EventApcIgnore() noexcept;

        void _AccumulateTo(const wchar_t wch, VTInt& value) noexcept;

        template<typename TLambda>
        bool _SafeExecute(TLambda&& lambda);

        void _ExecuteCsiCompleteCallback();

        enum class VTStates
        {
            Ground,
            Escape,
            EscapeIntermediate,
            CsiEntry,
            CsiIntermediate,
            CsiIgnore,
            CsiParam,
            CsiSubParam,
            OscParam,
            OscString,
            OscTermination,
            Ss3Entry,
            Ss3Param,
            Vt52Param,
            DcsEntry,
            DcsIgnore,
            DcsIntermediate,
            DcsParam,
            DcsPassThrough,
            SosPmString,
            ApcEntry,
            ApcPassThrough,
            ApcIgnore
        };

        Microsoft::Console::VirtualTerminal::ParserTracing _trace;

        std::unique_ptr<IStateMachineEngine> _engine;
        const bool _isEngineForInput;

        VTStates _state;

        til::enumset<Mode> _parserMode{ Mode::Ansi };

        std::wstring_view _currentString;
        size_t _runOffset;
        size_t _runSize;

        // Construct current run.
        //
        // Note: We intentionally use this method to create the run lazily for better performance.
        //       You may find the usage of offset & size unsafe, but under heavy load it shows noticeable performance benefit.
        std::wstring_view _CurrentRun() const
        {
            return _currentString.substr(_runOffset, _runSize);
        }

        // Fixed-capacity inline parameter storage. Every push_back site is
        // bounded by MAX_PARAMETER_COUNT, so no per-sequence allocation or
        // vector growth checks are needed on the hot CSI path.
        class ParameterStore
        {
        public:
            constexpr bool empty() const noexcept { return _size == 0; }
            constexpr size_t size() const noexcept { return _size; }
            constexpr const VTParameter* data() const noexcept { return _data.data(); }
            constexpr VTParameter& back() noexcept { return til::at(_data, _size - 1); }
            constexpr const VTParameter& at(const size_t index) const { return _data.at(index < _size ? index : _data.size()); }
            constexpr const VTParameter* begin() const noexcept { return _data.data(); }
            constexpr const VTParameter* end() const noexcept { return _data.data() + _size; }
            constexpr void clear() noexcept { _size = 0; }
            constexpr void push_back(const VTParameter param) noexcept
            {
                if (_size < _data.size())
                {
                    til::at(_data, _size++) = param;
                }
            }
            constexpr operator std::span<const VTParameter>() const noexcept { return { _data.data(), _size }; }

        private:
            std::array<VTParameter, MAX_PARAMETER_COUNT> _data;
            size_t _size = 0;
        };

        VTIDBuilder _identifier;
        bool _parameterLimitOverflowed;
        std::vector<VTParameter> _subParameters;
        std::vector<std::pair<BYTE /*range start*/, BYTE /*range end*/>> _subParameterRanges;
        bool _subParameterLimitOverflowed;
        BYTE _subParameterCounter;

        std::wstring _oscString;
        VTInt _oscParameter;

        IStateMachineEngine::StringHandler _dcsStringHandler;
        IStateMachineEngine::StringHandler _apcStringHandler;

        std::optional<std::wstring> _cachedSequence;
        til::small_vector<Injection, 8> _injections;

        // This is tracked per state machine instance so that separate calls to Process*
        //   can start and finish a sequence.
        bool _processingLastCharacter;

        std::function<void()> _onCsiCompleteCallback;

        // Kept last so that the inline storage doesn't push the hot
        // ground-state members above onto additional cache lines.
        ParameterStore _parameters;
    };
}
