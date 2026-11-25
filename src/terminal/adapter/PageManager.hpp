/*++
Copyright (c) Microsoft Corporation
Licensed under the MIT license.

Module Name:
- PageManager.hpp

Abstract:
- This manages the text buffers required by the VT paging operations.
--*/

#pragma once

#include "ITerminalApi.hpp"
#include "til.h"

namespace Microsoft::Console::VirtualTerminal
{
    class Page
    {
    public:
        Page(TextBuffer& buffer, const til::rect& viewport, const til::CoordType number) noexcept :
            _buffer{ buffer },
            _viewport{ viewport },
            _number(number)
        {
        }
        TextBuffer& Buffer() const noexcept;
        til::rect Viewport() const noexcept;
        til::CoordType Number() const noexcept;
        Cursor& Cursor() const noexcept;
        const TextAttribute& Attributes() const noexcept;
        void SetAttributes(const TextAttribute& attr) const noexcept;
        til::size Size() const noexcept;
        til::CoordType Top() const noexcept;
        til::CoordType Bottom() const noexcept;
        til::CoordType Width() const noexcept;
        til::CoordType Height() const noexcept;
        til::CoordType BufferHeight() const noexcept;
        til::CoordType XPanOffset() const noexcept;
        til::CoordType YPanOffset() const noexcept;
        void MoveViewportDown() noexcept;

    private:
        TextBuffer& _buffer;
        til::rect _viewport;
        til::CoordType _number;
    };

    class PageManager
    {
        using Renderer = Microsoft::Console::Render::Renderer;

    public:
        PageManager(ITerminalApi& api, Renderer* renderer) noexcept;
        void Reset();
        // Get() runs several times per VT action, so the common case (cached buffer
        // state, and either the alt buffer or the visible page) is kept inline.
        Page Get(const til::CoordType pageNumber) const
        {
            if (_stateGeneration && _cachedBuffer && *_stateGeneration == _cachedGeneration) [[likely]]
            {
                if (!_cachedIsMainBuffer)
                {
                    return { *_cachedBuffer, _cachedViewport, 1 };
                }
                if (pageNumber == _visiblePageNumber)
                {
                    return { *_cachedBuffer, _cachedViewport, _visiblePageNumber };
                }
            }
            return _getSlow(pageNumber);
        }
        Page ActivePage() const
        {
            return Get(_activePageNumber);
        }
        Page VisiblePage() const
        {
            return Get(_visiblePageNumber);
        }
        template<typename Callback>
        void ForEachPage(Callback&& callback) const
        {
            auto [visibleBuffer, visibleViewport, isMainBuffer] = _visibleState();
            if (!isMainBuffer)
            {
                callback(Page{ visibleBuffer, visibleViewport, 1 });
                return;
            }

            callback(Page{ visibleBuffer, visibleViewport, _visiblePageNumber });
            const auto pageSize = visibleViewport.size();
            for (til::CoordType pageNumber = 1; pageNumber <= MAX_PAGES; ++pageNumber)
            {
                if (pageNumber == _visiblePageNumber || !_buffers.at(pageNumber - 1))
                {
                    continue;
                }

                callback(Page{ _getBuffer(pageNumber, pageSize), til::rect{ pageSize }, pageNumber });
            }
        }
        void MoveTo(const til::CoordType pageNumber, const bool makeVisible);
        void MoveRelative(const til::CoordType pageCount, const bool makeVisible);
        void MakeActivePageVisible();

    private:
        Page _getSlow(const til::CoordType pageNumber) const;
        TextBuffer& _getBuffer(const til::CoordType pageNumber, const til::size pageSize) const;
        ITerminalApi::BufferState _visibleState() const;

        ITerminalApi& _api;
        Renderer* _renderer;
        const uint64_t* _stateGeneration;
        mutable uint64_t _cachedGeneration = 0;
        mutable TextBuffer* _cachedBuffer = nullptr;
        mutable til::rect _cachedViewport;
        mutable bool _cachedIsMainBuffer = false;
        til::CoordType _activePageNumber = 1;
        til::CoordType _visiblePageNumber = 1;
        static constexpr til::CoordType MAX_PAGES = 6;
        mutable std::array<std::unique_ptr<TextBuffer>, MAX_PAGES> _buffers;
    };
}
