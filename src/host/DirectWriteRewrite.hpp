// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

// In-process direct-write prototype (GH#14000): the two text steps of WriteCharsDirect that don't touch console
// state, kept in a standalone header so DirectWriteRewriteTests.cpp tests the exact code the product runs.
#pragma once

#include <cstddef>
#include <cwchar>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A tier 1 sequence for the terminal only, inserted before text[offset]. Offsets are nondecreasing and <= text size.
struct DirectInjection
{
    size_t offset;
    std::wstring_view sequence;
};

// Tier 1 scan, skipped when the classifier proved text quiet for the scanner (ESC-free, or since .100 only
// allowlisted sequences, see DirectWriteClassifier::ScanQuiet) and the scanner is in ground: it would stay in ground
// and report nothing.
template<typename Scanner, typename F>
void ScanDirect(Scanner& scanner, const bool classifiedQuiet, const std::wstring_view text, F&& onEvent)
{
    if (!(classifiedQuiet && scanner.IsGround()))
    {
        scanner.Scan(text, std::forward<F>(onEvent));
    }
}

// Returns false if text can be sent unchanged. Otherwise fills scratch with text where every LF needing a CR
// (translateLF and not preceded by CR/LF) gets one, and every injection is inserted at its offset, in order.
inline bool RewriteDirect(const std::wstring_view text, const bool translateLF, const std::vector<DirectInjection>& injections, std::wstring& scratch)
{
    const auto data = text.data();
    const auto size = text.size();
    // DISABLE_NEWLINE_AUTO_RETURN not being set is equivalent to a LF -> CRLF translation.
    const auto needsCR = [&](size_t i) noexcept {
        return translateLF && data[i] == L'\n' && (i == 0 || (data[i - 1] != L'\r' && data[i - 1] != L'\n'));
    };

    // Find the first LF needing a CR by jumping between LFs (wmemchr) instead of testing every
    // character; this runs on every direct write, almost always without finding one. The scan only runs
    // while text remains, so wmemchr never sees the null data() of an empty (default-constructed) view.
    size_t first = size;
    if (translateLF)
    {
        for (size_t pos = 0; pos < size;)
        {
            const auto hit = std::wmemchr(data + pos, L'\n', size - pos);
            if (!hit)
            {
                break;
            }
            const auto i = static_cast<size_t>(hit - data);
            if (needsCR(i))
            {
                first = i;
                break;
            }
            pos = i + 1;
        }
    }
    if (first == size && injections.empty())
    {
        return false;
    }

    // Copy verbatim up to the first LF needing a CR or the first injection, whichever comes first
    // (starting at the LF alone would skip an earlier injection and, with it, every later one).
    const auto start = (injections.empty() || first <= injections.front().offset) ? first : injections.front().offset;
    scratch.clear();
    scratch.reserve(size + size / 8 + 32);
    scratch.append(data, start);
    auto next = injections.begin();
    for (auto i = start; i <= size; ++i)
    {
        for (; next != injections.end() && next->offset == i; ++next)
        {
            scratch.append(next->sequence);
        }
        if (i == size)
        {
            break;
        }
        if (needsCR(i))
        {
            scratch.push_back(L'\r');
        }
        scratch.push_back(data[i]);
    }
    return true;
}
