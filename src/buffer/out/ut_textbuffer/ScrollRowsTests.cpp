// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "precomp.h"
#include "WexTestClass.h"
#include "../../inc/consoletaeftemplates.hpp"

#include "../textBuffer.hpp"
#include "../search.h"
#include "../../../renderer/inc/DummyRenderer.hpp"

using namespace WEX::Common;
using namespace WEX::Logging;
using namespace WEX::TestExecution;

class ScrollRowsTests
{
    TEST_CLASS(ScrollRowsTests);

    TEST_METHOD(RotationMatchesCopyAfterErase);
    TEST_METHOD(RotationPreservesSelectionAndPatterns);
    TEST_METHOD(RotationPreservesHiddenTextAfterSingleWidthRestore);
};

namespace
{
    constexpr til::size BufferSize{ 10, 8 };

    std::wstring RowText(const til::CoordType y)
    {
        const auto digit = static_cast<wchar_t>(L'0' + y);
        switch (y % 4)
        {
        case 0:
            return std::wstring(static_cast<size_t>(BufferSize.width), static_cast<wchar_t>(L'A' + y));
        case 1:
            return std::wstring{ L"x\u4e00y\u4e00z" } + digit;
        case 2:
            // Enough combining marks to move the row's text to the heap.
            return digit + std::wstring(40, L'\u0301') + L"bc";
        default:
            return std::wstring{ L"row" } + digit;
        }
    }

    void Fill(TextBuffer& buffer)
    {
        // Make the rows wrap around the end of the circular buffer.
        for (auto i = 0; i < 3; ++i)
        {
            buffer.IncrementCircularBuffer(TextAttribute{});
        }

        for (til::CoordType y = 0; y < BufferSize.height; ++y)
        {
            auto& row = buffer.GetMutableRowByOffset(y);
            const auto text = RowText(y);
            RowWriteState state{ .text = text, .columnLimit = BufferSize.width };
            row.ReplaceText(state);
            auto attributes = TextAttribute{ static_cast<WORD>(y + 1) };
            const auto hyperlink = static_cast<uint16_t>(y + 1);
            buffer.AddHyperlinkToMap(L"https://example.test/" + std::to_wstring(y), hyperlink);
            attributes.SetHyperlinkId(hyperlink);
            row.ReplaceAttributes(0, y + 1, attributes);
            row.SetWrapForced(y % 2 == 0);
            row.SetDoubleBytePadded(y % 3 == 0);
            row.SetLineRendition(y % 4 == 3 ? LineRendition::DoubleWidth : LineRendition::SingleWidth);
            if (y % 3 == 1)
            {
                row.SetScrollbarData(ScrollbarData{ .category = MarkCategory::Prompt, .color = til::color{ 1, 2, 3 }, .exitCode = static_cast<uint32_t>(y) });
            }
        }
    }

    // Mirrors AdaptDispatch::_ScrollRectVertically() for a full-width scroll rect.
    void Scroll(TextBuffer& buffer, const til::CoordType rectTop, const til::CoordType rectBottom, const til::CoordType delta, const bool rotate)
    {
        const auto rectHeight = rectBottom - rectTop;
        const auto absoluteDelta = std::min(std::abs(delta), rectHeight);
        if (absoluteDelta < rectHeight)
        {
            const auto top = delta > 0 ? rectTop : rectTop + absoluteDelta;
            const auto height = rectHeight - absoluteDelta;
            const auto actualDelta = delta > 0 ? absoluteDelta : -absoluteDelta;
            if (rotate)
            {
                buffer.ScrollRowsByRotation(top, height, actualDelta);
            }
            else
            {
                buffer.ScrollRows(top, height, actualDelta);
            }
        }

        const auto eraseTop = delta > 0 ? rectTop : rectBottom - absoluteDelta;
        buffer.FillRect({ 0, eraseTop, BufferSize.width, eraseTop + absoluteDelta }, L" ", TextAttribute{ 7 });
        buffer.ResetLineRenditionRange(eraseTop, eraseTop + absoluteDelta);
    }
}

void ScrollRowsTests::RotationMatchesCopyAfterErase()
{
    struct Case
    {
        til::CoordType top;
        til::CoordType bottom;
        til::CoordType delta;
    };
    static constexpr Case cases[]{
        { 0, 8, -1 },
        { 0, 8, 1 },
        { 2, 7, -1 },
        { 2, 7, 2 },
        { 1, 8, -3 },
        { 0, 6, 4 },
        { 3, 5, -1 },
        { 1, 7, -5 },
        { 0, 8, -7 },
        { 0, 8, 8 },
        { 2, 7, 0 },
        { 2, 7, -8 },
        { 2, 7, 8 },
    };

    for (const auto& c : cases)
    {
        Log::Comment(NoThrowString().Format(L"top=%d bottom=%d delta=%d", c.top, c.bottom, c.delta));

        DummyRenderer renderer;
        TextBuffer copied{ BufferSize, TextAttribute{}, 0, false, &renderer };
        TextBuffer rotated{ BufferSize, TextAttribute{}, 0, false, &renderer };
        Fill(copied);
        Fill(rotated);
        Scroll(copied, c.top, c.bottom, c.delta, false);
        Scroll(rotated, c.top, c.bottom, c.delta, true);

        for (til::CoordType y = 0; y < BufferSize.height; ++y)
        {
            const auto& expected = copied.GetRowByOffset(y);
            const auto& actual = rotated.GetRowByOffset(y);

            // ScrollRows() only copies the readable columns, while rotation moves entire rows.
            const auto readable = expected.GetReadableColumnCount();
            VERIFY_ARE_EQUAL(readable, actual.GetReadableColumnCount());
            const auto expectedText = expected.GetText(0, readable);
            const auto actualText = actual.GetText(0, readable);
            VERIFY_IS_TRUE(expectedText == actualText, NoThrowString().Format(L"row %d: '%.*s' vs '%.*s'", y, gsl::narrow_cast<int>(expectedText.size()), expectedText.data(), gsl::narrow_cast<int>(actualText.size()), actualText.data()));
            VERIFY_IS_TRUE(expected.Attributes() == actual.Attributes());
            for (til::CoordType x = 0; x < readable; ++x)
            {
                const auto hyperlink = expected.GetAttrByColumn(x).GetHyperlinkId();
                if (hyperlink != 0)
                {
                    VERIFY_ARE_EQUAL(copied.GetHyperlinkUriFromId(hyperlink), rotated.GetHyperlinkUriFromId(hyperlink));
                }
            }
            VERIFY_ARE_EQUAL(expected.WasWrapForced(), actual.WasWrapForced());
            VERIFY_ARE_EQUAL(expected.WasDoubleBytePadded(), actual.WasDoubleBytePadded());
            VERIFY_IS_TRUE(expected.GetLineRendition() == actual.GetLineRendition());

            const auto& expectedMark = expected.GetScrollbarData();
            const auto& actualMark = actual.GetScrollbarData();
            VERIFY_ARE_EQUAL(expectedMark.has_value(), actualMark.has_value());
            if (expectedMark && actualMark)
            {
                VERIFY_IS_TRUE(expectedMark->category == actualMark->category);
                VERIFY_IS_TRUE(expectedMark->color == actualMark->color);
                VERIFY_IS_TRUE(expectedMark->exitCode == actualMark->exitCode);
            }

            // Every row must still own distinct storage.
            for (auto other = y + 1; other < BufferSize.height; ++other)
            {
                VERIFY_IS_FALSE(actual == rotated.GetRowByOffset(other));
            }
        }
    }
}

void ScrollRowsTests::RotationPreservesHiddenTextAfterSingleWidthRestore()
{
    for (const auto rendition : { LineRendition::DoubleWidth, LineRendition::DoubleHeightTop, LineRendition::DoubleHeightBottom })
    {
        for (const auto delta : { -1, 1 })
        {
            for (const auto renditionRow : { 1, 2, 3 })
            {
                DummyRenderer renderer;
                TextBuffer copied{ BufferSize, TextAttribute{}, 0, false, &renderer };
                TextBuffer rotated{ BufferSize, TextAttribute{}, 0, false, &renderer };
                for (auto* buffer : { &copied, &rotated })
                {
                    for (til::CoordType y = 0; y < BufferSize.height; ++y)
                    {
                        const auto text = std::wstring(10, static_cast<wchar_t>(L'A' + y));
                        RowWriteState state{ .text = text, .columnLimit = 10 };
                        buffer->GetMutableRowByOffset(y).ReplaceText(state);
                    }
                    buffer->GetCursor().SetPosition({ 0, renditionRow });
                    buffer->SetCurrentLineRendition(rendition, TextAttribute{});
                }

                Scroll(copied, 1, 4, delta, false);
                Scroll(rotated, 1, 4, delta, true);
                for (til::CoordType y = 0; y < BufferSize.height; ++y)
                {
                    copied.GetCursor().SetPosition({ 0, y });
                    rotated.GetCursor().SetPosition({ 0, y });
                    copied.SetCurrentLineRendition(LineRendition::SingleWidth, TextAttribute{});
                    rotated.SetCurrentLineRendition(LineRendition::SingleWidth, TextAttribute{});
                    VERIFY_IS_TRUE(copied.GetRowByOffset(y).GetText() == rotated.GetRowByOffset(y).GetText(),
                                   NoThrowString().Format(L"hidden tail: delta=%d renditionRow=%d row=%d", delta, renditionRow, y));
                }
            }
        }
    }
}

void ScrollRowsTests::RotationPreservesSelectionAndPatterns()
{
    wil::unique_hmodule icu{ LoadLibraryExW(L"icu.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) };
    if (!icu)
    {
        Log::Result(TestResults::Skipped, L"ICU is not present");
        return;
    }

    DummyRenderer renderer;
    TextBuffer copied{ BufferSize, TextAttribute{}, 0, false, &renderer };
    TextBuffer rotated{ BufferSize, TextAttribute{}, 0, false, &renderer };
    Fill(copied);
    Fill(rotated);
    for (auto iteration = 0; iteration < 20; ++iteration)
    {
        const auto delta = iteration % 2 == 0 ? -1 : 1;
        Scroll(copied, 1, 7, delta, false);
        Scroll(rotated, 1, 7, delta, true);
        const til::point start{ 1, 0 };
        const til::point end{ 8, 7 };
        VERIFY_ARE_EQUAL(copied.GetPlainText(start, end), rotated.GetPlainText(start, end));
        for (const auto block : { false, true })
        {
            VERIFY_IS_TRUE(copied.GetTextRects(start, end, block, true) == rotated.GetTextRects(start, end, block, true));
            VERIFY_IS_TRUE(copied.GetTextSpans(start, end, block, true) == rotated.GetTextSpans(start, end, block, true));
        }
        const auto expectedMatches = copied.SearchText(L"row[0-9]|x.*z", SearchFlag::RegularExpression);
        const auto actualMatches = rotated.SearchText(L"row[0-9]|x.*z", SearchFlag::RegularExpression);
        VERIFY_IS_TRUE(expectedMatches.has_value());
        VERIFY_IS_TRUE(actualMatches.has_value());
        if (expectedMatches && actualMatches)
        {
            VERIFY_IS_TRUE(*expectedMatches == *actualMatches);
        }
    }
}
