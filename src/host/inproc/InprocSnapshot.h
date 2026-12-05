// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.
//
// In-process ConPTY direct-write prototype (GH#14000): lazy readback coherence.
//
// A plain-data copy of a terminal's visible viewport (cells, row flags, cursor, current rendition, scroll margins
// and the adapter state that decides how output mutates them). Header-only, so conhost (OpenConsoleInproc.dll)
// and the terminal each compile the same code against their own TextBuffer; only INPROC_CONPTY_SNAPSHOT crosses
// the module boundary.
//
// Requires TextBuffer (buffer/out/textBuffer.hpp) to be included first.

#pragma once

#include "InprocConpty.h"

#include <array>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

namespace InprocSnapshot
{
    enum Flags : UINT32
    {
        DelayedWrap = 1,
        AltBuffer = 2,
        ParserGround = 4,
        LineFeedMode = 8,
    };

    // Flags that must agree between the terminal and conhost for their screens to be the same.
    constexpr UINT32 ScreenFlags = DelayedWrap | AltBuffer | ParserGround;

    static_assert(sizeof(TextAttribute::LegacyBytes) <= sizeof(INPROC_CONPTY_SNAPSHOT_RUN::attributes));

    // Hyperlink ids index a per-buffer table, and marks are terminal-only shell integration state,
    // so neither can be carried over: refuse (the caller then parses the text instead).
    inline bool PackAttributes(const TextAttribute& attributes, UINT8 (&out)[24]) noexcept
    {
        if (attributes.GetHyperlinkId() != 0 || attributes.GetMarkAttributes() != MarkKind::None)
        {
            return false;
        }
        const auto bytes = attributes.ToLegacyBytes();
        memset(&out[0], 0, sizeof(out));
        memcpy(&out[0], bytes.data(), bytes.size());
        return true;
    }

    inline TextAttribute UnpackAttributes(const UINT8 (&in)[24]) noexcept
    {
        TextAttribute attributes;
        FAIL_FAST_IF(!TextAttribute::FromLegacyBytes(std::span{ in }.first<18>(), attributes));
        return attributes;
    }

    inline bool ValidateAttributes(const UINT8 (&in)[24]) noexcept
    {
        TextAttribute attributes;
        return TextAttribute::FromLegacyBytes(std::span{ in }.first<18>(), attributes) &&
               attributes.GetHyperlinkId() == 0 && attributes.GetMarkAttributes() == MarkKind::None;
    }

    struct Data
    {
        INT32 width = 0;
        INT32 height = 0;
        INT32 cursorX = 0;
        INT32 cursorY = 0;
        UINT32 flags = 0;
        UINT64 externalWrites = 0;
        UINT64 resizes = 0;
        UINT8 attributes[24]{};
        INT32 marginTop = 0;
        INT32 marginBottom = 0;
        std::wstring state;
        std::vector<INPROC_CONPTY_SNAPSHOT_RUN> runs;
        std::vector<INPROC_CONPTY_SNAPSHOT_ROW> rows;
        std::vector<INPROC_CONPTY_SNAPSHOT_CELL> cells;
        std::wstring text;

        INPROC_CONPTY_SNAPSHOT View() const noexcept
        {
            INPROC_CONPTY_SNAPSHOT s{};
            s.cbSize = sizeof(s);
            s.version = INPROC_CONPTY_SNAPSHOT_VERSION;
            s.attributeSize = sizeof(TextAttribute::LegacyBytes);
            s.width = width;
            s.height = height;
            s.cursorX = cursorX;
            s.cursorY = cursorY;
            s.flags = flags;
            s.externalWrites = externalWrites;
            s.resizes = resizes;
            memcpy(&s.attributes[0], &attributes[0], sizeof(attributes));
            s.marginTop = marginTop;
            s.marginBottom = marginBottom;
            s.state = state.data();
            s.stateLength = static_cast<UINT32>(state.size());
            s.runCount = static_cast<UINT32>(runs.size());
            s.runs = runs.data();
            s.rows = rows.data();
            s.cells = cells.data();
            s.text = text.data();
            s.textLength = static_cast<UINT32>(text.size());
            return s;
        }

        // Copies and validates a snapshot from the other module. Everything Apply() indexes is bounds checked here.
        bool Assign(const INPROC_CONPTY_SNAPSHOT& s)
        {
            if (s.cbSize != sizeof(s) || s.version != INPROC_CONPTY_SNAPSHOT_VERSION || s.attributeSize != sizeof(TextAttribute::LegacyBytes) ||
                !ValidateAttributes(s.attributes) ||
                s.width <= 0 || s.height <= 0 || s.width > 0xFFFF || s.height > 0xFFFF ||
                s.cursorX < 0 || s.cursorX >= s.width || s.cursorY < 0 || s.cursorY >= s.height ||
                (s.stateLength && !s.state) || (s.runCount && !s.runs) || !s.rows || !s.cells || (s.textLength && !s.text))
            {
                return false;
            }
            const auto w = static_cast<size_t>(s.width);
            const auto h = static_cast<size_t>(s.height);
            for (size_t y = 0; y < h; y++)
            {
                const auto& row = s.rows[y];
                if (row.runBegin > s.runCount || row.runCount > s.runCount - row.runBegin)
                {
                    return false;
                }
                size_t columns = 0;
                for (UINT32 i = 0; i < row.runCount; i++)
                {
                    if (!ValidateAttributes(s.runs[row.runBegin + i].attributes))
                    {
                        return false;
                    }
                    columns += s.runs[row.runBegin + i].length;
                }
                if (columns != w)
                {
                    return false;
                }
                for (size_t x = 0; x < w; x++)
                {
                    const auto& cell = s.cells[y * w + x];
                    if (cell.dbcs > 2 || cell.textBegin > s.textLength || cell.textLength > s.textLength - cell.textBegin ||
                        (cell.dbcs == 2) != (cell.textLength == 0) ||
                        (cell.dbcs == 1 && (x + 1 >= w || s.cells[y * w + x + 1].dbcs != 2)) ||
                        (cell.dbcs == 2 && (x == 0 || s.cells[y * w + x - 1].dbcs != 1)))
                    {
                        return false;
                    }
                }
            }

            width = s.width;
            height = s.height;
            cursorX = s.cursorX;
            cursorY = s.cursorY;
            flags = s.flags;
            externalWrites = s.externalWrites;
            resizes = s.resizes;
            memcpy(&attributes[0], &s.attributes[0], sizeof(attributes));
            marginTop = s.marginTop;
            marginBottom = s.marginBottom;
            state.assign(s.state ? s.state : L"", s.stateLength);
            runs.assign(s.runs, s.runs + s.runCount);
            rows.assign(s.rows, s.rows + h);
            cells.assign(s.cells, s.cells + w * h);
            text.assign(s.text ? s.text : L"", s.textLength);
            return true;
        }

        // Same screen and adapter state; ignores the epoch and LNM (see ITermDispatch::GetCoherenceState).
        bool SameScreen(const Data& o) const noexcept
        {
            if (width != o.width || height != o.height || cursorX != o.cursorX || cursorY != o.cursorY ||
                (flags & ScreenFlags) != (o.flags & ScreenFlags) || memcmp(&attributes[0], &o.attributes[0], sizeof(attributes)) != 0 ||
                marginTop != o.marginTop || marginBottom != o.marginBottom || state != o.state ||
                runs.size() != o.runs.size() || rows.size() != o.rows.size() || cells.size() != o.cells.size())
            {
                return false;
            }
            for (size_t i = 0; i < runs.size(); i++)
            {
                if (runs[i].length != o.runs[i].length || memcmp(&runs[i].attributes[0], &o.runs[i].attributes[0], sizeof(runs[i].attributes)) != 0)
                {
                    return false;
                }
            }
            for (size_t i = 0; i < rows.size(); i++)
            {
                if (rows[i].flags != o.rows[i].flags || rows[i].runBegin != o.rows[i].runBegin || rows[i].runCount != o.rows[i].runCount)
                {
                    return false;
                }
            }
            for (size_t i = 0; i < cells.size(); i++)
            {
                const auto& a = cells[i];
                const auto& b = o.cells[i];
                if (a.dbcs != b.dbcs || std::wstring_view{ text }.substr(a.textBegin, a.textLength) != std::wstring_view{ o.text }.substr(b.textBegin, b.textLength))
                {
                    return false;
                }
            }
            return true;
        }
    };

    // Captures rows [top, top + height) of the buffer, plus its cursor and current rendition.
    // Fails for content that can't be represented: images, hyperlinks, marks, double-width/height lines.
    inline bool CaptureScreen(const TextBuffer& buffer, const til::CoordType top, const til::CoordType height, Data& d)
    {
        const auto size = buffer.GetSize();
        const auto width = size.Width();
        if (top < 0 || height <= 0 || top + height > size.Height())
        {
            return false;
        }

        const auto& cursor = buffer.GetCursor();
        const auto position = cursor.GetPosition();
        if (position.x < 0 || position.x >= width || position.y < top || position.y >= top + height)
        {
            return false;
        }
        if (!PackAttributes(buffer.GetCurrentAttributes(), d.attributes))
        {
            return false;
        }

        d.width = width;
        d.height = height;
        d.cursorX = position.x;
        d.cursorY = position.y - top;
        const auto& delayed = cursor.GetDelayEOLWrap();
        d.flags = (delayed && *delayed == position) ? DelayedWrap : 0;
        d.runs.clear();
        d.rows.clear();
        d.cells.clear();
        d.text.clear();
        d.rows.reserve(height);
        d.cells.reserve(static_cast<size_t>(width) * height);

        for (til::CoordType y = 0; y < height; y++)
        {
            const auto& row = buffer.GetRowByOffset(top + y);
            if (row.GetLineRendition() != LineRendition::SingleWidth || row.size() != width)
            {
                return false;
            }

            INPROC_CONPTY_SNAPSHOT_ROW r{};
            r.flags = (row.WasWrapForced() ? 1u : 0u) | (row.WasDoubleBytePadded() ? 2u : 0u);
            r.runBegin = static_cast<UINT32>(d.runs.size());
            for (const auto& run : row.Attributes().runs())
            {
                if (run.length == 0)
                {
                    continue;
                }
                INPROC_CONPTY_SNAPSHOT_RUN packed{};
                if (!PackAttributes(run.value, packed.attributes))
                {
                    return false;
                }
                packed.length = run.length;
                // Merge equal neighbors, so equal rows always encode identically.
                if (d.runs.size() > r.runBegin && memcmp(&d.runs.back().attributes[0], &packed.attributes[0], sizeof(packed.attributes)) == 0)
                {
                    d.runs.back().length += packed.length;
                }
                else
                {
                    d.runs.push_back(packed);
                }
            }
            r.runCount = static_cast<UINT32>(d.runs.size()) - r.runBegin;
            d.rows.push_back(r);

            for (til::CoordType x = 0; x < width; x++)
            {
                if (row.GetImageCellRef(x))
                {
                    return false;
                }
                INPROC_CONPTY_SNAPSHOT_CELL cell{};
                switch (row.DbcsAttrAt(x))
                {
                case DbcsAttribute::Trailing:
                    cell.dbcs = 2;
                    break;
                case DbcsAttribute::Leading:
                    cell.dbcs = 1;
                    [[fallthrough]];
                default:
                {
                    const auto glyph = row.GlyphAt(x);
                    if (glyph.empty() || glyph.size() > 0xFFFF)
                    {
                        return false;
                    }
                    cell.textBegin = static_cast<UINT32>(d.text.size());
                    cell.textLength = static_cast<UINT16>(glyph.size());
                    d.text.append(glyph);
                    break;
                }
                }
                d.cells.push_back(cell);
            }
        }
        return d.text.size() <= 0xFFFFFFFF;
    }

    // Replaces rows [0, height) of a buffer that is exactly the snapshot's size, and its cursor and current rendition.
    // The snapshot must have been validated by Data::Assign or produced by CaptureScreen.
    inline bool ApplyScreen(TextBuffer& buffer, const Data& d)
    {
        const auto size = buffer.GetSize();
        if (size.Width() != d.width || size.Height() != d.height)
        {
            return false;
        }

        const auto w = static_cast<size_t>(d.width);
        for (til::CoordType y = 0; y < d.height; y++)
        {
            const auto& r = d.rows[y];
            auto& row = buffer.GetMutableRowByOffset(y);
            row.Reset(UnpackAttributes(d.runs[r.runBegin].attributes));
            for (til::CoordType x = 0; x < d.width; x++)
            {
                const auto& cell = d.cells[y * w + x];
                if (cell.dbcs == 2)
                {
                    continue;
                }
                const auto glyph = std::wstring_view{ d.text }.substr(cell.textBegin, cell.textLength);
                if (cell.dbcs == 0 && glyph == L" ")
                {
                    continue;
                }
                row.ReplaceCharacters(x, cell.dbcs == 1 ? 2 : 1, glyph);
            }
            til::CoordType column = 0;
            for (UINT32 i = 0; i < r.runCount; i++)
            {
                const auto& run = d.runs[r.runBegin + i];
                const auto end = column + static_cast<til::CoordType>(run.length);
                row.ReplaceAttributes(column, end, UnpackAttributes(run.attributes));
                column = end;
            }
            row.SetWrapForced((r.flags & 1) != 0);
            row.SetDoubleBytePadded((r.flags & 2) != 0);
        }

        buffer.SetCurrentAttributes(UnpackAttributes(d.attributes));
        auto& cursor = buffer.GetCursor();
        cursor.SetPosition({ d.cursorX, d.cursorY });
        if (d.flags & DelayedWrap)
        {
            cursor.DelayEOLWrap();
        }
        return true;
    }
}
