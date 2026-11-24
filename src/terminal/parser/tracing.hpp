// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

/*
Module Name:
- tracing.hpp

Abstract:
- This module is used for recording tracing/debugging information to the telemetry ETW channel
- The data is not automatically broadcast to telemetry backends.
- NOTE: Many functions in this file appear to be copy/pastes. This is because the TraceLog documentation warns
        to not be "cute" in trying to reduce its macro usages with variables as it can cause unexpected behavior.
*/

#pragma once

// Including TraceLogging essentials for the binary
#include <winmeta.h>
#include <TraceLoggingProvider.h>

TRACELOGGING_DECLARE_PROVIDER(g_hConsoleVirtTermParserEventTraceProvider);

namespace Microsoft::Console::VirtualTerminal
{
    class ParserTracing sealed
    {
    public:
        // NOTE: This code uses
        //   (_In_z_ const wchar_t* name)
        // as arguments instead of the more modern std::wstring_view
        // for performance reasons.
        //
        // Passing structures larger than the register size is very expensive
        // due to Microsoft's x64 calling convention. We could reduce the
        // overhead by passing the string-view by reference, but this forces us
        // to allocate the parameters as static string-views on the data
        // segment of our binary. I've found that passing them as classic
        // C-strings is more ergonomic instead and fits the need for
        // high performance in this particular code.

        //
        // The parser calls these for nearly every action, state change and dispatch.
        // The public wrappers test the provider's enable state inline (the same test
        // TraceLoggingWrite performs internally) so that the common no-listener case
        // doesn't pay for an out-of-line call per action. The emitted events are unchanged.

        bool IsEnabled() const noexcept
        {
            return TraceLoggingProviderEnabled(g_hConsoleVirtTermParserEventTraceProvider, WINEVENT_LEVEL_VERBOSE, TIL_KEYWORD_TRACE);
        }

        void TraceStateChange(_In_z_ const wchar_t* name) const noexcept
        {
            if (IsEnabled()) [[unlikely]]
            {
                _TraceStateChange(name);
            }
        }
        void TraceOnAction(_In_z_ const wchar_t* name) const noexcept
        {
            if (IsEnabled()) [[unlikely]]
            {
                _TraceOnAction(name);
            }
        }
        void TraceOnExecute(const wchar_t wch) const noexcept
        {
            if (IsEnabled()) [[unlikely]]
            {
                _TraceOnExecute(wch);
            }
        }
        void TraceOnExecuteFromEscape(const wchar_t wch) const noexcept
        {
            if (IsEnabled()) [[unlikely]]
            {
                _TraceOnExecuteFromEscape(wch);
            }
        }
        void TraceOnEvent(_In_z_ const wchar_t* name) const noexcept
        {
            if (IsEnabled()) [[unlikely]]
            {
                _TraceOnEvent(name);
            }
        }
        void TraceCharInput(const wchar_t wch)
        {
            if (IsEnabled()) [[unlikely]]
            {
                _TraceCharInput(wch);
            }
        }
        void AddSequenceTrace(const wchar_t wch)
        {
            if (IsEnabled()) [[unlikely]]
            {
                _sequenceTrace.push_back(wch);
            }
        }
        void DispatchSequenceTrace(const bool fSuccess) noexcept
        {
            if (IsEnabled()) [[unlikely]]
            {
                _DispatchSequenceTrace(fSuccess);
            }
            else
            {
                ClearSequenceTrace();
            }
        }
        void ClearSequenceTrace() noexcept
        {
            _sequenceTrace.clear();
        }
        void DispatchPrintRunTrace(const std::wstring_view& string) const
        {
            if (IsEnabled()) [[unlikely]]
            {
                _DispatchPrintRunTrace(string);
            }
        }

    private:
        void _TraceStateChange(_In_z_ const wchar_t* name) const noexcept;
        void _TraceOnAction(_In_z_ const wchar_t* name) const noexcept;
        void _TraceOnExecute(const wchar_t wch) const noexcept;
        void _TraceOnExecuteFromEscape(const wchar_t wch) const noexcept;
        void _TraceOnEvent(_In_z_ const wchar_t* name) const noexcept;
        void _TraceCharInput(const wchar_t wch);
        void _DispatchSequenceTrace(const bool fSuccess) noexcept;
        void _DispatchPrintRunTrace(const std::wstring_view& string) const;

        std::wstring _sequenceTrace;
    };
}
