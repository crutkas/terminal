// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "precomp.h"

#include "WexTestClass.h"
#include "../textBuffer.hpp"
#include "../../renderer/inc/DummyRenderer.hpp"
#include "../search.h"

template<>
class WEX::TestExecution::VerifyOutputTraits<std::vector<til::point_span>>
{
public:
    static WEX::Common::NoThrowString ToString(const std::vector<til::point_span>& vec)
    {
        WEX::Common::NoThrowString str;
        str.Append(L"{ ");
        for (size_t i = 0; i < vec.size(); ++i)
        {
            const auto& s = vec[i];
            if (i != 0)
            {
                str.Append(L", ");
            }
            str.AppendFormat(L"{(%d, %d), (%d, %d)}", s.start.x, s.start.y, s.end.x, s.end.y);
        }
        str.Append(L" }");
        return str;
    }
};

class UTextAdapterTests
{
    TEST_CLASS(UTextAdapterTests);

    TEST_CLASS_SETUP(ClassSetup)
    {
        wil::unique_hmodule icu{ LoadLibraryExW(L"icu.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) };
        if (!icu)
        {
            WEX::Logging::Log::Result(WEX::Logging::TestResults::Skipped, L"ICU is not present");
        }
        return true;
    }

    TEST_METHOD(Unicode)
    {
        DummyRenderer renderer;
        TextBuffer buffer{ til::size{ 24, 1 }, TextAttribute{}, 0, false, &renderer };

        RowWriteState state{
            .text = L"abc 𝒶𝒷𝒸 abc ネコちゃん",
        };
        buffer.Replace(0, TextAttribute{}, state);
        VERIFY_IS_TRUE(state.text.empty());

        static constexpr auto s = [](til::CoordType beg, til::CoordType end) -> til::point_span {
            return { { beg, 0 }, { end, 0 } };
        };

        auto expected = std::vector{ s(0, 3), s(8, 11) };
        auto actual = buffer.SearchText(L"abc", SearchFlag::None);
        VERIFY_ARE_EQUAL(expected, actual);

        expected = std::vector{ s(5, 6) };
        actual = buffer.SearchText(L"𝒷", SearchFlag::None);
        VERIFY_ARE_EQUAL(expected, actual);

        expected = std::vector{ s(12, 16) };
        actual = buffer.SearchText(L"ネコ", SearchFlag::None);
        VERIFY_ARE_EQUAL(expected, actual);
    }

    TEST_METHOD(MatchAtTextEnd)
    {
        std::vector<til::point_span> expectedSpans;
        std::vector<til::point_span> actualSpans;
        for (const auto wrapped : { false, true })
        {
            DummyRenderer renderer;
            TextBuffer buffer{ til::size{ 4, 1 }, TextAttribute{}, 0, false, &renderer };
            RowWriteState state{ .text = L"abcd" };
            buffer.Replace(0, TextAttribute{}, state);
            buffer.GetMutableRowByOffset(0).SetWrapForced(wrapped);

            const auto expect = [&](const std::wstring_view query, const til::point start, const til::point end) {
                const auto actual = buffer.SearchText(query, SearchFlag::None);
                VERIFY_IS_TRUE(actual.has_value());
                VERIFY_ARE_EQUAL(size_t{ 1 }, actual->size());
                expectedSpans.emplace_back(start, end);
                actualSpans.push_back(actual->front());
            };
            expect(L"abcd", { 0, 0 }, { 4, 0 });
            expect(L"d", { 3, 0 }, { 4, 0 });
            if (!wrapped)
            {
                expect(L"abcd\n", { 0, 0 }, { 0, 1 });
                expect(L"d\n", { 3, 0 }, { 0, 1 });
            }
        }
        VERIFY_ARE_EQUAL(expectedSpans, actualSpans);
    }

    TEST_METHOD(MatchAtWrappedRowEnd)
    {
        DummyRenderer renderer;
        TextBuffer buffer{ til::size{ 4, 2 }, TextAttribute{}, 0, false, &renderer };
        RowWriteState first{ .text = L"abcd" };
        RowWriteState last{ .text = L"efgh" };
        buffer.Replace(0, TextAttribute{}, first);
        buffer.Replace(1, TextAttribute{}, last);
        buffer.GetMutableRowByOffset(0).SetWrapForced(true);
        buffer.GetMutableRowByOffset(1).SetWrapForced(true);
        const auto expected = std::vector<til::point_span>{ { { 0, 0 }, { 0, 1 } } };
        VERIFY_ARE_EQUAL(expected, buffer.SearchText(L"abcd", SearchFlag::None));
    }

    TEST_METHOD(EmptyMatchAtTextEnd)
    {
        std::vector<til::point_span> expectedSpans;
        std::vector<til::point_span> actualSpans;
        for (const auto height : { 1, 3 })
        {
            for (const auto wrapped : { false, true })
            {
                for (const auto subrange : { false, true })
                {
                    if (height == 1 && subrange)
                    {
                        continue;
                    }
                    DummyRenderer renderer;
                    TextBuffer buffer{ til::size{ 4, height }, TextAttribute{}, 0, false, &renderer };
                    for (til::CoordType y = 0; y < height; ++y)
                    {
                        RowWriteState state{ .text = L"abcd" };
                        buffer.Replace(y, TextAttribute{}, state);
                        buffer.GetMutableRowByOffset(y).SetWrapForced(wrapped);
                    }
                    const auto actual = subrange ?
                                            buffer.SearchText(L"\\z", SearchFlag::RegularExpression, 1, 2) :
                                            buffer.SearchText(L"\\z", SearchFlag::RegularExpression);
                    VERIFY_IS_TRUE(actual.has_value());
                    VERIFY_ARE_EQUAL(size_t{ 1 }, actual->size());
                    const til::CoordType row = subrange ? 1 : height - 1;
                    const auto end = wrapped ? til::point{ 4, row } : til::point{ 0, row + 1 };
                    expectedSpans.emplace_back(end, end);
                    actualSpans.push_back(actual->front());
                }
            }
        }
        VERIFY_ARE_EQUAL(expectedSpans, actualSpans);
    }
};
