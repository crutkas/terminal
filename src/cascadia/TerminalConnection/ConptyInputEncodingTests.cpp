// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

// Standalone: cl /nologo /std:c++20 /EHsc /O2 /I <WIL-include> ConptyInputEncodingTests.cpp
#include "ConptyInputEncoding.h"

#include <algorithm>
#include <cstdio>

using winrt::Microsoft::Terminal::TerminalConnection::implementation::EncodeConptyInput;
using namespace std::literals;

int main()
{
    std::string output;
    const auto inlineCapacity = output.capacity();
    if (EncodeConptyInput(L"\x1b[12;34R", output) != S_OK || output != "\x1b[12;34R" || output.capacity() != inlineCapacity)
    {
        std::puts("A cursor position reply should fit in the original buffer.");
        return 1;
    }

    std::wstring paste(64 * 1024, L'x');
    std::string expected(paste.size(), 'x');
    paste[42] = expected[42] = 0;
    if (EncodeConptyInput(paste, output) != S_OK || output != expected || output.capacity() > expected.capacity())
    {
        std::puts("An ASCII paste should need only the capacity of its wire bytes.");
        return 1;
    }

    std::string mixed;
    paste.back() = L'\u754c';
    expected.replace(expected.size() - 1, 1, "\xe7\x95\x8c");
    if (EncodeConptyInput(paste, mixed) != S_OK || mixed != expected || mixed.capacity() > expected.capacity())
    {
        std::puts("One non-ASCII character should not triple the capacity of a paste.");
        return 1;
    }

    // Move the same character to the start: the wire length still fits, but the suffix bound no longer does.
    std::rotate(paste.begin(), paste.end() - 1, paste.end());
    std::rotate(expected.begin(), expected.end() - 3, expected.end());
    const auto storage = mixed.data();
    if (EncodeConptyInput(paste, mixed) != S_OK || mixed != expected || mixed.data() != storage)
    {
        std::puts("A mixed paste that fits should reuse the existing buffer.");
        return 1;
    }

    if (EncodeConptyInput(L"\u00e9\0\xd800\U0001f600"sv, output) != S_OK || output != "\xc3\xa9\0\xef\xbf\xbd\xf0\x9f\x98\x80"sv ||
        EncodeConptyInput({}, output) != S_OK || !output.empty())
    {
        std::puts("Mixed UTF-16 or a subsequent empty write produced the wrong bytes.");
        return 1;
    }
}
