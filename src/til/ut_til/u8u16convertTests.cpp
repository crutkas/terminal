// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "precomp.h"
#include "WexTestClass.h"

using namespace WEX::Common;
using namespace WEX::Logging;
using namespace WEX::TestExecution;

class Utf8Utf16ConvertTests
{
    TEST_CLASS(Utf8Utf16ConvertTests);

    TEST_METHOD(TestU8ToU16);
    TEST_METHOD(TestU16ToU8);
    TEST_METHOD(TestU8ToU16Partials);
    TEST_METHOD(TestU16ToU8Partials);
    TEST_METHOD(TestU8ToU16OneByOne);
    TEST_METHOD(TestU8ToU16FastPathAllCodePoints);
    TEST_METHOD(TestU8ToU16FastPathMalformed);
    TEST_METHOD(TestU8ToU16FastPathRandom);
    TEST_METHOD(TestU8ToU16FastPathVerbatim);
    TEST_METHOD(TestU8ToU16FastPathChunks);
    TEST_METHOD(TestU16ToU8FastPath);
};

void Utf8Utf16ConvertTests::TestU8ToU16()
{
    const std::string u8String{
        '\x7E', // TILDE (1 byte)
        '\xC3', // LATIN SMALL LETTER O WITH DIAERESIS (2 bytes)
        '\xB6',
        '\xE2', // EURO SIGN (3 bytes)
        '\x82',
        '\xAC',
        '\xF0', // CJK UNIFIED IDEOGRAPH-24F5C (4 bytes)
        '\xA4',
        '\xBD',
        '\x9C'
    };

    const std::wstring u16StringComp{
        gsl::narrow_cast<wchar_t>(0x007eU), // TILDE
        gsl::narrow_cast<wchar_t>(0x00f6U), // LATIN SMALL LETTER O WITH DIAERESIS
        gsl::narrow_cast<wchar_t>(0x20acU), // EURO SIGN
        gsl::narrow_cast<wchar_t>(0xd853U), // CJK UNIFIED IDEOGRAPH-24F5C (surrogate pair)
        gsl::narrow_cast<wchar_t>(0xdf5cU)
    };

    std::wstring u16Out{};
    const auto hRes{ til::u8u16(u8String, u16Out) };
    VERIFY_ARE_EQUAL(S_OK, hRes);
    VERIFY_ARE_EQUAL(u16StringComp, u16Out);
}

void Utf8Utf16ConvertTests::TestU16ToU8()
{
    const std::wstring u16String{
        gsl::narrow_cast<wchar_t>(0x007eU), // TILDE
        gsl::narrow_cast<wchar_t>(0x00f6U), // LATIN SMALL LETTER O WITH DIAERESIS
        gsl::narrow_cast<wchar_t>(0x20acU), // EURO SIGN
        gsl::narrow_cast<wchar_t>(0xd853U), // CJK UNIFIED IDEOGRAPH-24F5C (surrogate pair)
        gsl::narrow_cast<wchar_t>(0xdf5cU)
    };

    const std::string u8StringComp{
        '\x7E', // TILDE (1 byte)
        '\xC3', // LATIN SMALL LETTER O WITH DIAERESIS (2 bytes)
        '\xB6',
        '\xE2', // EURO SIGN (3 bytes)
        '\x82',
        '\xAC',
        '\xF0', // CJK UNIFIED IDEOGRAPH-24F5C (4 bytes)
        '\xA4',
        '\xBD',
        '\x9C'
    };

    std::string u8Out{};
    const auto hRes{ til::u16u8(u16String, u8Out) };
    VERIFY_ARE_EQUAL(S_OK, hRes);
    VERIFY_ARE_EQUAL(u8StringComp, u8Out);
}

void Utf8Utf16ConvertTests::TestU8ToU16Partials()
{
    const std::string u8String1{
        '\xF0', // CJK UNIFIED IDEOGRAPH-24F5C (4 bytes)
        '\xA4',
        '\xBD',
        '\x9C',
        '\xF0', // CJK UNIFIED IDEOGRAPH-24F5C (lead byte + 2 complementary bytes)
        '\xA4',
        '\xBD'
    };

    const std::string u8String2{
        '\x9C' // CJK UNIFIED IDEOGRAPH-24F5C (last complementary byte)
    };

    const std::wstring u16StringComp1{
        gsl::narrow_cast<wchar_t>(0xD853), // CJK UNIFIED IDEOGRAPH-24F5C (surrogate pair)
        gsl::narrow_cast<wchar_t>(0xDF5C)
    };

    // GH#4673
    const std::string u8String3{
        '\xE2' // WHITE SMILING FACE (lead byte)
    };

    const std::string u8String4{
        '\x98', // WHITE SMILING FACE (complementary bytes)
        '\xBA'
    };

    const std::wstring u16StringComp2{
        gsl::narrow_cast<wchar_t>(0x263A) // WHITE SMILING FACE
    };

    til::u8state state{};

    std::wstring u16Out1{};
    const auto hRes1{ til::u8u16(u8String1, u16Out1, state) };
    VERIFY_ARE_EQUAL(S_OK, hRes1);
    VERIFY_ARE_EQUAL(u16StringComp1, u16Out1);

    std::wstring u16Out2{};
    const auto hRes2{ til::u8u16(u8String2, u16Out2, state) };
    VERIFY_ARE_EQUAL(S_OK, hRes2);
    VERIFY_ARE_EQUAL(u16StringComp1, u16Out2);

    std::wstring u16Out3{};
    const auto hRes3{ til::u8u16(u8String3, u16Out3, state) };
    VERIFY_ARE_EQUAL(S_OK, hRes3);
    VERIFY_ARE_EQUAL(std::wstring{}, u16Out3);

    std::wstring u16Out4{};
    const auto hRes4{ til::u8u16(u8String4, u16Out4, state) };
    VERIFY_ARE_EQUAL(S_OK, hRes4);
    VERIFY_ARE_EQUAL(u16StringComp2, u16Out4);
}

void Utf8Utf16ConvertTests::TestU16ToU8Partials()
{
    const std::wstring u16String1{
        gsl::narrow_cast<wchar_t>(0xD853), // CJK UNIFIED IDEOGRAPH-24F5C (surrogate pair)
        gsl::narrow_cast<wchar_t>(0xDF5C),
        gsl::narrow_cast<wchar_t>(0xD853) // CJK UNIFIED IDEOGRAPH-24F5C (high surrogate only)
    };

    const std::wstring u16String2{
        gsl::narrow_cast<wchar_t>(0xDF5C) // CJK UNIFIED IDEOGRAPH-24F5C (low surrogate only)
    };

    const std::string u8StringComp{
        '\xF0', // CJK UNIFIED IDEOGRAPH-24F5C
        '\xA4',
        '\xBD',
        '\x9C'
    };

    til::u16state state{};

    std::string u8Out1{};
    const auto hRes1{ til::u16u8(u16String1, u8Out1, state) };
    VERIFY_ARE_EQUAL(S_OK, hRes1);
    VERIFY_ARE_EQUAL(u8StringComp, u8Out1);

    std::string u8Out2{};
    const auto hRes2{ til::u16u8(u16String2, u8Out2, state) };
    VERIFY_ARE_EQUAL(S_OK, hRes2);
    VERIFY_ARE_EQUAL(u8StringComp, u8Out2);
}

void Utf8Utf16ConvertTests::TestU8ToU16OneByOne()
{
    const std::string u8String1_1{ '\xF0' }; // U+1F4F7 CAMERA (4 bytes)
    const std::string u8String1_2{ '\x9F' };
    const std::string u8String1_3{ '\x93' };
    const std::string u8String1_4{ '\xB7' };

    const std::wstring u16StringComp1{
        gsl::narrow_cast<wchar_t>(0xD83D), // U+1F4F7 CAMERA (surrogate pair)
        gsl::narrow_cast<wchar_t>(0xDCF7)
    };

    til::u8state state{};

    std::wstring u16Out1{};
    VERIFY_SUCCEEDED(til::u8u16(u8String1_1, u16Out1, state));
    VERIFY_ARE_EQUAL(L"", u16Out1); // There should be no output for the first three bytes
    VERIFY_SUCCEEDED(til::u8u16(u8String1_2, u16Out1, state));
    VERIFY_ARE_EQUAL(L"", u16Out1);
    VERIFY_SUCCEEDED(til::u8u16(u8String1_3, u16Out1, state));
    VERIFY_ARE_EQUAL(L"", u16Out1);
    VERIFY_SUCCEEDED(til::u8u16(u8String1_4, u16Out1, state));
    VERIFY_ARE_EQUAL(u16StringComp1, u16Out1);
}

namespace
{
    // A small, deterministic xorshift generator. Failures need to be reproducible.
    class Rng
    {
    public:
        explicit Rng(const uint64_t seed) noexcept :
            _state{ seed | 1 }
        {
        }

        // Returns a number in [0, n).
        uint32_t below(const uint32_t n) noexcept
        {
            _state ^= _state << 13;
            _state ^= _state >> 7;
            _state ^= _state << 17;
            return static_cast<uint32_t>(_state >> 32) % n;
        }

    private:
        uint64_t _state;
    };

    // Counts the failures of a test that performs thousands of checks and only reports the first few.
    class Failures
    {
    public:
        void add(const std::wstring& message)
        {
            if (++_count <= 8)
            {
                Log::Comment(message.c_str());
            }
        }

        size_t count() const noexcept
        {
            return _count;
        }

    private:
        size_t _count{};
    };

    std::wstring hex(const std::string_view& bytes)
    {
        static constexpr wchar_t digits[] = L"0123456789ABCDEF";
        std::wstring result;
        for (const auto c : bytes)
        {
            const auto b = static_cast<uint8_t>(c);
            result.push_back(digits[b >> 4]);
            result.push_back(digits[b & 15]);
            result.push_back(L' ');
        }
        return result;
    }

    std::wstring hex(const std::wstring_view& units)
    {
        static constexpr wchar_t digits[] = L"0123456789ABCDEF";
        std::wstring result;
        for (const auto c : units)
        {
            result.push_back(digits[(c >> 12) & 15]);
            result.push_back(digits[(c >> 8) & 15]);
            result.push_back(digits[(c >> 4) & 15]);
            result.push_back(digits[c & 15]);
            result.push_back(L' ');
        }
        return result;
    }

    void appendUtf8(std::string& s, const uint32_t cp)
    {
        if (cp < 0x80)
        {
            s.push_back(static_cast<char>(cp));
        }
        else if (cp < 0x800)
        {
            s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
        else if (cp < 0x10000)
        {
            s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
        else
        {
            s.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    void appendUtf16(std::wstring& s, const uint32_t cp)
    {
        if (cp < 0x10000)
        {
            s.push_back(static_cast<wchar_t>(cp));
        }
        else
        {
            const auto v = cp - 0x10000;
            s.push_back(static_cast<wchar_t>(0xD800 | (v >> 10)));
            s.push_back(static_cast<wchar_t>(0xDC00 | (v & 0x3FF)));
        }
    }

    std::string utf8Of(const std::initializer_list<uint32_t> codePoints)
    {
        std::string s;
        for (const auto cp : codePoints)
        {
            appendUtf8(s, cp);
        }
        return s;
    }

    std::wstring utf16Of(const std::initializer_list<uint32_t> codePoints)
    {
        std::wstring s;
        for (const auto cp : codePoints)
        {
            appendUtf16(s, cp);
        }
        return s;
    }

    std::string bytesOf(const std::initializer_list<uint8_t> bytes)
    {
        std::string s;
        for (const auto b : bytes)
        {
            s.push_back(static_cast<char>(b));
        }
        return s;
    }

    // What the platform functions, which til::u8u16/til::u16u8 used exclusively before they got SIMD fast paths, make of `in`.
    std::wstring kernelDecode(const std::string_view& in)
    {
        std::wstring out(in.size(), L'\0');
        if (!in.empty())
        {
            const auto n = MultiByteToWideChar(CP_UTF8, 0, in.data(), static_cast<int>(in.size()), out.data(), static_cast<int>(out.size()));
            out.resize(static_cast<size_t>(n));
        }
        return out;
    }

    std::string kernelEncode(const std::wstring_view& in)
    {
        std::string out(in.size() * 3, '\0');
        if (!in.empty())
        {
            const auto n = WideCharToMultiByte(CP_UTF8, 0, in.data(), static_cast<int>(in.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
            out.resize(static_cast<size_t>(n));
        }
        return out;
    }

    // Returns the length of the well-formed UTF-8 sequence at s[i] (Unicode Table 3-7), or 0 if there isn't one.
    // That includes sequences that are cut off by the end of the string.
    size_t wellFormedSequenceLength(const std::string_view& s, const size_t i) noexcept
    {
        const auto at = [&](const size_t k) { return static_cast<uint8_t>(s[k]); };
        const auto b0 = at(i);
        size_t len = 0;
        uint8_t lo = 0x80;
        uint8_t hi = 0xBF;

        if (b0 < 0x80)
        {
            return 1;
        }
        if (b0 >= 0xC2 && b0 <= 0xDF)
        {
            len = 2;
        }
        else if (b0 >= 0xE0 && b0 <= 0xEF)
        {
            len = 3;
            lo = b0 == 0xE0 ? 0xA0 : lo;
            hi = b0 == 0xED ? 0x9F : hi;
        }
        else if (b0 >= 0xF0 && b0 <= 0xF4)
        {
            len = 4;
            lo = b0 == 0xF0 ? 0x90 : lo;
            hi = b0 == 0xF4 ? 0x8F : hi;
        }
        else
        {
            return 0;
        }

        if (i + len > s.size())
        {
            return 0;
        }
        const auto b1 = at(i + 1);
        if (b1 < lo || b1 > hi)
        {
            return 0;
        }
        for (size_t k = 2; k < len; ++k)
        {
            if ((at(i + k) & 0xC0) != 0x80)
            {
                return 0;
            }
        }
        return len;
    }

    bool isWellFormed(const std::string_view& s) noexcept
    {
        for (size_t i = 0; i < s.size();)
        {
            const auto n = wellFormedSequenceLength(s, i);
            if (!n)
            {
                return false;
            }
            i += n;
        }
        return true;
    }

    // The stateful til::u8u16 as it was before it got SIMD fast paths: It does the bookkeeping for partial sequences
    // and hands everything else to MultiByteToWideChar. It's the oracle for the differential tests.
    HRESULT referenceU8U16(const std::string_view in, std::wstring& out, til::u8state& state)
    {
        out.clear();
        if (in.empty())
        {
            return S_OK;
        }

        auto capa16 = static_cast<int>(in.length() + state.have);
        out.resize(static_cast<size_t>(capa16));
        auto len8 = static_cast<int>(in.length());
        int len16 = 0;
        auto cursor8 = in.data();
        if (state.have)
        {
            const auto copyable = std::min<int>(state.want, len8);
            std::move(cursor8, cursor8 + copyable, &state.partials[state.have]);
            state.have = static_cast<uint8_t>(state.have + copyable);
            state.want = static_cast<uint8_t>(state.want - copyable);
            if (state.want)
            {
                out.clear();
                return S_OK;
            }

            len16 = MultiByteToWideChar(CP_UTF8, 0UL, &state.partials[0], static_cast<int>(state.have), out.data(), capa16);
            if (!len16)
            {
                out.clear();
                return E_UNEXPECTED;
            }

            capa16 -= len16;
            len8 -= copyable;
            cursor8 += copyable;
            state.have = 0;
        }

        if (len8)
        {
            auto backIter = cursor8 + len8 - 1;
            int sequenceLen = 1;

            while (backIter != cursor8 && (*backIter & 0b11'000000) == 0b10'000000)
            {
                --backIter;
                ++sequenceLen;
            }

            static constexpr uint8_t lengths[]{ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 2, 2, 3, 3, 4, 0 };
            const int codePointLen = lengths[static_cast<uint8_t>(*backIter) >> 3];

            if (codePointLen > sequenceLen)
            {
                std::move(backIter, backIter + sequenceLen, &state.partials[0]);
                len8 -= sequenceLen;
                state.have = static_cast<uint8_t>(sequenceLen);
                state.want = static_cast<uint8_t>(codePointLen - sequenceLen);
            }
        }

        if (len8)
        {
            const auto convLen = MultiByteToWideChar(CP_UTF8, 0UL, cursor8, len8, out.data() + len16, capa16);
            if (!convLen)
            {
                out.clear();
                return E_UNEXPECTED;
            }

            len16 += convLen;
        }

        out.resize(static_cast<size_t>(len16));
        return S_OK;
    }

    // Feeds `chunk` to til::u8u16 and to the reference implementation and describes the first difference between the two, if any.
    // It also verifies what til::u8u16 promises about the `verbatim` hint.
    std::wstring checkStatefulChunk(const std::string_view chunk, til::u8state& state, std::wstring& out, til::u8state& refState)
    {
        const auto hadPartial = state.have != 0;
        std::string_view verbatim{ "stale", 5 }; // til::u8u16 must reset this, no matter what
        std::wstring refOut;
        const auto hr = til::u8u16(chunk, out, state, &verbatim);
        const auto refHr = referenceU8U16(chunk, refOut, refState);

        if (hr != refHr)
        {
            return L"HRESULT differs from the reference";
        }
        if (out != refOut)
        {
            return L"output differs from the reference";
        }
        if (state.have != refState.have || state.want != refState.want)
        {
            return L"state differs from the reference";
        }
        for (size_t i = 0; i < state.have; ++i)
        {
            if (state.partials[i] != refState.partials[i])
            {
                return L"cached partial differs from the reference";
            }
        }

#if !defined(TIL_SSE_INTRINSICS)
        if (!verbatim.empty())
        {
            return L"hint returned without SIMD support";
        }
#endif

        if (!verbatim.empty())
        {
            if (hadPartial)
            {
                return L"hint returned although a partial sequence was carried over";
            }
            if (verbatim.data() != chunk.data() || verbatim.size() + state.have != chunk.size())
            {
                return L"hint isn't the text that was converted";
            }
            if (!isWellFormed(verbatim))
            {
                return L"hint is malformed";
            }
            if (kernelEncode(out) != verbatim)
            {
                return L"re-encoding the output doesn't return the hint";
            }
        }
#if defined(TIL_SSE_INTRINSICS)
        else if (!hadPartial)
        {
            // The cached tail (if any) is the only part of the chunk that's not part of `out`.
            const auto head = chunk.substr(0, chunk.size() - state.have);
            if (!head.empty() && isWellFormed(head))
            {
                return L"hint is missing for well-formed text";
            }
        }
#endif

        return {};
    }

    // Checks the contract of til::details::u8_to_u16_prefix: It converts exactly the longest well-formed prefix
    // of `text` and doesn't write beyond `text.size()` code units.
    std::wstring checkU8Prefix(const std::string_view text)
    {
        constexpr wchar_t canary = 0xCAFE;
        std::wstring dst(text.size() + 32, canary);
        // Continuation bytes follow the input: Reading beyond the end would "complete" a cut-off sequence.
        const auto padded = std::string{ text } + std::string(8, '\x80');
        const auto fast = til::details::u8_to_u16_prefix(padded.data(), text.size(), dst.data());

        for (size_t i = text.size(); i < dst.size(); ++i)
        {
            if (dst[i] != canary)
            {
                return L"wrote beyond the output capacity";
            }
        }
        if (fast.in > text.size() || fast.out > fast.in)
        {
            return L"bogus counts";
        }

        const auto prefix = text.substr(0, fast.in);
        if (!isWellFormed(prefix))
        {
            return L"converted malformed text";
        }
        const auto expected = kernelDecode(prefix);
        if (std::wstring_view{ expected } != std::wstring_view{ dst.data(), fast.out })
        {
            return L"output differs from the platform conversion";
        }

#if defined(TIL_SSE_INTRINSICS)
        if (fast.in < text.size() && wellFormedSequenceLength(text, fast.in) != 0)
        {
            return L"stopped in front of a well-formed sequence";
        }
#else
        if (fast.in != 0 || fast.out != 0)
        {
            return L"converted something without SIMD support";
        }
#endif
        return {};
    }

    // Checks the contract of til::details::u16_to_u8_prefix: It converts everything up to the first lone surrogate (or a high
    // surrogate at the end), doesn't write beyond `text.size() * 3` code units and combines with the platform function
    // (which converts the remainder, like VtIo::Writer::WriteUTF16 does) to the same result as the platform function alone.
    std::wstring checkU16Prefix(const std::wstring_view text)
    {
        constexpr char canary = '\xCD';
        std::string dst(text.size() * 3 + 32, canary);
        // Low surrogates follow the input: Reading beyond the end would "complete" a trailing high surrogate.
        const auto padded = std::wstring{ text } + std::wstring(4, L'\xDC00');
        const auto fast = til::details::u16_to_u8_prefix(padded.data(), text.size(), dst.data());

        for (size_t i = text.size() * 3; i < dst.size(); ++i)
        {
            if (dst[i] != canary)
            {
                return L"wrote beyond the output capacity";
            }
        }
        if (fast.in > text.size() || fast.out > fast.in * 3)
        {
            return L"bogus counts";
        }

        // A lone surrogate within the prefix would show up here, since the platform function turns it into U+FFFD.
        const auto expected = kernelEncode(text.substr(0, fast.in));
        if (std::string_view{ expected } != std::string_view{ dst.data(), fast.out })
        {
            return L"output differs from the platform conversion";
        }

#if defined(TIL_SSE_INTRINSICS)
        if (fast.in < text.size())
        {
            const auto c = text[fast.in];
            const auto isLow = c >= 0xDC00 && c <= 0xDFFF;
            const auto isHigh = c >= 0xD800 && c <= 0xDBFF;
            const auto isPaired = isHigh && fast.in + 1 < text.size() && text[fast.in + 1] >= 0xDC00 && text[fast.in + 1] <= 0xDFFF;
            if (!isLow && !(isHigh && !isPaired))
            {
                return L"stopped in front of something it could convert";
            }
        }
#else
        if (fast.in != 0 || fast.out != 0)
        {
            return L"converted something without SIMD support";
        }
#endif

        auto composed = std::string{ dst.data(), fast.out };
        composed += kernelEncode(text.substr(fast.in));
        if (composed != kernelEncode(text))
        {
            return L"differs from the platform conversion of the whole text";
        }
        return {};
    }

    uint32_t randomScalar(Rng& rng)
    {
        switch (rng.below(4))
        {
        case 0:
            return rng.below(0x80);
        case 1:
            return 0x80 + rng.below(0x780);
        case 2:
        {
            const auto cp = 0x800 + rng.below(0xF800);
            // Shift the surrogates [D800,DFFF] to [E000,E7FF].
            return cp >= 0xD800 && cp <= 0xDFFF ? cp + 0x800 : cp;
        }
        default:
            return 0x10000 + rng.below(0x100000);
        }
    }

    // Produces text that is mostly well-formed, but peppered with the many ways in which UTF-8 can be broken.
    std::string randomUtf8(Rng& rng, const size_t targetSize)
    {
        const auto continuation = [&]() {
            return static_cast<char>(0x80 | rng.below(0x40));
        };

        std::string s;
        while (s.size() < targetSize)
        {
            switch (rng.below(14))
            {
            case 0:
            case 1:
            case 2:
            case 3:
            {
                // An ASCII run, sometimes long enough to engage the SIMD loop.
                const auto n = rng.below(40);
                for (uint32_t i = 0; i < n; ++i)
                {
                    s.push_back(static_cast<char>(rng.below(0x80)));
                }
                break;
            }
            case 4:
            case 5:
            case 6:
            case 7:
                appendUtf8(s, randomScalar(rng));
                break;
            case 8:
                s.push_back(static_cast<char>(rng.below(256)));
                break;
            case 9:
            {
                // A sequence that is cut off, which may or may not be followed by more text.
                std::string t;
                for (auto cp = randomScalar(rng); cp < 0x80; cp = randomScalar(rng))
                {
                }
                appendUtf8(t, 0x80 + rng.below(0x10F000));
                t.resize(1 + rng.below(static_cast<uint32_t>(t.size()) - 1));
                s += t;
                break;
            }
            case 10:
                // Overlong encodings.
                switch (rng.below(3))
                {
                case 0:
                    s.push_back(static_cast<char>(0xC0 | rng.below(2)));
                    s.push_back(continuation());
                    break;
                case 1:
                    s.push_back(static_cast<char>(0xE0));
                    s.push_back(static_cast<char>(0x80 | rng.below(0x20)));
                    s.push_back(continuation());
                    break;
                default:
                    s.push_back(static_cast<char>(0xF0));
                    s.push_back(static_cast<char>(0x80 | rng.below(0x10)));
                    s.push_back(continuation());
                    s.push_back(continuation());
                    break;
                }
                break;
            case 11:
                // UTF-16 surrogates, encoded as UTF-8.
                s.push_back(static_cast<char>(0xED));
                s.push_back(static_cast<char>(0xA0 | rng.below(0x20)));
                s.push_back(continuation());
                break;
            case 12:
            {
                // Beyond U+10FFFF.
                const uint32_t lead = rng.below(2) ? 0xF4u : 0xF5u + rng.below(11);
                s.push_back(static_cast<char>(lead));
                s.push_back(lead == 0xF4 ? static_cast<char>(0x90 | rng.below(0x30)) : continuation());
                s.push_back(continuation());
                s.push_back(continuation());
                break;
            }
            default:
            {
                // Stray continuation bytes.
                const auto n = 1 + rng.below(3);
                for (uint32_t i = 0; i < n; ++i)
                {
                    s.push_back(continuation());
                }
                break;
            }
            }
        }
        return s;
    }

    std::wstring randomUtf16(Rng& rng, const size_t targetSize)
    {
        static constexpr wchar_t boundaries[]{ 0x7F, 0x80, 0xFF, 0x100, 0x7FF, 0x800, 0x8000, 0xD7FF, 0xE000, 0xFF00, 0xFFFD, 0xFFFE, 0xFFFF };

        std::wstring s;
        while (s.size() < targetSize)
        {
            switch (rng.below(11))
            {
            case 0:
            case 1:
            case 2:
            {
                const auto n = rng.below(40);
                for (uint32_t i = 0; i < n; ++i)
                {
                    s.push_back(static_cast<wchar_t>(rng.below(0x80)));
                }
                break;
            }
            case 3:
                s.push_back(static_cast<wchar_t>(0x80 + rng.below(0x780)));
                break;
            case 4:
            {
                const auto cp = 0x800 + rng.below(0xF800);
                s.push_back(static_cast<wchar_t>(cp >= 0xD800 && cp <= 0xDFFF ? cp + 0x800 : cp));
                break;
            }
            case 5:
            case 6:
                appendUtf16(s, 0x10000 + rng.below(0x100000));
                break;
            case 7:
                s.push_back(static_cast<wchar_t>(0xD800 + rng.below(0x400)));
                break;
            case 8:
                s.push_back(static_cast<wchar_t>(0xDC00 + rng.below(0x400)));
                break;
            default:
                s.push_back(boundaries[rng.below(static_cast<uint32_t>(std::size(boundaries)))]);
                break;
            }
        }
        return s;
    }

    // Splits `s` into up to 4 consecutive pieces at random positions. Some of the pieces may be empty.
    std::vector<std::string_view> randomChunks(Rng& rng, const std::string_view s)
    {
        std::vector<size_t> cuts{ 0, s.size() };
        const auto n = rng.below(4);
        for (uint32_t i = 0; i < n; ++i)
        {
            cuts.push_back(rng.below(static_cast<uint32_t>(s.size()) + 1));
        }
        std::sort(cuts.begin(), cuts.end());

        std::vector<std::string_view> chunks;
        for (size_t i = 1; i < cuts.size(); ++i)
        {
            chunks.push_back(s.substr(cuts[i - 1], cuts[i] - cuts[i - 1]));
        }
        return chunks;
    }
}

void Utf8Utf16ConvertTests::TestU8ToU16FastPathAllCodePoints()
{
    Failures failures;
    std::wstring out;

    // Every Unicode scalar value, each followed by 0-18 ASCII characters, so that sequences of all lengths meet
    // every offset of the 16 byte wide SIMD blocks. It's done in batches to keep the working set small.
    for (uint32_t base = 0; base <= 0x10FFFF; base += 0x10000)
    {
        std::string u8;
        for (auto cp = base; cp < base + 0x10000 && cp <= 0x10FFFF; ++cp)
        {
            if (cp >= 0xD800 && cp <= 0xDFFF)
            {
                continue;
            }
            appendUtf8(u8, cp);
            u8.append(cp % 19, static_cast<char>('a' + cp % 26));
        }

        til::u8state state;
        til::u8state refState;
        const auto error = checkStatefulChunk(u8, state, out, refState);
        if (!error.empty())
        {
            failures.add(error + L" in the batch starting at U+" + std::to_wstring(base));
        }

        const auto prefixError = checkU8Prefix(u8);
        if (!prefixError.empty())
        {
            failures.add(prefixError + L" in the batch starting at U+" + std::to_wstring(base));
        }
    }
    VERIFY_ARE_EQUAL(size_t{ 0 }, failures.count());

    // The text is cut off in the middle of a sequence: The partial sequence is cached and completed by the next call.
    const auto testTruncations = [&](const uint32_t cp) {
        std::string seq;
        appendUtf8(seq, cp);
        const std::string pad(cp % 20, 'p');
        const std::string post(cp % 21, 'q');
        const auto expectedPad = std::wstring(pad.begin(), pad.end());
        const auto expectedPost = std::wstring(post.begin(), post.end());

        for (size_t cut = 1; cut < seq.size(); ++cut)
        {
            til::u8state state;
            til::u8state refState;

            auto error = checkStatefulChunk(pad + seq.substr(0, cut), state, out, refState);
            if (error.empty() && (out != expectedPad || state.have != cut || state.want != seq.size() - cut))
            {
                error = L"the partial sequence wasn't cached";
            }

            if (error.empty())
            {
                error = checkStatefulChunk(seq.substr(cut) + post, state, out, refState);
                if (error.empty() && (out != utf16Of({ cp }) + expectedPost || state.have != 0))
                {
                    error = L"the partial sequence wasn't completed";
                }
            }

            if (error.empty())
            {
                error = checkStatefulChunk("hint is back", state, out, refState);
            }

            if (!error.empty())
            {
                failures.add(error + L" for U+" + std::to_wstring(cp) + L" cut after " + std::to_wstring(cut) + L" bytes");
            }
        }
    };

    for (uint32_t cp = 0x80; cp <= 0x10FFFF; cp += 13)
    {
        if (cp < 0xD800 || cp > 0xDFFF)
        {
            testTruncations(cp);
        }
    }
    for (const uint32_t cp : { 0x80u, 0x7FFu, 0x800u, 0xD7FFu, 0xE000u, 0xFFFFu, 0x10000u, 0x10FFFFu })
    {
        testTruncations(cp);
    }
    VERIFY_ARE_EQUAL(size_t{ 0 }, failures.count());
}

void Utf8Utf16ConvertTests::TestU8ToU16FastPathMalformed()
{
    // Every check of the strict decoder gets a deterministic test, so that none of them has to rely on the random test's luck.
    const std::vector<std::string> wellFormed{
        // The smallest and the largest scalar value of each range of lead and continuation bytes.
        bytesOf({ 0xC2, 0x80 }),
        bytesOf({ 0xDF, 0xBF }),
        bytesOf({ 0xE0, 0xA0, 0x80 }),
        bytesOf({ 0xE0, 0xBF, 0xBF }),
        bytesOf({ 0xE1, 0x80, 0x80 }),
        bytesOf({ 0xEC, 0xBF, 0xBF }),
        bytesOf({ 0xED, 0x80, 0x80 }),
        bytesOf({ 0xED, 0x9F, 0xBF }),
        bytesOf({ 0xEE, 0x80, 0x80 }),
        bytesOf({ 0xEF, 0xBF, 0xBF }),
        bytesOf({ 0xF0, 0x90, 0x80, 0x80 }),
        bytesOf({ 0xF0, 0xBF, 0xBF, 0xBF }),
        bytesOf({ 0xF1, 0x80, 0x80, 0x80 }),
        bytesOf({ 0xF3, 0xBF, 0xBF, 0xBF }),
        bytesOf({ 0xF4, 0x80, 0x80, 0x80 }),
        bytesOf({ 0xF4, 0x8F, 0xBF, 0xBF }),
    };
    const std::vector<std::string> malformed{
        // Overlong encodings
        bytesOf({ 0xC0, 0x80 }),
        bytesOf({ 0xC0, 0xBF }),
        bytesOf({ 0xC1, 0x80 }),
        bytesOf({ 0xC1, 0xBF }),
        bytesOf({ 0xE0, 0x80, 0x80 }),
        bytesOf({ 0xE0, 0x9F, 0xBF }),
        bytesOf({ 0xF0, 0x80, 0x80, 0x80 }),
        bytesOf({ 0xF0, 0x8F, 0xBF, 0xBF }),
        // Surrogates
        bytesOf({ 0xED, 0xA0, 0x80 }),
        bytesOf({ 0xED, 0xAD, 0xBF }),
        bytesOf({ 0xED, 0xB0, 0x80 }),
        bytesOf({ 0xED, 0xBF, 0xBF }),
        // Beyond U+10FFFF, and bytes that never occur in UTF-8
        bytesOf({ 0xF4, 0x90, 0x80, 0x80 }),
        bytesOf({ 0xF4, 0xBF, 0xBF, 0xBF }),
        bytesOf({ 0xF5, 0x80, 0x80, 0x80 }),
        bytesOf({ 0xF7, 0xBF, 0xBF, 0xBF }),
        bytesOf({ 0xF8, 0x88, 0x80, 0x80, 0x80 }),
        bytesOf({ 0xFC, 0x84, 0x80, 0x80, 0x80, 0x80 }),
        bytesOf({ 0xFE }),
        bytesOf({ 0xFF }),
        // Continuation bytes without a lead byte
        bytesOf({ 0x80 }),
        bytesOf({ 0xBF }),
        bytesOf({ 0x80, 0x80 }),
        bytesOf({ 0x80, 0x80, 0x80 }),
        // Lead bytes that aren't followed by enough continuation bytes
        bytesOf({ 0xC2, 0x41 }),
        bytesOf({ 0xC2, 0x7F }),
        bytesOf({ 0xC2, 0xC0 }),
        bytesOf({ 0xC2, 0xC2, 0x80 }),
        bytesOf({ 0xE2, 0x41, 0xAC }),
        bytesOf({ 0xE2, 0xC2, 0xAC }),
        bytesOf({ 0xE2, 0x82, 0x41 }),
        bytesOf({ 0xE2, 0x82, 0xC0 }),
        bytesOf({ 0xE2, 0x82, 0xC2 }),
        bytesOf({ 0xF0, 0x41, 0x98, 0x80 }),
        bytesOf({ 0xF0, 0x9F, 0x41, 0x80 }),
        bytesOf({ 0xF0, 0x9F, 0x98, 0x41 }),
        bytesOf({ 0xF0, 0x9F, 0x98, 0xC2 }),
        // Cut off by the end of the text. Reading further would complete them.
        bytesOf({ 0xC2 }),
        bytesOf({ 0xE2 }),
        bytesOf({ 0xE2, 0x82 }),
        bytesOf({ 0xE0, 0xA0 }),
        bytesOf({ 0xF0 }),
        bytesOf({ 0xF0, 0x9F }),
        bytesOf({ 0xF0, 0x9F, 0x98 }),
        bytesOf({ 0xF4, 0x8F, 0xBF }),
    };

    // Everything is surrounded by text that moves it through all offsets of the 16 byte wide SIMD blocks and that makes
    // the decoder come back from the scalar loop to the SIMD loop (or not), after skipping a sequence of any length.
    const std::string leads[]{
        {},
        utf8Of({ 0xE9 }),
        utf8Of({ 0x20AC }),
        utf8Of({ 0x1F600, 0xE9 }),
    };
    const std::string suffixes[]{
        {},
        "yz",
        "0123456789abcdefghij",
        utf8Of({ 0x20AC }) + "0123456789abcdefghijklmnop",
    };

    Failures failures;
    std::wstring out;

    const auto check = [&](const std::string& seq) {
        for (size_t pad = 0; pad < 34; ++pad)
        {
            for (const auto& lead : leads)
            {
                const auto head = std::string(pad, 'x') + lead;
                for (const auto& suffix : suffixes)
                {
                    const auto text = head + seq + suffix;

                    const auto prefixError = checkU8Prefix(text);
                    if (!prefixError.empty())
                    {
                        failures.add(prefixError + L" for " + hex(text));
                    }

                    // Once as a whole, and once for every way of cutting the text in two in the vicinity of the sequence.
                    std::vector<size_t> cuts{ 0 };
                    if (!head.empty())
                    {
                        cuts.push_back(head.size() - 1);
                    }
                    for (size_t i = 0; i <= seq.size(); ++i)
                    {
                        cuts.push_back(head.size() + i);
                    }

                    for (const auto cut : cuts)
                    {
                        til::u8state state;
                        til::u8state refState;
                        auto error = checkStatefulChunk(std::string_view{ text }.substr(0, cut), state, out, refState);
                        if (error.empty())
                        {
                            error = checkStatefulChunk(std::string_view{ text }.substr(cut), state, out, refState);
                        }
                        if (!error.empty())
                        {
                            failures.add(error + L" for " + hex(text) + L" when cutting at " + std::to_wstring(cut));
                        }
                    }
                }
            }
        }
    };

    for (const auto& seq : wellFormed)
    {
        VERIFY_IS_TRUE(isWellFormed(seq));
        check(seq);
    }
    for (const auto& seq : malformed)
    {
        VERIFY_IS_FALSE(isWellFormed(seq));
        check(seq);
    }
    VERIFY_ARE_EQUAL(size_t{ 0 }, failures.count());
}

void Utf8Utf16ConvertTests::TestU8ToU16FastPathRandom()
{
    Rng rng{ 0x5EED };
    Failures failures;
    std::wstring out;

    for (int iteration = 0; iteration < 100000; ++iteration)
    {
        const auto text = randomUtf8(rng, rng.below(200));

        auto error = checkU8Prefix(text);
        if (!error.empty())
        {
            failures.add(error + L" for " + hex(text));
        }

        til::u8state state;
        til::u8state refState;
        for (const auto chunk : randomChunks(rng, text))
        {
            error = checkStatefulChunk(chunk, state, out, refState);
            if (!error.empty())
            {
                failures.add(error + L" for the chunk " + hex(chunk) + L" of " + hex(text));
                break;
            }
        }
    }
    VERIFY_ARE_EQUAL(size_t{ 0 }, failures.count());
}

void Utf8Utf16ConvertTests::TestU8ToU16FastPathVerbatim()
{
    // Only the SIMD implementation produces a hint.
    const auto hint = [](const std::string_view s) -> std::string_view {
#if defined(TIL_SSE_INTRINSICS)
        return s;
#else
        return {};
#endif
    };

    til::u8state state;
    std::wstring out;
    std::string_view verbatim;
    const auto convert = [&](const std::string_view in) {
        VERIFY_SUCCEEDED(til::u8u16(in, out, state, &verbatim));
    };

    // Short and long ASCII text, which take different paths.
    for (const std::string_view text : { "a", "abc", "0123456789abcde", "0123456789abcdef", "0123456789abcdef0", "Hello, World! The quick brown fox jumps over the lazy dog.\r\n" })
    {
        convert(text);
        VERIFY_ARE_EQUAL(std::wstring(text.begin(), text.end()), out);
        VERIFY_ARE_EQUAL(hint(text), verbatim);
        VERIFY_IS_TRUE(state.have == 0);
    }

    // Well-formed text with sequences of all lengths.
    {
        const auto text = utf8Of({ 'G', 'r', 0xFC, 0xDF, 'e', ',', ' ', 0x4E16, 0x754C, ' ', 0x1F600, ' ', 'e', 'n', 'd', ' ', 'o', 'f', ' ', 't', 'h', 'e', ' ', 't', 'e', 's', 't' });
        convert(text);
        VERIFY_ARE_EQUAL(utf16Of({ 'G', 'r', 0xFC, 0xDF, 'e', ',', ' ', 0x4E16, 0x754C, ' ', 0x1F600, ' ', 'e', 'n', 'd', ' ', 'o', 'f', ' ', 't', 'h', 'e', ' ', 't', 'e', 's', 't' }), out);
        VERIFY_ARE_EQUAL(hint(text), verbatim);
    }

    // Malformed text is converted, but never returned as is.
    for (const std::string_view text : { "abc\xFF"
                                         "xyz",
                                         "\xC0\x80",
                                         "0123456789abcdef\xED\xA0\x80",
                                         "\x80",
                                         "0123456789abcdef0123456789abcdef\xF4\x90\x80\x80!" })
    {
        convert(text);
        VERIFY_ARE_EQUAL(kernelDecode(text), out);
        VERIFY_IS_TRUE(verbatim.empty());
    }

    // The hint is reset, even if nothing is converted.
    verbatim = "stale";
    convert("");
    VERIFY_IS_TRUE(verbatim.empty());
    VERIFY_IS_TRUE(out.empty());

    // A sequence that is cut off is cached and neither part of the output, nor of the hint.
    state.reset();
    {
        const std::string_view first{ "abc\xE2\x82" };
        convert(first);
        VERIFY_ARE_EQUAL(std::wstring{ L"abc" }, out);
        VERIFY_ARE_EQUAL(hint(first.substr(0, 3)), verbatim);
        VERIFY_IS_TRUE(state.have == 2 && state.want == 1);

        // The call that completes it can't hint, because the code point it produces isn't in its input.
        convert("\xAC"
                "xyz");
        VERIFY_ARE_EQUAL(std::wstring{ L"\u20ACxyz" }, out);
        VERIFY_IS_TRUE(verbatim.empty());
        VERIFY_IS_TRUE(state.have == 0);

        // After that, it can.
        const std::string_view third{ "0123456789abcdef 0123456789abcdef" };
        convert(third);
        VERIFY_ARE_EQUAL(hint(third), verbatim);
    }

    // Text that consists of a partial sequence only.
    state.reset();
    convert("\xF0\x9F");
    VERIFY_IS_TRUE(out.empty());
    VERIFY_IS_TRUE(verbatim.empty());
    VERIFY_IS_TRUE(state.have == 2 && state.want == 2);
    convert("\x98");
    VERIFY_IS_TRUE(out.empty());
    VERIFY_IS_TRUE(verbatim.empty());
    convert("\x80");
    VERIFY_ARE_EQUAL(utf16Of({ 0x1F600 }), out);
    VERIFY_IS_TRUE(verbatim.empty());
    VERIFY_IS_TRUE(state.have == 0);

    // The hint is optional.
    state.reset();
    VERIFY_SUCCEEDED(til::u8u16("abc", out, state));
    VERIFY_ARE_EQUAL(std::wstring{ L"abc" }, out);
    VERIFY_SUCCEEDED(til::u8u16("abc", out, state, nullptr));
    VERIFY_ARE_EQUAL(std::wstring{ L"abc" }, out);
}

void Utf8Utf16ConvertTests::TestU8ToU16FastPathChunks()
{
    Rng rng{ 0xC0FFEE };
    Failures failures;
    std::wstring out;

    // Well-formed text that mixes ASCII runs of various lengths with sequences of all lengths.
    std::string text;
    while (text.size() < 1500)
    {
        text.append(rng.below(40), static_cast<char>(' ' + rng.below(0x5F)));
        appendUtf8(text, randomScalar(rng));
    }
    const auto expected = kernelDecode(text);

    // It's split in two at every offset.
    for (size_t split = 0; split <= text.size(); ++split)
    {
        til::u8state state;
        til::u8state refState;
        std::wstring joined;
        for (const auto chunk : { std::string_view{ text }.substr(0, split), std::string_view{ text }.substr(split) })
        {
            const auto error = checkStatefulChunk(chunk, state, out, refState);
            if (!error.empty())
            {
                failures.add(error + L" when splitting at " + std::to_wstring(split));
            }
            joined += out;
        }
        if (joined != expected || state.have != 0)
        {
            failures.add(L"the pieces don't add up to the whole when splitting at " + std::to_wstring(split));
        }
    }
    VERIFY_ARE_EQUAL(size_t{ 0 }, failures.count());

    // And it's fed one byte at a time.
    {
        til::u8state state;
        til::u8state refState;
        std::wstring joined;
        for (size_t i = 0; i < text.size(); ++i)
        {
            const auto error = checkStatefulChunk(std::string_view{ text }.substr(i, 1), state, out, refState);
            if (!error.empty())
            {
                failures.add(error + L" at byte " + std::to_wstring(i));
            }
            joined += out;
        }
        VERIFY_ARE_EQUAL(size_t{ 0 }, failures.count());
        VERIFY_IS_TRUE(joined == expected);
        VERIFY_IS_TRUE(state.have == 0);
    }
}

void Utf8Utf16ConvertTests::TestU16ToU8FastPath()
{
    Failures failures;

    // Every Unicode scalar value, each followed by 0-18 ASCII characters (see TestU8ToU16FastPathAllCodePoints).
    for (uint32_t base = 0; base <= 0x10FFFF; base += 0x10000)
    {
        std::wstring u16;
        for (auto cp = base; cp < base + 0x10000 && cp <= 0x10FFFF; ++cp)
        {
            if (cp >= 0xD800 && cp <= 0xDFFF)
            {
                continue;
            }
            appendUtf16(u16, cp);
            u16.append(cp % 19, static_cast<wchar_t>(L'a' + cp % 26));
        }

        const auto error = checkU16Prefix(u16);
        if (!error.empty())
        {
            failures.add(error + L" in the batch starting at U+" + std::to_wstring(base));
        }
    }
    VERIFY_ARE_EQUAL(size_t{ 0 }, failures.count());

    // Lone surrogates, and high surrogates at the end, in front of which the conversion has to stop,
    // at every offset of the SIMD blocks.
    for (size_t pad = 0; pad < 40; ++pad)
    {
        const std::wstring ascii(pad, L'x');
        for (const wchar_t c : { L'\xD800', L'\xDBFF', L'\xDC00', L'\xDFFF' })
        {
            for (const auto& suffix : { std::wstring{}, std::wstring{ L'y' }, std::wstring{ L'\xD800' }, std::wstring{ L"yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy" } })
            {
                const auto text = ascii + c + suffix;
                const auto error = checkU16Prefix(text);
                if (!error.empty())
                {
                    failures.add(error + L" for " + hex(text));
                }
            }
        }

        // A pair at the end is converted as a whole.
        const auto pair = ascii + utf16Of({ 0x1F600 });
        const auto error = checkU16Prefix(pair);
        if (!error.empty())
        {
            failures.add(error + L" for " + hex(pair));
        }
#if defined(TIL_SSE_INTRINSICS)
        std::string dst(pair.size() * 3, '\0');
        VERIFY_ARE_EQUAL(pair.size(), til::details::u16_to_u8_prefix(pair.data(), pair.size(), dst.data()).in);
        const auto cutOff = pair.substr(0, pair.size() - 1);
        VERIFY_ARE_EQUAL(cutOff.size() - 1, til::details::u16_to_u8_prefix(cutOff.data(), cutOff.size(), dst.data()).in);
#endif
    }
    VERIFY_ARE_EQUAL(size_t{ 0 }, failures.count());

    Rng rng{ 0xBEEF };
    for (int iteration = 0; iteration < 100000; ++iteration)
    {
        const auto text = randomUtf16(rng, rng.below(200));
        const auto error = checkU16Prefix(text);
        if (!error.empty())
        {
            failures.add(error + L" for " + hex(text));
        }
    }
    VERIFY_ARE_EQUAL(size_t{ 0 }, failures.count());
}
