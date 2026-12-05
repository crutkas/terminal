// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <algorithm>
#include <climits>
#include <string>
#include <string_view>
#include <windows.h>
#include <wil/result.h>

namespace winrt::Microsoft::Terminal::TerminalConnection::implementation
{
    [[nodiscard]] inline HRESULT EncodeConptyInput(std::wstring_view input, std::string& output) noexcept
    try
    {
        output.clear();
        if (input.empty())
        {
            return S_OK;
        }

        // Preserve til::u16u8's input limit even when the text would fit as ASCII.
        RETURN_HR_IF(E_ABORT, input.size() > INT_MAX / 3);

        const auto nonAscii = std::any_of(input.begin(), input.end(), [](wchar_t ch) { return ch > 0x7f; });
        const auto length = static_cast<int>(input.size());
        const auto capacity = nonAscii ? length * 3 : length;
        output.resize(capacity);
        const auto written = WideCharToMultiByte(CP_UTF8, 0, input.data(), length, output.data(), capacity, nullptr, nullptr);
        output.resize(written);
        return written ? S_OK : E_UNEXPECTED;
    }
    CATCH_RETURN()
}
