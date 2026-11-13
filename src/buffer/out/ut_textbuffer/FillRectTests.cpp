// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "precomp.h"
#include "WexTestClass.h"
#include "../../inc/consoletaeftemplates.hpp"
#include "../textBuffer.hpp"
#include "../../../renderer/inc/DummyRenderer.hpp"

using namespace WEX::TestExecution;

class FillRectTests
{
    TEST_CLASS(FillRectTests);
    TEST_METHOD(FullWidthBlankMatchesCopy);
    TEST_METHOD(FallbacksMatchCopy);
    TEST_METHOD(FullWidthBlankJournalsBeforeMutation);

    static void Seed(TextBuffer& buffer, const LineRendition rendition)
    {
        const auto width = buffer.GetSize().Width();
        for (auto y = 0; y < 4; ++y)
        {
            auto& row = buffer.GetMutableRowByOffset(y);
            row.ReplaceCharacters(0, 1, std::wstring(64, L'\x0301'));
            if (width >= 4)
            {
                row.ReplaceCharacters(width - 2, 2, L"\x4e00");
            }
            row.ReplaceAttributes(0, width / 2, TextAttribute{ FOREGROUND_RED });
            row.ReplaceAttributes(width / 2, width, TextAttribute{ BACKGROUND_BLUE });
            row.SetLineRendition(rendition);
            row.SetWrapForced(true);
            row.SetDoubleBytePadded(width > 1);
            row.SetScrollbarData(ScrollbarData{ .category = MarkCategory::Prompt, .color = til::color{ 1, 2, 3 }, .exitCode = 7 });
            row.SetImageCellRef(0, ImageCellRef{ .layerId = 42, .valid = true });
        }
    }

    // The pre-experiment no-placement path, including scratchpad construction.
    static void FillByCopy(TextBuffer& buffer, const til::rect rect, const std::wstring_view fill, const TextAttribute& attributes)
    {
        if (!rect || fill.empty())
        {
            return;
        }
        auto& scratch = buffer.GetScratchpadRow(attributes);
        if (fill != L" ")
        {
            RowWriteState write{ .columnLimit = rect.right, .columnEnd = rect.left };
            while (write.columnEnd < rect.right)
            {
                write.columnBegin = write.columnEnd;
                write.text = fill;
                scratch.ReplaceText(write);
            }
        }
        RowCopyTextFromState copy{ .source = scratch, .columnBegin = rect.left, .columnLimit = rect.right, .sourceColumnBegin = rect.left };
        for (auto y = rect.top; y < rect.bottom; ++y)
        {
            auto& row = buffer.GetMutableRowByOffset(y);
            row.CopyTextFrom(copy);
            row.ReplaceAttributes(rect.left, rect.right, attributes);
        }
    }

    static void VerifyRows(const TextBuffer& expected, const TextBuffer& actual)
    {
        for (auto y = 0; y < 4; ++y)
        {
            const auto& a = expected.GetRowByOffset(y);
            const auto& b = actual.GetRowByOffset(y);
            VERIFY_ARE_EQUAL(a.GetText(), b.GetText());
            VERIFY_ARE_EQUAL(a.GetLineRendition(), b.GetLineRendition());
            VERIFY_ARE_EQUAL(a.WasWrapForced(), b.WasWrapForced());
            VERIFY_ARE_EQUAL(a.WasDoubleBytePadded(), b.WasDoubleBytePadded());
            VERIFY_ARE_EQUAL(a.GetReadableColumnCount(), b.GetReadableColumnCount());
            VERIFY_IS_TRUE(a.GetScrollbarData().has_value());
            VERIFY_IS_TRUE(b.GetScrollbarData().has_value());
            VERIFY_ARE_EQUAL(a.GetScrollbarData()->category, b.GetScrollbarData()->category);
            VERIFY_IS_TRUE(a.GetScrollbarData()->color == b.GetScrollbarData()->color);
            VERIFY_IS_TRUE(a.GetScrollbarData()->exitCode == b.GetScrollbarData()->exitCode);
            for (auto x = 0; x < expected.GetSize().Width(); ++x)
            {
                VERIFY_ARE_EQUAL(a.GlyphAt(x), b.GlyphAt(x));
                VERIFY_ARE_EQUAL(a.DbcsAttrAt(x), b.DbcsAttrAt(x));
                VERIFY_ARE_EQUAL(a.GetAttrByColumn(x), b.GetAttrByColumn(x));
                const auto ar = a.GetImageCellRef(x);
                const auto br = b.GetImageCellRef(x);
                VERIFY_ARE_EQUAL(ar && ar->valid, br && br->valid);
                if (ar && ar->valid && br && br->valid)
                {
                    VERIFY_ARE_EQUAL(ar->layerId, br->layerId);
                }
            }
        }
    }
};

void FillRectTests::FullWidthBlankMatchesCopy()
{
    DummyRenderer renderer;
    for (const auto width : { 1, 7, 8, 15, 16, 17, 88 })
    {
        for (const auto rendition : { LineRendition::SingleWidth, LineRendition::DoubleWidth, LineRendition::DoubleHeightTop, LineRendition::DoubleHeightBottom })
        {
            TextBuffer expected{ { width, 4 }, TextAttribute{}, 0, false, &renderer };
            TextBuffer actual{ { width, 4 }, TextAttribute{}, 0, false, &renderer };
            Seed(expected, rendition);
            Seed(actual, rendition);
            const til::rect rect{ 0, 1, width, 3 };
            TextAttribute attributes{ FOREGROUND_GREEN | BACKGROUND_RED };
            attributes.SetForeground(RGB(17, 91, 203));
            attributes.SetBackground(RGB(51, 7, 99));
            attributes.SetItalic(true);
            attributes.SetProtected(true);
            attributes.SetHyperlinkId(23);
            const auto mutationId = actual.GetLastMutationId();
            FillByCopy(expected, rect, L" ", attributes);
            actual.FillRect(rect, L" ", attributes);
            VERIFY_ARE_EQUAL(mutationId + 2, actual.GetLastMutationId());
            VerifyRows(expected, actual);
        }
    }
}

void FillRectTests::FallbacksMatchCopy()
{
    DummyRenderer renderer;
    const std::array rects{
        til::rect{ 0, 1, 8, 3 },
        til::rect{ 1, 1, 7, 3 },
        til::rect{ 0, 1, 7, 3 },
        til::rect{ 1, 1, 8, 3 },
        til::rect{ 0, 1, 0, 3 },
    };
    for (const auto rect : rects)
    {
        for (const std::wstring_view fill : { L" ", L"x", L"\x4e00", L"a\x0301", L"" })
        {
            TextBuffer expected{ { 8, 4 }, TextAttribute{}, 0, false, &renderer };
            TextBuffer actual{ { 8, 4 }, TextAttribute{}, 0, false, &renderer };
            Seed(expected, LineRendition::DoubleWidth);
            Seed(actual, LineRendition::DoubleWidth);
            FillByCopy(expected, rect, fill, TextAttribute{ FOREGROUND_GREEN });
            actual.FillRect(rect, fill, TextAttribute{ FOREGROUND_GREEN });
            VerifyRows(expected, actual);
        }
    }
}

void FillRectTests::FullWidthBlankJournalsBeforeMutation()
{
    class Journal final : public TextBuffer::MutationJournal
    {
    public:
        std::vector<std::pair<til::CoordType, std::shared_ptr<ROW::Snapshot>>> rows;
        void SaveRow(TextBuffer&, ROW& row, const til::CoordType index) override
        {
            rows.emplace_back(index, row.CreateSnapshot());
        }
    } journal;

    DummyRenderer renderer;
    TextBuffer expected{ { 17, 4 }, TextAttribute{}, 0, false, &renderer };
    TextBuffer actual{ { 17, 4 }, TextAttribute{}, 0, false, &renderer };
    Seed(expected, LineRendition::DoubleHeightTop);
    Seed(actual, LineRendition::DoubleHeightTop);
    actual.SetMutationJournal(&journal);
    actual.FillRect({ 0, 1, 17, 3 }, L" ", TextAttribute{ FOREGROUND_GREEN });
    actual.SetMutationJournal(nullptr);
    VERIFY_ARE_EQUAL(size_t{ 2 }, journal.rows.size());
    VERIFY_ARE_EQUAL(1, journal.rows[0].first);
    VERIFY_ARE_EQUAL(2, journal.rows[1].first);
    for (auto& [index, snapshot] : journal.rows)
    {
        actual.GetMutableRowByOffset(index).RestoreSnapshot(*snapshot);
    }
    VerifyRows(expected, actual);
}
