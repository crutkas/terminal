// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <cstddef>
#include <cstdint>
#include <intrin.h>

#if defined(TIL_SSE_INTRINSICS)
#include <emmintrin.h>
#endif

// Fast paths for what MultiByteToWideChar/WideCharToMultiByte(CP_UTF8) are mostly asked to convert: well-formed, mostly-ASCII text.
//
// Each function converts the longest prefix of its input that it fully understands and then stops. It does not handle
// invalid or truncated sequences nor lone surrogates. The caller hands whatever remains to the platform function,
// which makes the combined result identical to converting the entire input with the platform function.
// The functions are only implemented for SSE2. On other architectures they convert nothing,
// which makes callers fall back to the platform functions.

#pragma warning(push)
#pragma warning(disable : 26429 26446 26459 26472 26481 26482 26490) // use not_null, subscript operator, use span, static_cast arithmetic, pointer arithmetic, dynamic array indexing, reinterpret_cast

namespace til::details
{
    struct u8u16_prefix
    {
        size_t in; // number of consumed input code units
        size_t out; // number of produced output code units
    };

#if defined(TIL_SSE_INTRINSICS)

    inline unsigned u8u16_countr_zero(const unsigned mask) noexcept
    {
        unsigned long index;
        _BitScanForward(&index, mask);
        return static_cast<unsigned>(index);
    }

    // Converts the longest well-formed prefix of the UTF-8 text in [beg, beg + len) to UTF-16 and writes it to `dst`.
    // `dst` must have room for `len` code units: Every input byte produces at most one output code unit
    // (a 4 byte sequence produces 2) and the 16 code unit wide ASCII stores below are only issued if
    // at least 16 input bytes remain.
    // It stops at the first byte that isn't part of a complete, well-formed (no overlong, surrogate
    // or out-of-range) sequence. That includes a sequence that is cut off by the end of the input.
    [[nodiscard]] inline u8u16_prefix u8_to_u16_prefix(const char* const input, const size_t len, wchar_t* const dst) noexcept
    {
        const auto beg = reinterpret_cast<const uint8_t*>(input);
        const auto end = beg + len;
        auto p = beg;
        auto o = dst;

        while (p < end)
        {
            if (end - p >= 16)
            {
                const auto v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
                const auto z = _mm_setzero_si128();
                _mm_storeu_si128(reinterpret_cast<__m128i*>(o), _mm_unpacklo_epi8(v, z));
                _mm_storeu_si128(reinterpret_cast<__m128i*>(o + 8), _mm_unpackhi_epi8(v, z));
                const auto mask = static_cast<unsigned>(_mm_movemask_epi8(v));
                if (!mask)
                {
                    p += 16;
                    o += 16;
                    continue;
                }
                // The stores above wrote past the ASCII run. That's fine as we only count what's before `o`.
                const auto ascii = u8u16_countr_zero(mask);
                p += ascii;
                o += ascii;
            }
            else
            {
                const uint32_t b = *p;
                if (b < 0x80)
                {
                    *o++ = static_cast<wchar_t>(b);
                    ++p;
                    continue;
                }
            }

            // *p >= 0x80
            do
            {
                const uint32_t b0 = p[0];
                if (b0 < 0xE0)
                {
                    if (b0 < 0xC2 || end - p < 2)
                    {
                        goto done;
                    }
                    const uint32_t b1 = p[1];
                    if ((b1 & 0xC0) != 0x80)
                    {
                        goto done;
                    }
                    *o++ = static_cast<wchar_t>(((b0 & 0x1F) << 6) | (b1 & 0x3F));
                    p += 2;
                }
                else if (b0 < 0xF0)
                {
                    if (end - p < 3)
                    {
                        goto done;
                    }
                    const uint32_t b1 = p[1];
                    const uint32_t b2 = p[2];
                    const uint32_t cp = ((b0 & 0x0F) << 12) | ((b1 & 0x3F) << 6) | (b2 & 0x3F);
                    if (((b1 & 0xC0) != 0x80) | ((b2 & 0xC0) != 0x80) | (cp < 0x800) | ((cp & 0xF800) == 0xD800))
                    {
                        goto done;
                    }
                    *o++ = static_cast<wchar_t>(cp);
                    p += 3;
                }
                else
                {
                    if (b0 > 0xF4 || end - p < 4)
                    {
                        goto done;
                    }
                    const uint32_t b1 = p[1];
                    const uint32_t b2 = p[2];
                    const uint32_t b3 = p[3];
                    const uint32_t cp = ((b0 & 0x07) << 18) | ((b1 & 0x3F) << 12) | ((b2 & 0x3F) << 6) | (b3 & 0x3F);
                    if (((b1 & 0xC0) != 0x80) | ((b2 & 0xC0) != 0x80) | ((b3 & 0xC0) != 0x80) | (cp < 0x10000) | (cp > 0x10FFFF))
                    {
                        goto done;
                    }
                    const uint32_t s = cp - 0x10000;
                    o[0] = static_cast<wchar_t>(0xD800 | (s >> 10));
                    o[1] = static_cast<wchar_t>(0xDC00 | (s & 0x3FF));
                    o += 2;
                    p += 4;
                }
            } while (p < end && *p >= 0x80);
        }

    done:
        return { static_cast<size_t>(p - beg), static_cast<size_t>(o - dst) };
    }

    // Converts the longest well-formed prefix of the UTF-16 text in [beg, beg + len) to UTF-8 and writes it to `dst`.
    // `dst` must have room for `len * 3` code units (the worst case ratio).
    // It stops in front of the first lone surrogate. It also stops in front of a high surrogate at the
    // very end of the input, since it can't know whether it's complete. It never stops in the middle of a pair.
    [[nodiscard]] inline u8u16_prefix u16_to_u8_prefix(const wchar_t* const input, const size_t len, char* const output) noexcept
    {
        const auto beg = reinterpret_cast<const uint16_t*>(input);
        const auto end = beg + len;
        const auto dst = reinterpret_cast<uint8_t*>(output);
        auto p = beg;
        auto o = dst;

        while (p < end)
        {
            uint32_t c = *p;

            if (c < 0x80)
            {
                if (end - p >= 16)
                {
                    const auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
                    const auto b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 8));
                    _mm_storeu_si128(reinterpret_cast<__m128i*>(o), _mm_packus_epi16(a, b));
                    // packus saturates 0x8000..0xFFFF to 0, so we can't use its output to find the end of the ASCII run.
                    // Instead, we test for "a <= 0x7F" via a saturating subtraction.
                    const auto z = _mm_setzero_si128();
                    const auto k = _mm_set1_epi16(0x7F);
                    const auto ea = _mm_cmpeq_epi16(_mm_subs_epu16(a, k), z);
                    const auto eb = _mm_cmpeq_epi16(_mm_subs_epu16(b, k), z);
                    const auto mask = static_cast<unsigned>(_mm_movemask_epi8(_mm_packs_epi16(ea, eb)));
                    if (mask == 0xFFFF)
                    {
                        p += 16;
                        o += 16;
                        continue;
                    }
                    const auto ascii = u8u16_countr_zero(~mask);
                    p += ascii;
                    o += ascii;
                    c = *p;
                }
                else if (end - p >= 8)
                {
                    const auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
                    _mm_storel_epi64(reinterpret_cast<__m128i*>(o), _mm_packus_epi16(a, a));
                    const auto z = _mm_setzero_si128();
                    const auto ea = _mm_cmpeq_epi16(_mm_subs_epu16(a, _mm_set1_epi16(0x7F)), z);
                    const auto mask = static_cast<unsigned>(_mm_movemask_epi8(_mm_packs_epi16(ea, ea))) & 0xFF;
                    if (mask == 0xFF)
                    {
                        p += 8;
                        o += 8;
                        continue;
                    }
                    const auto ascii = u8u16_countr_zero(~mask);
                    p += ascii;
                    o += ascii;
                    c = *p;
                }
                else
                {
                    *o++ = static_cast<uint8_t>(c);
                    ++p;
                    continue;
                }
            }

            // c >= 0x80
            for (;;)
            {
                if (c < 0x800)
                {
                    o[0] = static_cast<uint8_t>(0xC0 | (c >> 6));
                    o[1] = static_cast<uint8_t>(0x80 | (c & 0x3F));
                    o += 2;
                    ++p;
                }
                else if ((c & 0xF800) != 0xD800)
                {
                    o[0] = static_cast<uint8_t>(0xE0 | (c >> 12));
                    o[1] = static_cast<uint8_t>(0x80 | ((c >> 6) & 0x3F));
                    o[2] = static_cast<uint8_t>(0x80 | (c & 0x3F));
                    o += 3;
                    ++p;
                }
                else
                {
                    if (c >= 0xDC00 || end - p < 2)
                    {
                        goto done;
                    }
                    const uint32_t lo = p[1];
                    if ((lo & 0xFC00) != 0xDC00)
                    {
                        goto done;
                    }
                    const uint32_t cp = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                    o[0] = static_cast<uint8_t>(0xF0 | (cp >> 18));
                    o[1] = static_cast<uint8_t>(0x80 | ((cp >> 12) & 0x3F));
                    o[2] = static_cast<uint8_t>(0x80 | ((cp >> 6) & 0x3F));
                    o[3] = static_cast<uint8_t>(0x80 | (cp & 0x3F));
                    o += 4;
                    p += 2;
                }

                if (p >= end)
                {
                    break;
                }
                c = *p;
                if (c < 0x80)
                {
                    break;
                }
            }
        }

    done:
        return { static_cast<size_t>(p - beg), static_cast<size_t>(o - dst) };
    }

#else

    [[nodiscard]] constexpr u8u16_prefix u8_to_u16_prefix(const char*, size_t, wchar_t*) noexcept
    {
        return {};
    }

    [[nodiscard]] constexpr u8u16_prefix u16_to_u8_prefix(const wchar_t*, size_t, char*) noexcept
    {
        return {};
    }

#endif
}

#pragma warning(pop)
