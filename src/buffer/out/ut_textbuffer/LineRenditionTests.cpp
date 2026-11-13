// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "precomp.h"
#include "WexTestClass.h"
#include "../../inc/consoletaeftemplates.hpp"

#include "../textBuffer.hpp"
#include "../../../renderer/inc/DummyRenderer.hpp"

using namespace WEX::Common;
using namespace WEX::Logging;
using namespace WEX::TestExecution;

// TextBuffer::GetLineRendition() short-circuits while no row can hold a
// non-single-width rendition. These tests cover every path that can introduce
// one, so the short-circuit never hides a real double-width/height line.
class LineRenditionTests
{
    TEST_CLASS(LineRenditionTests);

    TEST_METHOD(SetCurrentLineRenditionIsVisible);
    TEST_METHOD(CopyRowCarriesRendition);
    TEST_METHOD(ReflowCarriesRendition);
    TEST_METHOD(ResizeSnapshotCarriesRendition);
    TEST_METHOD(ResetRangeAndBufferAllowNewRenditions);
    TEST_METHOD(ResizeSnapshotBeforeFirstRendition);
};

namespace
{
    constexpr til::size BufferSize{ 10, 6 };

    void MakeDoubleWidth(TextBuffer& buffer, const til::CoordType y, const LineRendition rendition = LineRendition::DoubleWidth)
    {
        buffer.GetCursor().SetPosition({ 0, y });
        buffer.SetCurrentLineRendition(rendition, TextAttribute{});
    }

    void VerifyOnly(const TextBuffer& buffer, const til::CoordType y, const LineRendition rendition)
    {
        for (til::CoordType row = 0; row < buffer.GetSize().Height(); ++row)
        {
            const auto expected = row == y ? rendition : LineRendition::SingleWidth;
            VERIFY_ARE_EQUAL(static_cast<int>(expected), static_cast<int>(buffer.GetLineRendition(row)));
            VERIFY_ARE_EQUAL(expected != LineRendition::SingleWidth, buffer.IsDoubleWidthLine(row));
        }
    }
}

void LineRenditionTests::SetCurrentLineRenditionIsVisible()
{
    DummyRenderer renderer;
    TextBuffer buffer{ BufferSize, TextAttribute{}, 0, false, &renderer };
    VerifyOnly(buffer, -1, LineRendition::SingleWidth);

    MakeDoubleWidth(buffer, 2, LineRendition::DoubleHeightTop);
    VerifyOnly(buffer, 2, LineRendition::DoubleHeightTop);

    MakeDoubleWidth(buffer, 2, LineRendition::SingleWidth);
    VerifyOnly(buffer, -1, LineRendition::SingleWidth);

    // Scrolling moves the rendition with its row.
    MakeDoubleWidth(buffer, 3);
    buffer.ScrollRows(1, 4, -1);
    VERIFY_ARE_EQUAL(static_cast<int>(LineRendition::DoubleWidth), static_cast<int>(buffer.GetLineRendition(2)));
}

void LineRenditionTests::CopyRowCarriesRendition()
{
    DummyRenderer renderer;
    TextBuffer source{ BufferSize, TextAttribute{}, 0, false, &renderer };
    TextBuffer target{ BufferSize, TextAttribute{}, 0, false, &renderer };
    MakeDoubleWidth(source, 4);

    for (til::CoordType y = 0; y < BufferSize.height; ++y)
    {
        source.CopyRow(y, y, target);
    }
    VerifyOnly(target, 4, LineRendition::DoubleWidth);
}

void LineRenditionTests::ReflowCarriesRendition()
{
    DummyRenderer renderer;
    TextBuffer oldBuffer{ BufferSize, TextAttribute{}, 0, false, &renderer };
    MakeDoubleWidth(oldBuffer, 1);
    oldBuffer.GetCursor().SetPosition({ 0, 1 });

    TextBuffer newBuffer{ { 14, 6 }, TextAttribute{}, 0, false, &renderer };
    TextBuffer::Reflow(oldBuffer, newBuffer);
    VerifyOnly(newBuffer, 1, LineRendition::DoubleWidth);
}

void LineRenditionTests::ResizeSnapshotCarriesRendition()
{
    DummyRenderer renderer;
    TextBuffer buffer{ BufferSize, TextAttribute{}, 0, false, &renderer };
    MakeDoubleWidth(buffer, 3);
    const auto snapshot = buffer.CreateResizeSnapshot();

    buffer.ResizeTraditional({ 12, 7 });
    VERIFY_ARE_EQUAL(static_cast<int>(LineRendition::DoubleWidth), static_cast<int>(buffer.GetLineRendition(3)));

    buffer.RestoreResizeSnapshot(*snapshot);
    VerifyOnly(buffer, 3, LineRendition::DoubleWidth);
}

void LineRenditionTests::ResetRangeAndBufferAllowNewRenditions()
{
    DummyRenderer renderer;
    TextBuffer buffer{ BufferSize, TextAttribute{}, 0, false, &renderer };
    MakeDoubleWidth(buffer, 1);
    MakeDoubleWidth(buffer, 3, LineRendition::DoubleHeightBottom);
    buffer.ResetLineRenditionRange(1, 3);
    VerifyOnly(buffer, 3, LineRendition::DoubleHeightBottom);
    buffer.ResetLineRenditionRange(3, 4);
    VerifyOnly(buffer, -1, LineRendition::SingleWidth);

    MakeDoubleWidth(buffer, 2);
    VerifyOnly(buffer, 2, LineRendition::DoubleWidth);
    buffer.Reset();
    VerifyOnly(buffer, -1, LineRendition::SingleWidth);
    MakeDoubleWidth(buffer, 4, LineRendition::DoubleHeightBottom);
    VerifyOnly(buffer, 4, LineRendition::DoubleHeightBottom);
}

void LineRenditionTests::ResizeSnapshotBeforeFirstRendition()
{
    DummyRenderer renderer;
    TextBuffer buffer{ BufferSize, TextAttribute{}, 0, false, &renderer };
    const auto snapshot = buffer.CreateResizeSnapshot();
    MakeDoubleWidth(buffer, 3);
    buffer.ResizeTraditional({ 12, 7 });
    buffer.RestoreResizeSnapshot(*snapshot);
    VerifyOnly(buffer, -1, LineRendition::SingleWidth);

    MakeDoubleWidth(buffer, 2, LineRendition::DoubleHeightBottom);
    VerifyOnly(buffer, 2, LineRendition::DoubleHeightBottom);
}
