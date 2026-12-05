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

        const auto length = static_cast<int>(input.size());
        auto capacity = length;
        const auto firstNonAscii = std::find_if(input.begin(), input.end(), [](wchar_t ch) { return ch > 0x7f; });
        if (firstNonAscii != input.end())
        {
            const auto suffixLength = static_cast<int>(input.end() - firstNonAscii);
            capacity += 2 * suffixLength; // Only the suffix may need up to three bytes per code unit.
            if (static_cast<size_t>(capacity) > output.capacity())
            {
                // Measure before growing the reusable buffer. The ASCII prefix already has a known byte count.
                const auto suffixBytes = WideCharToMultiByte(CP_UTF8, 0, &*firstNonAscii, suffixLength, nullptr, 0, nullptr, nullptr);
                if (!suffixBytes)
                {
                    return E_UNEXPECTED;
                }
                capacity = (length - suffixLength) + suffixBytes;
            }
        }

        output.resize(capacity);
        const auto written = WideCharToMultiByte(CP_UTF8, 0, input.data(), length, output.data(), capacity, nullptr, nullptr);
        output.resize(written);
        return written ? S_OK : E_UNEXPECTED;
    }
    CATCH_RETURN()
}
