/*++
Copyright (c) Microsoft Corporation
Licensed under the MIT license.

Module Name:
- IRenderEngine.hpp

Abstract:
- This serves as the entry point for a specific graphics engine specific renderer.

Author(s):
- Michael Niksa (MiNiksa) 17-Nov-2015
--*/

#pragma once

#include <algorithm>
#include <d2d1.h>
#include <functional>

#include "CursorOptions.h"
#include "Cluster.hpp"
#include "FontInfoDesired.hpp"
#include "IRenderData.hpp"
#include "RenderSettings.hpp"
#include "../../buffer/out/LineRendition.hpp"
#include "../../buffer/out/Image.hpp"

#pragma warning(push)
#pragma warning(disable : 4100) // '...': unreferenced formal parameter
namespace Microsoft::Console::Render
{
    struct RenderFrameInfo
    {
        std::span<const til::point_span> searchHighlights;
        const til::point_span* searchHighlightFocused;
        std::span<const til::point_span> selectionSpans;
        til::color selectionBackground;
    };

    // The placements are an owning snapshot of ImageCollection's frame-local
    // views. Engines may retain copies until EndPaint without depending on the
    // collection's next-mutation invalidation rules.
    struct ImageFrameInfo
    {
        struct Surface
        {
            Image::Pointer image;
            Image::PixelStorage pixels;
            til::size size;
            uint64_t revision = 0;

            // A snapshot is only renderable when its pixels actually describe its
            // declared size. A malformed snapshot - missing image or pixels, a
            // nonpositive or over-large dimension, or a pixel count that disagrees
            // with the size - is skipped by every backend so that one bad image can
            // neither abort the frame nor discard the backend. Genuine device
            // failures are surfaced separately by the graphics API calls themselves,
            // so this deliberately says nothing about them.
            [[nodiscard]] bool IsRenderable() const noexcept
            {
                if (!image || !pixels)
                {
                    return false;
                }
                if (size.width <= 0 || size.height <= 0 ||
                    size.width > Image::MaximumDimension || size.height > Image::MaximumDimension)
                {
                    return false;
                }
                return pixels->size() == static_cast<size_t>(size.width) * size.height;
            }
        };

        std::span<const ImagePlacement> placements;
        // Sorted by Image pointer identity and unique, so engines can find a
        // placement's surface without scanning the frame for every draw.
        std::span<const Surface> surfaces;
        til::point viewportOrigin;

        static void BuildSurfaceSnapshot(std::span<const ImagePlacement> placements, std::vector<Surface>& surfaces);

        [[nodiscard]] static const Surface* FindSurface(const Image* const image, const std::span<const Surface> surfaces) noexcept
        {
            const auto found = std::ranges::lower_bound(surfaces, image, std::less<>{}, [](const Surface& surface) noexcept {
                return surface.image.get();
            });
            return found != surfaces.end() && found->image.get() == image ? &*found : nullptr;
        }

        // An image cache entry keyed by `image` is stale once that image no longer
        // appears among this frame's `surfaces` (it scrolled or was erased out of
        // the viewport). Backends evict just that one entry - none of them may
        // reset an unrelated cache (e.g. the glyph atlas) merely because an image
        // came or went; that is reserved for genuine allocation exhaustion.
        [[nodiscard]] static bool ImageCacheEntryIsStale(const Image* const image, const std::span<const Surface> surfaces) noexcept
        {
            return FindSurface(image, surfaces) == nullptr;
        }
    };

    enum class GridLines
    {
        None,
        Top,
        Bottom,
        Left,
        Right,
        Underline,
        DoubleUnderline,
        CurlyUnderline,
        DottedUnderline,
        DashedUnderline,
        Strikethrough,
        HyperlinkUnderline
    };
    using GridLineSet = til::enumset<GridLines>;

    class __declspec(novtable) IRenderEngine
    {
    public:
#pragma warning(suppress : 26432) // If you define or delete any default operation in the type '...', define or delete them all (c.21).
        virtual ~IRenderEngine() = default;

        [[nodiscard]] virtual HRESULT StartPaint() noexcept = 0; // Returns S_FALSE, to skip EndPaint(), Present(), etc.
        [[nodiscard]] virtual HRESULT EndPaint() noexcept = 0;
        [[nodiscard]] virtual bool RequiresContinuousRedraw() noexcept = 0;
        // Queried only by the render thread, outside the console lock.
        [[nodiscard]] virtual bool IsSoftwareRenderer() const noexcept { return false; }
        // True if Invalidate() only accumulates a union (no ordering or per-call effects), so the
        // Renderer may coalesce several Invalidate() calls into one with the union rect.
        [[nodiscard]] virtual bool SupportsDeferredInvalidate() const noexcept { return false; }
        [[nodiscard]] virtual bool WaitUntilCanRender(HANDLE shutdownEvent) noexcept = 0; // Returns false, if shutdownEvent is signaled
        // Called after EndPaint() once the console lock has been released and before Present().
        // Engines may finish work here that only touches engine-owned state captured during painting.
        [[nodiscard]] virtual HRESULT FinishPaintUnlocked() noexcept { return S_OK; }
        [[nodiscard]] virtual HRESULT Present(HANDLE shutdownEvent) noexcept = 0;
        [[nodiscard]] virtual HRESULT ScrollFrame() noexcept = 0;
        [[nodiscard]] virtual HRESULT Invalidate(const til::rect* psrRegion) noexcept = 0;
        [[nodiscard]] virtual HRESULT InvalidateCursor(const til::rect* psrRegion) noexcept = 0;
        [[nodiscard]] virtual HRESULT InvalidateSystem(const til::rect* prcDirtyClient) noexcept = 0;
        [[nodiscard]] virtual HRESULT InvalidateSelection(std::span<const til::rect> selections) noexcept = 0;
        [[nodiscard]] virtual HRESULT InvalidateHighlight(std::span<const til::point_span> highlights, const TextBuffer& buffer) noexcept = 0;
        [[nodiscard]] virtual HRESULT InvalidateScroll(const til::point* pcoordDelta) noexcept = 0;
        [[nodiscard]] virtual HRESULT InvalidateAll() noexcept = 0;
        [[nodiscard]] virtual HRESULT InvalidateTitle(std::wstring_view proposedTitle) noexcept = 0;
        [[nodiscard]] virtual HRESULT NotifyNewText(const std::wstring_view newText) noexcept = 0;
        [[nodiscard]] virtual HRESULT PrepareRenderInfo(RenderFrameInfo info) noexcept = 0;
        // S_OK means complete Image surfaces are supported. S_FALSE is the
        // explicit fallback for nonvisual engines and engines that have never
        // supported terminal graphics.
        [[nodiscard]] virtual HRESULT PrepareImageFrame(ImageFrameInfo info) noexcept = 0;
        [[nodiscard]] virtual HRESULT ResetLineTransform() noexcept = 0;
        [[nodiscard]] virtual HRESULT PrepareLineTransform(LineRendition lineRendition, til::CoordType targetRow, til::CoordType viewportLeft) noexcept = 0;
        [[nodiscard]] virtual HRESULT PaintBackground() noexcept = 0;
        [[nodiscard]] virtual HRESULT PaintBufferLine(std::span<const Cluster> clusters, til::point coord, bool fTrimLeft) noexcept = 0;
        [[nodiscard]] virtual HRESULT PaintBufferGridLines(GridLineSet lines, COLORREF gridlineColor, COLORREF underlineColor, size_t cchLine, til::point coordTarget) noexcept = 0;
        [[nodiscard]] virtual HRESULT BeginRowImages(til::CoordType targetRow, til::CoordType viewportLeft, std::span<const uint8_t> defaultBackgroundMask, std::span<const COLORREF> cellBackgrounds) noexcept = 0;
        [[nodiscard]] virtual HRESULT EndRowImages() noexcept = 0;
        [[nodiscard]] virtual HRESULT PaintSelection(const til::rect& rect) noexcept = 0;
        [[nodiscard]] virtual HRESULT PaintCursor(const CursorOptions& options) noexcept = 0;
        [[nodiscard]] virtual HRESULT UpdateDrawingBrushes(const TextAttribute& textAttributes, const RenderSettings& renderSettings, gsl::not_null<IRenderData*> pData, bool usingSoftFont, bool isSettingDefaultBrushes) noexcept = 0;
        [[nodiscard]] virtual HRESULT UpdateFont(const FontInfoDesired& FontInfoDesired, _Out_ FontInfo& FontInfo) noexcept = 0;
        [[nodiscard]] virtual HRESULT UpdateSoftFont(std::span<const uint16_t> bitPattern, til::size cellSize, size_t centeringHint) noexcept = 0;
        [[nodiscard]] virtual HRESULT UpdateDpi(int iDpi) noexcept = 0;
        [[nodiscard]] virtual HRESULT UpdateViewport(const til::inclusive_rect& srNewViewport) noexcept = 0;
        [[nodiscard]] virtual HRESULT GetProposedFont(const FontInfoDesired& FontInfoDesired, _Out_ FontInfo& FontInfo, int iDpi) noexcept = 0;
        [[nodiscard]] virtual HRESULT GetDirtyArea(std::span<const til::rect>& area) noexcept = 0;
        [[nodiscard]] virtual HRESULT GetFontSize(_Out_ til::size* pFontSize) noexcept = 0;
        [[nodiscard]] virtual HRESULT IsGlyphWideByFont(std::wstring_view glyph, _Out_ bool* pResult) noexcept = 0;
        [[nodiscard]] virtual HRESULT UpdateTitle(std::wstring_view newTitle) noexcept = 0;
        virtual void UpdateHyperlinkHoveredId(const uint16_t hoveredId) noexcept = 0;
    };
}
#pragma warning(pop)
