// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include <WexTestClass.h>

#include "../cascadia/TerminalCore/Terminal.hpp"
#include "MockTermSettings.h"
#include "../renderer/inc/DummyRenderer.hpp"
#include "../renderer/inc/RenderEngineBase.hpp"
#include "consoletaeftemplates.hpp"
#include "../../host/inproc/InprocSnapshot.h"

#include <wil/resource.h>
#include <array>
#include <thread>

using namespace winrt::Microsoft::Terminal::Core;
using namespace Microsoft::Terminal::Core;
using namespace Microsoft::Console::Render;

using namespace WEX::Logging;
using namespace WEX::TestExecution;

namespace
{
    struct PaintedCluster
    {
        til::point position;
        til::CoordType columns;
        std::wstring text;
        TextAttribute attribute;
    };

    struct PaintedImage
    {
        til::CoordType targetRow;
        til::CoordType columnOffset;
        ImagePlacement::Key key;
        const Image* surface = nullptr;
        uint64_t revision = 0;
        til::size surfaceSize;
        til::rect bounds;
        til::rect originalBounds;
        til::rect source;
        ImagePlacement::PixelGeometry geometry;
        int32_t zIndex = 0;
        ImagePlacement::RenderPosition position = ImagePlacement::RenderPosition::AboveText;
        bool containsRed = false;
        bool containsGreen = false;
        std::vector<uint32_t> columnOwners;
        std::vector<bool> columnsContainRed;
        std::vector<bool> columnsContainGreen;
        std::vector<uint8_t> defaultBackgroundMask;
        std::vector<COLORREF> cellBackgrounds;
    };

    struct PaintedFrame
    {
        std::vector<PaintedCluster> clusters;
        std::vector<PaintedImage> images;
        size_t imageFramePreparations = 0;
        size_t surfaceUploads = 0;
        size_t surfaceRefreshes = 0;
        size_t surfaceEvictions = 0;
    };

    class KittyRecordingRenderEngine final : public RenderEngineBase
    {
    public:
        HRESULT StartPaint() noexcept override
        {
            const auto guard = _lock.lock_exclusive();
            lineStarts.clear();
            gridLines.clear();
            _clusters.clear();
            _images.clear();
            _imageFramePreparations = 0;
            _surfaceUploads = 0;
            _surfaceRefreshes = 0;
            _surfaceEvictions = 0;
            return S_OK;
        }

        HRESULT EndPaint() noexcept override
        {
            const auto guard = _lock.lock_exclusive();
            _dirtyArea = {};
            return S_OK;
        }

        HRESULT Present(HANDLE /*shutdownEvent*/) noexcept override
        try
        {
            const auto guard = _lock.lock_exclusive();
            _presentedClusters = _clusters;
            _presentedImages = _images;
            _presentedImageFramePreparations = _imageFramePreparations;
            _presentedSurfaceUploads = _surfaceUploads;
            _presentedSurfaceRefreshes = _surfaceRefreshes;
            _presentedSurfaceEvictions = _surfaceEvictions;
            return S_OK;
        }
        CATCH_RETURN()

        HRESULT ScrollFrame() noexcept override
        {
            return S_OK;
        }

        HRESULT Invalidate(const til::rect* region) noexcept override
        {
            const auto guard = _lock.lock_exclusive();
            _lastInvalidation = *region;
            ++_invalidationCount;
            return S_OK;
        }

        HRESULT InvalidateCursor(const til::rect* /*region*/) noexcept override
        {
            return S_OK;
        }

        HRESULT InvalidateSystem(const til::rect* /*region*/) noexcept override
        {
            return S_OK;
        }

        HRESULT InvalidateScroll(const til::point* /*delta*/) noexcept override
        {
            return S_OK;
        }

        HRESULT InvalidateAll() noexcept override
        {
            const auto guard = _lock.lock_exclusive();
            _dirtyArea = { 0, 0, SHRT_MAX, SHRT_MAX };
            return S_OK;
        }

        HRESULT PaintBackground() noexcept override
        {
            return S_OK;
        }

        HRESULT PaintBufferLine(const std::span<const Cluster> clusters, til::point position, bool /*trimLeft*/) noexcept override
        try
        {
            const auto guard = _lock.lock_exclusive();
            lineStarts.push_back(position);
            for (const auto& cluster : clusters)
            {
                _clusters.emplace_back(position, cluster.GetColumns(), std::wstring{ cluster.GetText() }, _currentAttribute);
                position.x += cluster.GetColumns();
            }
            return S_OK;
        }
        CATCH_RETURN()

        HRESULT PaintBufferGridLines(GridLineSet lines, COLORREF /*gridlineColor*/, COLORREF /*underlineColor*/, size_t /*length*/, til::point position) noexcept override
        try
        {
            gridLines.emplace_back(position, lines);
            return S_OK;
        }
        CATCH_RETURN()

        std::vector<til::point> lineStarts;
        std::vector<std::pair<til::point, GridLineSet>> gridLines;

        HRESULT PrepareImageFrame(const ImageFrameInfo info) noexcept override
        try
        {
            const auto guard = _lock.lock_exclusive();
            ++_imageFramePreparationCalls;
            const auto result = std::exchange(_nextImageFrameResult, S_OK);
            RETURN_IF_FAILED(result);
            _framePlacements.assign(info.placements.begin(), info.placements.end());
            _frameSurfaces.assign(info.surfaces.begin(), info.surfaces.end());
            _imageViewportOrigin = info.viewportOrigin;
            ++_imageFramePreparations;

            std::vector<const Image*> seen;
            for (const auto& surface : _frameSurfaces)
            {
                const auto key = surface.image.get();
                seen.push_back(key);
                const auto cached = _surfaceRevisions.find(key);
                if (cached == _surfaceRevisions.end())
                {
                    _surfaceRevisions.emplace(key, surface.revision);
                    ++_surfaceUploads;
                }
                else if (cached->second != surface.revision)
                {
                    cached->second = surface.revision;
                    ++_surfaceRefreshes;
                }
            }
            for (auto cached = _surfaceRevisions.begin(); cached != _surfaceRevisions.end();)
            {
                if (std::find(seen.begin(), seen.end(), cached->first) == seen.end())
                {
                    cached = _surfaceRevisions.erase(cached);
                    ++_surfaceEvictions;
                }
                else
                {
                    ++cached;
                }
            }
            return S_OK;
        }
        CATCH_RETURN()

        HRESULT BeginRowImages(const til::CoordType targetRow,
                               const til::CoordType /*viewportLeft*/,
                               const std::span<const uint8_t> defaultBackgroundMask,
                               const std::span<const COLORREF> cellBackgrounds) noexcept override
        try
        {
            const auto bufferRow = targetRow + _imageViewportOrigin.y;
            for (const auto& placement : _framePlacements)
            {
                const auto bounds = placement.CellBounds();
                if (bufferRow < bounds.top || bufferRow >= bounds.bottom)
                {
                    continue;
                }
                const auto surface = std::ranges::find(_frameSurfaces, placement.SurfacePointer().get(), [](const auto& candidate) {
                    return candidate.image.get();
                });
                THROW_HR_IF(E_UNEXPECTED, surface == _frameSurfaces.end() || !surface->pixels);

                PaintedImage image{
                    .targetRow = targetRow,
                    .columnOffset = bounds.left - _imageViewportOrigin.x,
                    .key = placement.Identity(),
                    .surface = &placement.Surface(),
                    .revision = surface->revision,
                    .surfaceSize = surface->size,
                    .bounds = bounds,
                    .originalBounds = placement.OriginalCellBounds(),
                    .source = placement.SourceInPixels(),
                    .geometry = placement.Geometry(),
                    .zIndex = placement.ZIndex(),
                    .position = placement.Position(),
                };
                image.defaultBackgroundMask.assign(defaultBackgroundMask.begin(), defaultBackgroundMask.end());
                image.cellBackgrounds.assign(cellBackgrounds.begin(), cellBackgrounds.end());
                for (const auto& pixel : *surface->pixels)
                {
                    image.containsRed |= pixel.rgbRed == 255 && pixel.rgbGreen == 0 && pixel.rgbBlue == 0;
                    image.containsGreen |= pixel.rgbRed == 0 && pixel.rgbGreen == 255 && pixel.rgbBlue == 0;
                }
                _images.emplace_back(std::move(image));
            }
            return S_OK;
        }
        CATCH_RETURN()

        HRESULT EndRowImages() noexcept override
        {
            return S_OK;
        }

        HRESULT PaintSelection(const til::rect& /*rect*/) noexcept override
        {
            return S_OK;
        }

        HRESULT PaintCursor(const CursorOptions& options) noexcept override
        {
            static_cast<void>(options);
            return S_OK;
        }

        HRESULT UpdateDrawingBrushes(const TextAttribute& textAttributes,
                                     const RenderSettings& /*renderSettings*/,
                                     gsl::not_null<IRenderData*> /*renderData*/,
                                     bool /*usingSoftFont*/,
                                     bool /*isSettingDefaultBrushes*/) noexcept override
        {
            const auto guard = _lock.lock_exclusive();
            _currentAttribute = textAttributes;
            return S_OK;
        }

        HRESULT UpdateFont(const FontInfoDesired& /*desired*/, _Out_ FontInfo& /*actual*/) noexcept override
        {
            return S_OK;
        }

        HRESULT UpdateDpi(int /*dpi*/) noexcept override
        {
            return S_OK;
        }

        HRESULT UpdateViewport(const til::inclusive_rect& /*viewport*/) noexcept override
        {
            return S_OK;
        }

        HRESULT GetProposedFont(const FontInfoDesired& /*desired*/, _Out_ FontInfo& /*actual*/, int /*dpi*/) noexcept override
        {
            return S_OK;
        }

        HRESULT GetDirtyArea(std::span<const til::rect>& area) noexcept override
        {
            area = { &_dirtyArea, 1 };
            return S_OK;
        }

        HRESULT GetFontSize(_Out_ til::size* const fontSize) noexcept override
        {
            *fontSize = { 10, 20 };
            return S_OK;
        }

        HRESULT IsGlyphWideByFont(std::wstring_view /*glyph*/, _Out_ bool* const isWide) noexcept override
        {
            *isWide = false;
            return S_OK;
        }

        bool WaitUntilCanRender(HANDLE /*shutdownEvent*/) noexcept override
        {
            return true;
        }

        PaintedFrame Snapshot() const
        {
            const auto guard = _lock.lock_shared();
            return {
                _presentedClusters,
                _presentedImages,
                _presentedImageFramePreparations,
                _presentedSurfaceUploads,
                _presentedSurfaceRefreshes,
                _presentedSurfaceEvictions,
            };
        }

        void FailNextImagePreparation(const HRESULT result) noexcept
        {
            const auto guard = _lock.lock_exclusive();
            _nextImageFrameResult = result;
        }

        size_t ImageFramePreparationCalls() const noexcept
        {
            const auto guard = _lock.lock_shared();
            return _imageFramePreparationCalls;
        }

        void ResetInvalidation() noexcept
        {
            const auto guard = _lock.lock_exclusive();
            _lastInvalidation.reset();
            _invalidationCount = 0;
        }

        std::optional<til::rect> LastInvalidation() const noexcept
        {
            const auto guard = _lock.lock_shared();
            return _lastInvalidation;
        }

        size_t InvalidationCount() const noexcept
        {
            const auto guard = _lock.lock_shared();
            return _invalidationCount;
        }

    protected:
        HRESULT _DoUpdateTitle(const std::wstring_view /*title*/) noexcept override
        {
            return S_OK;
        }

    private:
        mutable wil::srwlock _lock;
        std::optional<til::rect> _lastInvalidation;
        size_t _invalidationCount = 0;
        til::rect _dirtyArea{ 0, 0, SHRT_MAX, SHRT_MAX };
        TextAttribute _currentAttribute;
        std::vector<PaintedCluster> _clusters;
        std::vector<PaintedImage> _images;
        std::vector<ImagePlacement> _framePlacements;
        std::vector<ImageFrameInfo::Surface> _frameSurfaces;
        til::point _imageViewportOrigin;
        HRESULT _nextImageFrameResult = S_OK;
        size_t _imageFramePreparationCalls = 0;
        std::unordered_map<const Image*, uint64_t> _surfaceRevisions;
        size_t _imageFramePreparations = 0;
        size_t _surfaceUploads = 0;
        size_t _surfaceRefreshes = 0;
        size_t _surfaceEvictions = 0;
        std::vector<PaintedCluster> _presentedClusters;
        std::vector<PaintedImage> _presentedImages;
        size_t _presentedImageFramePreparations = 0;
        size_t _presentedSurfaceUploads = 0;
        size_t _presentedSurfaceRefreshes = 0;
        size_t _presentedSurfaceEvictions = 0;
    };

    class KittyRenderFixture
    {
    public:
        KittyRenderFixture(const til::size viewport, const til::CoordType history) :
            terminal{ Terminal::TestDummyMarker{} },
            renderer{ &terminal }
        {
            renderer.AddRenderEngine(&engine);
            terminal.Create(viewport, history, renderer);
        }

        ~KittyRenderFixture()
        {
            renderer.TriggerTeardown();
        }

        // Painting normally happens on the renderer's own thread, but a test that starts
        // one is at the mercy of the scheduler: on a machine busy with I/O the thread can
        // fail to run at all for tens of seconds, and every wait for a frame then expires
        // for reasons that have nothing to do with what is being tested. Paint on the
        // calling thread instead. Nothing here needs a frame to arrive on its own -- the
        // tests write to the buffer, ask for a paint, and look at what the engine was
        // handed -- so the thread bought nothing but flakiness.
        void StartPainting()
        {
            Repaint();
        }

        void Repaint()
        {
            renderer.TriggerRedrawAll();
            THROW_IF_FAILED(renderer.PaintFrame());
        }

        KittyRecordingRenderEngine engine;
        Terminal terminal;
        DummyRenderer renderer;
    };

    constexpr std::wstring_view StoreRedKittyImage{ L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1,c=1,r=1,q=2;/wAA\x1b\\" };
    constexpr std::wstring_view SelectKittyImageAndBackground{ L"\x1b[38;2;0;0;1;48;2;4;5;6m" };
    constexpr std::wstring_view KittyPlaceholder{ L"\xDBFB\xDEEE\x0305\x0305\x0305" };
    constexpr std::wstring_view OrdinaryCombiningText{ L"A\x0301" };
    // A 4x1 red image drawn across four columns, between the background and the text.
    constexpr std::wstring_view PlaceRedKittyImageBehindText{ L"\x1b_Ga=T,f=24,s=4,v=1,c=4,r=1,z=-1,q=2;/wAA/wAA/wAA/wAA\x1b\\" };

    std::optional<til::point> FindKittyPlaceholder(const TextBuffer& buffer)
    {
        for (til::CoordType y = 0; y < buffer.GetSize().Height(); ++y)
        {
            const auto& row = buffer.GetRowByOffset(y);
            for (til::CoordType x = 0; x < buffer.GetSize().Width(); ++x)
            {
                if (row.GetImageCellRef(x))
                {
                    return til::point{ x, y };
                }
            }
        }
        return std::nullopt;
    }

    void VerifyPlaceholderFrame(const PaintedFrame& frame,
                                const til::point screenPosition,
                                const TextAttribute& expectedAttribute,
                                const uint32_t imageId)
    {
        const auto leakedPlaceholder = std::ranges::any_of(frame.clusters, [](const auto& cluster) {
            return cluster.text.find(L'\xDBFB') != std::wstring::npos ||
                   cluster.text.find(L'\xDEEE') != std::wstring::npos ||
                   cluster.text.find(L'\x0305') != std::wstring::npos;
        });
        VERIFY_IS_FALSE(leakedPlaceholder, L"the KGP placeholder grapheme reached the glyph renderer");

        const auto cluster = std::ranges::find(frame.clusters, screenPosition, &PaintedCluster::position);
        VERIFY_IS_TRUE(cluster != frame.clusters.end(), L"the placeholder cell was not painted");
        if (cluster != frame.clusters.end())
        {
            VERIFY_ARE_EQUAL(std::wstring{ L" " }, cluster->text, L"the full placeholder grapheme must be replaced by one non-rendering cell");
            VERIFY_ARE_EQUAL(1, cluster->columns, L"the placeholder must retain its cell occupancy");
            VERIFY_IS_TRUE(cluster->attribute == expectedAttribute, L"placeholder colors and attributes must survive glyph suppression");
        }

        auto imageAtPlaceholder = false;
        for (const auto& image : frame.images)
        {
            if (image.targetRow == screenPosition.y &&
                image.key.imageId == imageId &&
                screenPosition.x >= image.columnOffset &&
                screenPosition.x < image.columnOffset + image.bounds.width() &&
                image.containsRed)
            {
                imageAtPlaceholder = true;
                break;
            }
        }
        VERIFY_IS_TRUE(imageAtPlaceholder, L"the KGP image must remain painted at the placeholder cell");
    }

    bool FrameContainsKittyColor(const PaintedFrame& frame, const uint32_t imageId, const bool green)
    {
        return std::ranges::any_of(frame.images, [&](const auto& image) {
            return image.key.imageId == imageId &&
                   (green ? image.containsGreen : image.containsRed);
        });
    }

    // Models AtlasEngine's dirty-row state exactly (AtlasEngine.api.cpp Invalidate,
    // InvalidateScroll, InvalidateAll): a [start, end) row range unioned by min/max and
    // shifted by vertical scrolls. Used to compare deferred and immediate delivery.
    class DeferRowModelEngine final : public RenderEngineBase
    {
    public:
        using Rows = std::pair<uint32_t, uint32_t>;
        static constexpr uint32_t RowMax = 0xFFFF;
        static constexpr Rows RowsNone{ RowMax, 0 };

        DeferRowModelEngine(const bool optIn, const til::CoordType height) noexcept :
            _optIn{ optIn }, _height{ height } {}

        bool SupportsDeferredInvalidate() const noexcept override { return _optIn; }

        void ResetLog()
        {
            rows = RowsNone;
            invalidations = 0;
            scrolls = 0;
            scrollDelta = {};
            newText.clear();
            paintedRows.clear();
        }

        HRESULT StartPaint() noexcept override
        try
        {
            paintedRows.push_back(rows);
            const auto top = std::min(gsl::narrow_cast<til::CoordType>(rows.first), _height);
            const auto bottom = std::min(gsl::narrow_cast<til::CoordType>(rows.second), _height);
            _dirty = top < bottom ? til::rect{ 0, top, SHRT_MAX, bottom } : til::rect{};
            return S_OK;
        }
        CATCH_RETURN()

        HRESULT EndPaint() noexcept override
        {
            rows = RowsNone;
            _dirty = {};
            return S_OK;
        }

        HRESULT Present(HANDLE /*shutdownEvent*/) noexcept override { return S_OK; }
        HRESULT ScrollFrame() noexcept override { return S_OK; }

        HRESULT Invalidate(const til::rect* region) noexcept override
        {
            ++invalidations;
            rows.first = std::min<uint32_t>(rows.first, gsl::narrow_cast<uint16_t>(region->top));
            rows.second = std::max<uint32_t>(rows.second, gsl::narrow_cast<uint16_t>(region->bottom));
            return S_OK;
        }

        HRESULT InvalidateScroll(const til::point* delta) noexcept override
        {
            ++scrolls;
            scrollDelta += *delta;
            if (delta->x)
            {
                rows = { 0, RowMax };
            }
            if (const auto dy = delta->y)
            {
                if (dy < 0)
                {
                    rows.first = gsl::narrow_cast<uint32_t>(std::clamp<int>(gsl::narrow_cast<int>(rows.first) + dy, 0, RowMax));
                    rows.second = gsl::narrow_cast<uint32_t>(_height);
                }
                else
                {
                    rows.first = 0;
                    rows.second = gsl::narrow_cast<uint32_t>(std::clamp<int>(gsl::narrow_cast<int>(rows.second) + dy, 0, RowMax));
                }
            }
            return S_OK;
        }

        HRESULT InvalidateAll() noexcept override
        {
            rows = { 0, RowMax };
            return S_OK;
        }

        HRESULT NotifyNewText(const std::wstring_view text) noexcept override
        try
        {
            newText.append(text);
            newText.push_back(L'\n');
            return S_OK;
        }
        CATCH_RETURN()

        HRESULT InvalidateCursor(const til::rect* /*region*/) noexcept override { return S_OK; }
        HRESULT InvalidateSystem(const til::rect* /*region*/) noexcept override { return S_OK; }
        HRESULT PaintBackground() noexcept override { return S_OK; }
        HRESULT PaintBufferLine(std::span<const Cluster> /*clusters*/, til::point /*coord*/, bool /*trimLeft*/) noexcept override { return S_OK; }
        HRESULT PaintBufferGridLines(GridLineSet /*lines*/, COLORREF /*gridlineColor*/, COLORREF /*underlineColor*/, size_t /*length*/, til::point /*position*/) noexcept override { return S_OK; }
        HRESULT PaintSelection(const til::rect& /*rect*/) noexcept override { return S_OK; }
        HRESULT PaintCursor(const CursorOptions& /*options*/) noexcept override { return S_OK; }
        HRESULT UpdateDrawingBrushes(const TextAttribute& /*textAttributes*/, const RenderSettings& /*renderSettings*/, gsl::not_null<IRenderData*> /*renderData*/, bool /*usingSoftFont*/, bool /*isSettingDefaultBrushes*/) noexcept override { return S_OK; }
        HRESULT UpdateFont(const FontInfoDesired& /*desired*/, _Out_ FontInfo& /*actual*/) noexcept override { return S_OK; }
        HRESULT UpdateDpi(int /*dpi*/) noexcept override { return S_OK; }
        HRESULT UpdateViewport(const til::inclusive_rect& /*viewport*/) noexcept override { return S_OK; }
        HRESULT GetProposedFont(const FontInfoDesired& /*desired*/, _Out_ FontInfo& /*actual*/, int /*dpi*/) noexcept override { return S_OK; }
        HRESULT GetDirtyArea(std::span<const til::rect>& area) noexcept override
        {
            area = { &_dirty, 1 };
            return S_OK;
        }
        HRESULT GetFontSize(_Out_ til::size* const fontSize) noexcept override
        {
            *fontSize = { 10, 20 };
            return S_OK;
        }
        HRESULT IsGlyphWideByFont(std::wstring_view /*glyph*/, _Out_ bool* const isWide) noexcept override
        {
            *isWide = false;
            return S_OK;
        }
        void UpdateHyperlinkHoveredId(const uint16_t /*hoveredId*/) noexcept override {}

        Rows rows = RowsNone;
        size_t invalidations = 0;
        size_t scrolls = 0;
        // Sum of all InvalidateScroll deltas: Atlas applies them additively (scrollOffset += dy,
        // monotonic clamps), so the rendered result depends on this sum, not on the call count.
        til::point scrollDelta;
        std::wstring newText;
        std::vector<Rows> paintedRows;

    protected:
        HRESULT _DoUpdateTitle(const std::wstring_view /*newTitle*/) noexcept override { return S_OK; }

    private:
        bool _optIn;
        til::CoordType _height;
        til::rect _dirty;
    };

    class DeferRenderFixture
    {
    public:
        static constexpr til::CoordType Height = 6;

        explicit DeferRenderFixture(const bool optIn, const til::CoordType history = 0, const uint8_t mutation = Renderer::DeferMutationNone) :
            engine{ optIn, Height },
            terminal{ Terminal::TestDummyMarker{} },
            renderer{ &terminal }
        {
            renderer.SetDeferMutationForTesting(mutation);
            renderer.AddRenderEngine(&engine);
            terminal.Create({ 20, Height }, history, renderer);
            Settle();
        }

        ~DeferRenderFixture()
        {
            renderer.TriggerTeardown();
        }

        // Paint once (on this thread) so dirty state, _redraw and the logs start clean.
        void Settle()
        {
            renderer.TriggerRedrawAll();
            THROW_IF_FAILED(renderer.PaintFrame());
            engine.ResetLog();
        }

        // The production write path: ControlCore holds the write lock around Terminal::Write.
        void Write(const std::wstring_view text)
        {
            const auto lock = terminal.LockForWriting();
            terminal.Write(text);
        }

        DeferRowModelEngine engine;
        Terminal terminal;
        DummyRenderer renderer;
    };

    constexpr std::wstring_view DeferCursorModeWrite{ L"\x1b[2;3Hab\x1b[4;1Hcd\x1b[1;7Hef" };
}

namespace TerminalCoreUnitTests
{
#define WCS(x) WCSHELPER(x)
#define WCSHELPER(x) L## #x

    class TerminalApiTest
    {
        TEST_CLASS(TerminalApiTest);

        TEST_METHOD(SetColorTableEntry);

        TEST_METHOD(CursorVisibilityViaStateMachine);

        // Terminal::_WriteBuffer used to enter infinite loops under certain conditions.
        // This test ensures that Terminal::_WriteBuffer doesn't get stuck when
        // PrintString() is called with more code units than the buffer width.
        TEST_METHOD(PrintStringOfSurrogatePairs);

        TEST_METHOD(AddHyperlink);
        TEST_METHOD(AddHyperlinkCustomId);
        TEST_METHOD(AddHyperlinkCustomIdDifferentUri);

        TEST_METHOD(SetTaskbarProgress);
        TEST_METHOD(SetWorkingDirectory);
        TEST_METHOD(RepeatedAltBufferEntryKeepsLiveSize);

        TEST_METHOD(GetCellSizeFallsBackWhenFontUnset);

        TEST_METHOD(DirectImageRendererPreservesSharedSurfaceGeometryAndLifetime);
        TEST_METHOD(KittyAnimationSurvivesFontAndRendererRefresh);
        TEST_METHOD(KittyPlaceholderRendersInRealTerminal);
        TEST_METHOD(KittyImageRowCarriesEachCellsBackgroundColor);
        TEST_METHOD(RendererRetriesImagePreparationFailure);
        TEST_METHOD(RendererRedrawClipsInvisibleRows);
        TEST_METHOD(KittyPlaceholderSuppressesGlyphOnPaintAndRepaint);
        TEST_METHOD(KittyPlaceholderLeavesUnrecognizedTextUntouched);
        TEST_METHOD(KittyPlaceholderSuppressesGlyphAfterResize);
        TEST_METHOD(KittyPlaceholderSuppressesGlyphAfterScroll);
        // Kitty graphics file-transmission host I/O (t=f / t=t). These exercise the real
        // filesystem path of Terminal::ReadLocalFile (the shared til::read_file_as_bytes
        // helper), including the security gates that the adapter-level mock cannot cover.
        TEST_METHOD(ReadLocalFileReadsFromTemp);
        TEST_METHOD(ReadLocalFileMarkerGatesDeletion);
        TEST_METHOD(ReadLocalFileOffsetAndSizeSlice);
        TEST_METHOD(ReadLocalFileOversizeSizeClampsToEof);
        TEST_METHOD(ReadLocalFileRejectsInvalidPaths);
        TEST_METHOD(ReadLocalFileNormalizesWin32Path);
        TEST_METHOD(ReadLocalFileRejectsIntermediateJunction);
        TEST_METHOD(ReadLocalFileRejectsCharDevice);
        TEST_METHOD(ReadLocalFileCapsAtMaxBytes);
        TEST_METHOD(ReadLocalFileFailedReadKeepsTempFile);

        // Kitty graphics shared-memory host I/O (t=s).
        TEST_METHOD(ReadSharedMemoryCopiesSliceAndCloses);
        TEST_METHOD(ReadSharedMemoryCapsAtMaxBytes);
        TEST_METHOD(ReadSharedMemoryRejectsUnsafeNames);
        TEST_METHOD(ReadSharedMemoryMissingFails);
        TEST_METHOD(ReadSharedMemoryRejectsOffsetPastEnd);
        TEST_METHOD(ReadSharedMemoryRejectsReservedPages);
        TEST_METHOD(ReadSharedMemoryRejectsPartiallyCommittedMapping);

        // In-process direct write (GH#14000): the snapshot conhost uses to recover readback coherence.
        TEST_METHOD(InprocSnapshotTracksDivergence);

        TEST_METHOD(CrLfAndCsiFastPathsMatchSplitProcessing);

        // .103 scoped redraw deferral (Terminal::Write coalesces row invalidations).
        TEST_METHOD(DeferredRedrawMatchesImmediateInvalidation);
        TEST_METHOD(DeferredRedrawScrollBetweenPrintsMatchesImmediate);
        TEST_METHOD(DeferredRedrawMutationsDiverge);
        TEST_METHOD(DeferredRedrawNotifiesPaintOncePerScope);
        TEST_METHOD(DeferredRedrawNonAllowlistedEngineStaysImmediate);
        TEST_METHOD(DeferredRedrawFlushesBeforeLockSuspension);
        TEST_METHOD(DeferredRedrawCrossedSuspensionKeepsOwnership);
        TEST_METHOD(DeferredRotationScrollCoalescesAsSuperset);
        TEST_METHOD(DeferredRotationScrollMarginsAndAltBufferStayPerLine);
        TEST_METHOD(PatternRunsMatchPointQueriesWithOverlapsAndScroll);
        TEST_METHOD(PatternRunsFollowWrappedUrlsAndInvalidation);
        TEST_METHOD(RendererPatternRunsSplitTextAndHover);
        TEST_METHOD(PatternRunsMidRowUrl);
        TEST_METHOD(PatternRunsUrlAtRowEnd);
        TEST_METHOD(PatternRunsWrappedUrl);
        TEST_METHOD(PatternRunsOverlappingAndAdjacentIds);
        TEST_METHOD(PatternRunsEmptyTreeAfterClear);
    };
};

using namespace TerminalCoreUnitTests;

namespace
{
    void VerifyPatternRuns(Terminal& terminal)
    {
        const auto viewport = terminal.GetViewport();
        const auto width = terminal.GetTextBuffer().GetSize().Width();
        for (til::CoordType y = 0; y < viewport.Height(); ++y)
        {
            const auto runs = terminal.GetPatternRuns(y);
            til::CoordType begin = 0;
            for (const auto& run : runs)
            {
                VERIFY_IS_TRUE(run.end > begin && run.end <= width);
                begin = run.end;
            }
            VERIFY_IS_TRUE(runs.empty() || begin == width);
            for (til::CoordType x = 0; x < width; ++x)
            {
                const auto run = std::ranges::find_if(runs, [=](const auto& candidate) { return x < candidate.end; });
                const auto expected = terminal.GetPatternId({ x, y });
                VERIFY_IS_TRUE(run == runs.end() ? expected.empty() : run->ids == expected);
            }
        }
    }
}

void TerminalApiTest::PatternRunsMatchPointQueriesWithOverlapsAndScroll()
{
    KittyRenderFixture f{ { 80, 6 }, 32 };
    const auto lock = f.terminal.LockForWriting();
    for (auto i = 0; i < 15; ++i)
    {
        f.terminal.Write(L"filler\r\n");
    }
    const auto top = f.terminal.GetViewport().Top();
    VERIFY_IS_TRUE(top > 0);
    using Tree = interval_tree::IntervalTree<til::point, size_t>;
    Tree::interval_vector intervals{
        { { 0, top }, { 80, top }, 1 },
        { { 3, top }, { 9, top + 2 }, 2 },
        { { 9, top + 2 }, { 17, top + 2 }, 3 },
        { { 20, top + 2 }, { 20, top + 2 }, 4 },
    };
    for (til::CoordType i = 0; i < 100; ++i)
    {
        const auto y = top + i % 6;
        intervals.emplace_back(til::point{ i % 70, y }, til::point{ i % 70 + 7, y }, i % 5);
    }
    const Tree patterns{ std::move(intervals) };
    f.terminal._patternIntervalTree = patterns;
    VerifyPatternRuns(f.terminal);
    f.terminal.UserScrollViewport(top - 2);
    f.terminal._patternIntervalTree = patterns;
    VerifyPatternRuns(f.terminal);
}

void TerminalApiTest::PatternRunsMidRowUrl()
{
    KittyRenderFixture f{ { 40, 6 }, 0 };
    const auto lock = f.terminal.LockForWriting();
    f.terminal._detectURLs = true;
    f.terminal.Write(L"before https://example.com/a after");
    f.terminal.UpdatePatternsUnderLock();
    const auto runs = f.terminal.GetPatternRuns(0);
    VERIFY_ARE_EQUAL(size_t{ 3 }, runs.size());
    VERIFY_ARE_EQUAL(7, runs[0].end);
    VERIFY_IS_TRUE(runs[0].ids.empty());
    VERIFY_ARE_EQUAL(28, runs[1].end);
    VERIFY_IS_FALSE(runs[1].ids.empty());
    VERIFY_IS_TRUE(runs[2].ids.empty());
    VerifyPatternRuns(f.terminal);
}

void TerminalApiTest::PatternRunsUrlAtRowEnd()
{
    KittyRenderFixture f{ { 40, 6 }, 0 };
    const auto lock = f.terminal.LockForWriting();
    f.terminal._detectURLs = true;
    f.terminal.Write(L"                   https://example.com/a");
    f.terminal.UpdatePatternsUnderLock();
    const auto runs = f.terminal.GetPatternRuns(0);
    VERIFY_ARE_EQUAL(size_t{ 2 }, runs.size());
    VERIFY_ARE_EQUAL(19, runs[0].end);
    VERIFY_ARE_EQUAL(40, runs[1].end);
    VERIFY_IS_FALSE(runs[1].ids.empty());
    VERIFY_IS_TRUE(f.terminal.GetPatternId({ 0, 1 }).empty());
    VerifyPatternRuns(f.terminal);
}

void TerminalApiTest::PatternRunsWrappedUrl()
{
    KittyRenderFixture f{ { 20, 6 }, 0 };
    const auto lock = f.terminal.LockForWriting();
    f.terminal._detectURLs = true;
    f.terminal.Write(L"before https://example.com/a/long/path/which/wraps/across/more/than/two/rows after");
    f.terminal.UpdatePatternsUnderLock();
    for (til::CoordType y = 1; y <= 2; ++y)
    {
        const auto runs = f.terminal.GetPatternRuns(y);
        VERIFY_ARE_EQUAL(size_t{ 1 }, runs.size());
        VERIFY_ARE_EQUAL(20, runs.front().end);
        VERIFY_IS_FALSE(runs.front().ids.empty());
    }
    VerifyPatternRuns(f.terminal);
}

void TerminalApiTest::PatternRunsOverlappingAndAdjacentIds()
{
    KittyRenderFixture f{ { 20, 4 }, 0 };
    const auto lock = f.terminal.LockForWriting();
    using Tree = interval_tree::IntervalTree<til::point, size_t>;
    f.terminal._patternIntervalTree = Tree{ Tree::interval_vector{
        { { 2, 0 }, { 6, 0 }, 1 },
        { { 4, 0 }, { 8, 0 }, 2 },
        { { 8, 0 }, { 10, 0 }, 3 },
    } };
    const auto runs = f.terminal.GetPatternRuns(0);
    VERIFY_ARE_EQUAL(size_t{ 6 }, runs.size());
    VERIFY_IS_TRUE(runs[2].ids == (std::vector<size_t>{ 1, 2 }));
    VERIFY_ARE_EQUAL(6, runs[2].end);
    VERIFY_IS_TRUE(runs[3].ids == (std::vector<size_t>{ 2 }));
    VERIFY_ARE_EQUAL(8, runs[3].end);
    VERIFY_IS_TRUE(runs[4].ids == (std::vector<size_t>{ 3 }));
    VERIFY_ARE_EQUAL(10, runs[4].end);
    VerifyPatternRuns(f.terminal);
}

void TerminalApiTest::PatternRunsEmptyTreeAfterClear()
{
    KittyRenderFixture f{ { 40, 6 }, 0 };
    const auto lock = f.terminal.LockForWriting();
    VERIFY_IS_TRUE(f.terminal.GetPatternRuns(0).empty());
    f.terminal._detectURLs = true;
    f.terminal.Write(L"https://example.com/a");
    f.terminal.UpdatePatternsUnderLock();
    VERIFY_IS_FALSE(f.terminal.GetPatternRuns(0).empty());
    f.terminal._clearPatternTree();
    VERIFY_IS_TRUE(f.terminal.GetPatternRuns(0).empty());
    VerifyPatternRuns(f.terminal);
}

void TerminalApiTest::PatternRunsFollowWrappedUrlsAndInvalidation()
{
    KittyRenderFixture f{ { 40, 6 }, 32 };
    const auto lock = f.terminal.LockForWriting();
    f.terminal._detectURLs = true;
    f.terminal.Write(L"before https://example.com/a/long/path/which/wraps/across/rows after\r\nhttp://example.org/end plain");
    f.terminal.UpdatePatternsUnderLock();
    VERIFY_IS_FALSE(f.terminal.GetPatternId({ 8, 0 }).empty());
    VerifyPatternRuns(f.terminal);
    for (auto i = 0; i < 10; ++i)
    {
        f.terminal.Write(L"\r\nplain");
    }
    f.terminal.UserScrollViewport(0);
    f.terminal.UpdatePatternsUnderLock();
    VerifyPatternRuns(f.terminal);
    f.terminal._clearPatternTree();
    VERIFY_IS_TRUE(f.terminal.GetPatternRuns(0).empty());
}

void TerminalApiTest::RendererPatternRunsSplitTextAndHover()
{
    KittyRenderFixture f{ { 20, 4 }, 0 };
    {
        const auto lock = f.terminal.LockForWriting();
        f.terminal.Write(L"abcdefghijklmnop");
        using Tree = interval_tree::IntervalTree<til::point, size_t>;
        f.terminal._patternIntervalTree = Tree{ Tree::interval_vector{
            { { 2, 0 }, { 5, 0 }, 1 },
            { { 7, 0 }, { 9, 0 }, 2 },
        } };
        f.renderer.UpdateLastHoveredInterval(Tree::interval{ { 2, 0 }, { 5, 0 }, 1 });
    }
    f.Repaint();
    std::vector<til::CoordType> starts;
    for (const auto point : f.engine.lineStarts)
    {
        if (point.y == 0)
        {
            starts.push_back(point.x);
        }
    }
    VERIFY_IS_TRUE(starts == (std::vector<til::CoordType>{ 0, 2, 5, 7, 9 }));
    VERIFY_IS_TRUE(std::ranges::any_of(f.engine.gridLines, [](const auto& line) {
        return line.first == til::point{ 2, 0 } && line.second.test(GridLines::Underline);
    }));
    VERIFY_IS_FALSE(std::ranges::any_of(f.engine.gridLines, [](const auto& line) {
        return line.first == til::point{ 5, 0 } && line.second.test(GridLines::Underline);
    }));
}

void TerminalApiTest::DeferredRedrawMatchesImmediateInvalidation()
{
    // Cursor-mode CUP/print, CRLF scrolling past the viewport, SGR, a scroll region,
    // erase-all and a title change (an engine-call barrier) in the middle of a write.
    static constexpr std::array<std::wstring_view, 6> inputs{
        DeferCursorModeWrite,
        L"one\r\ntwo\r\nthree\r\nfour\r\nfive\r\nsix\r\nseven\r\neight",
        L"\x1b[1;31mred\x1b[0m\x1b[3;10H\x1b[7mx\x1b[0m\x1b[6;1Hz",
        L"\x1b[2;4r\x1b[4;1H\n\nX\x1b[r\x1b[5;5HY",
        L"abc\x1b[2J\x1b[3;3Hq",
        L"\x1b[2;2Ha\x1b]0;title\x07\x1b[5;2Hb",
    };
    for (const auto history : { 0, 8 })
    {
        for (const auto input : inputs)
        {
            DeferRenderFixture immediate{ false, history };
            DeferRenderFixture deferred{ true, history };
            immediate.Write(input);
            deferred.Write(input);

            VERIFY_IS_TRUE(immediate.engine.rows == deferred.engine.rows, L"same dirty rows after the write");
            // C1 coalesces full-page rotation scrolls inside the scope into one summed call.
            VERIFY_ARE_EQUAL(immediate.engine.scrollDelta, deferred.engine.scrollDelta, L"same total scroll");
            VERIFY_IS_TRUE(deferred.engine.scrolls <= immediate.engine.scrolls);
            VERIFY_IS_TRUE((immediate.engine.scrolls == 0) == (deferred.engine.scrolls == 0), L"a scroll is never dropped");
            VERIFY_ARE_EQUAL(immediate.engine.newText, deferred.engine.newText, L"text notifications are neither suppressed nor reordered");
            VERIFY_IS_TRUE(deferred.engine.invalidations <= immediate.engine.invalidations);

            THROW_IF_FAILED(immediate.renderer.PaintFrame());
            THROW_IF_FAILED(deferred.renderer.PaintFrame());
            VERIFY_IS_TRUE(immediate.engine.paintedRows == deferred.engine.paintedRows, L"same rows painted");
        }
    }

    // Batching actually happens: several prints in one write reach the engine once.
    DeferRenderFixture immediate{ false };
    DeferRenderFixture deferred{ true };
    immediate.Write(DeferCursorModeWrite);
    deferred.Write(DeferCursorModeWrite);
    VERIFY_IS_TRUE(immediate.engine.invalidations > 1);
    VERIFY_ARE_EQUAL(size_t{ 1 }, deferred.engine.invalidations);
    VERIFY_IS_TRUE(immediate.engine.rows == deferred.engine.rows);

    // Rotation scrolls actually coalesce: 8 lines in a 6-row page without history rotate twice.
    DeferRenderFixture rotImmediate{ false };
    DeferRenderFixture rotDeferred{ true };
    rotImmediate.Write(inputs[1]);
    rotDeferred.Write(inputs[1]);
    VERIFY_ARE_EQUAL(size_t{ 2 }, rotImmediate.engine.scrolls);
    VERIFY_ARE_EQUAL(size_t{ 1 }, rotDeferred.engine.scrolls);
    VERIFY_ARE_EQUAL(til::point(0, -2), rotDeferred.engine.scrollDelta);
    VERIFY_IS_TRUE(rotImmediate.engine.rows == rotDeferred.engine.rows);
}

namespace
{
    // Inside one scope: print on row 3, scroll the engines down by one, print on row 1.
    DeferRowModelEngine::Rows DeferScrollBetweenPrints(const bool optIn, const uint8_t mutation)
    {
        using Microsoft::Console::Types::Viewport;
        DeferRenderFixture f{ optIn, 0, mutation };
        const auto lock = f.terminal.LockForWriting();
        {
            const Renderer::DeferredRedrawScope scope{ f.renderer };
            f.renderer.TriggerRedraw(Viewport::FromExclusive({ 0, 3, 5, 4 }));
            const til::point delta{ 0, 1 };
            f.renderer.TriggerScroll(&delta);
            f.renderer.TriggerRedraw(Viewport::FromExclusive({ 0, 1, 5, 2 }));
        }
        return f.engine.rows;
    }

    // Inside one scope: print on row 2, then paint on the owner thread before the scope closes.
    DeferRowModelEngine::Rows DeferPaintInsideScope(const bool optIn, const uint8_t mutation)
    {
        using Microsoft::Console::Types::Viewport;
        DeferRenderFixture f{ optIn, 0, mutation };
        const auto lock = f.terminal.LockForWriting();
        const Renderer::DeferredRedrawScope scope{ f.renderer };
        f.renderer.TriggerRedraw(Viewport::FromExclusive({ 0, 2, 5, 3 }));
        THROW_IF_FAILED(f.renderer.PaintFrame());
        return f.engine.paintedRows.back();
    }
}

void TerminalApiTest::DeferredRedrawScrollBetweenPrintsMatchesImmediate()
{
    const auto expected = DeferScrollBetweenPrints(false, Renderer::DeferMutationNone);
    VERIFY_IS_TRUE(expected == (DeferRowModelEngine::Rows{ 0, 5 }), L"Atlas row model: [3,4) -> scroll +1 -> [0,5) -> u [1,2)");
    VERIFY_IS_TRUE(DeferScrollBetweenPrints(true, Renderer::DeferMutationNone) == expected);
}

void TerminalApiTest::DeferredRedrawMutationsDiverge()
{
    // Each flush point is load-bearing: removing any one of them changes what the engine sees.
    {
        DeferRenderFixture immediate{ false };
        DeferRenderFixture deferred{ true };
        DeferRenderFixture mutated{ true, 0, Renderer::DeferMutationSkipScopeExitFlush };
        constexpr std::wstring_view input{ L"\x1b[3;1Hx" };
        immediate.Write(input);
        deferred.Write(input);
        mutated.Write(input);
        VERIFY_IS_TRUE(deferred.engine.rows == immediate.engine.rows);
        VERIFY_IS_FALSE(mutated.engine.rows == immediate.engine.rows, L"dropping the scope-exit flush must lose the write's rows");
    }

    const auto scrollExpected = DeferScrollBetweenPrints(false, Renderer::DeferMutationNone);
    VERIFY_IS_FALSE(DeferScrollBetweenPrints(true, Renderer::DeferMutationSkipPreEngineFlush) == scrollExpected,
                    L"dropping the pre-scroll flush must shift the pending rows wrongly");

    const auto paintExpected = DeferPaintInsideScope(false, Renderer::DeferMutationNone);
    VERIFY_IS_TRUE(paintExpected == (DeferRowModelEngine::Rows{ 2, 3 }));
    VERIFY_IS_TRUE(DeferPaintInsideScope(true, Renderer::DeferMutationNone) == paintExpected);
    VERIFY_IS_FALSE(DeferPaintInsideScope(true, Renderer::DeferMutationSkipPaintFlush) == paintExpected,
                    L"dropping the post-lock paint flush must paint without the pending rows");
}

void TerminalApiTest::DeferredRedrawNotifiesPaintOncePerScope()
{
    using Microsoft::Console::Types::Viewport;
    DeferRenderFixture f{ true };
    {
        const auto lock = f.terminal.LockForWriting();
        const auto before = f.renderer.PaintNotificationsForTesting();
        {
            const Renderer::DeferredRedrawScope scope{ f.renderer };
            for (til::CoordType y = 0; y < 4; ++y)
            {
                f.renderer.TriggerRedraw(Viewport::FromExclusive({ 0, y, 3, y + 1 }));
            }
            VERIFY_ARE_EQUAL(before, f.renderer.PaintNotificationsForTesting(), L"no wake while the scope is open");
            VERIFY_ARE_EQUAL(size_t{ 0 }, f.engine.invalidations);
        }
        VERIFY_ARE_EQUAL(before + 1, f.renderer.PaintNotificationsForTesting(), L"exactly one false->true wake at scope exit");
        VERIFY_ARE_EQUAL(size_t{ 1 }, f.engine.invalidations);
        VERIFY_IS_TRUE(f.engine.rows == (DeferRowModelEngine::Rows{ 0, 4 }));
    }

    f.Settle();
    const auto before = f.renderer.PaintNotificationsForTesting();
    f.Write(DeferCursorModeWrite);
    VERIFY_ARE_EQUAL(before + 1, f.renderer.PaintNotificationsForTesting());
}

void TerminalApiTest::DeferredRedrawNonAllowlistedEngineStaysImmediate()
{
    using Microsoft::Console::Types::Viewport;
    {
        DeferRowModelEngine other{ false, DeferRenderFixture::Height };
        DeferRenderFixture immediate{ false };
        DeferRenderFixture mixed{ true };
        mixed.renderer.AddRenderEngine(&other);
        mixed.Settle();
        immediate.Write(DeferCursorModeWrite);
        mixed.Write(DeferCursorModeWrite);
        VERIFY_ARE_EQUAL(immediate.engine.invalidations, mixed.engine.invalidations, L"any non-allowlisted engine disables deferral");
        VERIFY_IS_TRUE(immediate.engine.rows == mixed.engine.rows);
    }

    // An engine added mid-scope flushes the pending union first; later rects go out immediately.
    DeferRowModelEngine late{ false, DeferRenderFixture::Height };
    DeferRenderFixture f{ true };
    const auto lock = f.terminal.LockForWriting();
    const Renderer::DeferredRedrawScope scope{ f.renderer };
    f.renderer.TriggerRedraw(Viewport::FromExclusive({ 0, 1, 3, 2 }));
    VERIFY_ARE_EQUAL(size_t{ 0 }, f.engine.invalidations);
    f.renderer.AddRenderEngine(&late);
    VERIFY_ARE_EQUAL(size_t{ 1 }, f.engine.invalidations);
    VERIFY_IS_TRUE(f.engine.rows == (DeferRowModelEngine::Rows{ 1, 2 }));
    f.renderer.TriggerRedraw(Viewport::FromExclusive({ 0, 3, 3, 4 }));
    VERIFY_ARE_EQUAL(size_t{ 2 }, f.engine.invalidations);
    VERIFY_ARE_EQUAL(size_t{ 1 }, late.invalidations);
    VERIFY_IS_TRUE(late.rows == (DeferRowModelEngine::Rows{ 3, 4 }));
}

void TerminalApiTest::DeferredRedrawFlushesBeforeLockSuspension()
{
    // DECPS reaches ControlCore::_terminalPlayMidiNote, which suspends the write lock in
    // the middle of Terminal::Write. Another thread may then scroll the engines, so a
    // rectangle still pending across the suspension would be in a stale coordinate basis.
    const auto run = [](const bool optIn) {
        DeferRenderFixture f{ optIn };
        size_t invalidationsAtSuspend = 0;
        f.terminal.SetPlayMidiNoteCallback([&](const int, const int, const std::chrono::microseconds) {
            const auto suspension = f.terminal.SuspendLock();
            invalidationsAtSuspend = f.engine.invalidations;
            std::thread other{ [&] {
                const auto lock = f.terminal.LockForWriting();
                const til::point delta{ 0, 1 };
                f.renderer.TriggerScroll(&delta);
            } };
            other.join();
        });
        f.Write(L"\x1b[3;1Hx\x1b[0;0;0,~\x1b[1;1Hy");
        return std::pair{ invalidationsAtSuspend, f.engine.rows };
    };

    const auto [immediateAtSuspend, immediateRows] = run(false);
    const auto [deferredAtSuspend, deferredRows] = run(true);
    VERIFY_IS_TRUE(immediateAtSuspend > 0);
    VERIFY_IS_TRUE(deferredAtSuspend > 0, L"the pending union must reach the engines before the lock is suspended");
    VERIFY_IS_TRUE(deferredRows == immediateRows, L"rows written before and after the suspended scroll keep their own coordinate basis");
}

void TerminalApiTest::DeferredRedrawCrossedSuspensionKeepsOwnership()
{
    // A opens the owner scope and suspends (MIDI); B then takes the lock, opens its own
    // DeferredRedrawScope and suspends too. A resumes, queues a row and must flush it at its own outermost
    // scope exit, before releasing the lock. B's scope must not count toward A's depth, else
    // the union would outlive A's lock and be flushed later by B in a post-scroll basis.
    struct Result
    {
        size_t invalidationsBeforeAExit;
        size_t invalidationsAfterAExit;
        DeferRowModelEngine::Rows rowsAfterAExit;
        DeferRowModelEngine::Rows finalRows;
    };
    const auto run = [](const bool optIn) {
        DeferRenderFixture f{ optIn };
        Result r{};
        wil::slim_event_manual_reset bSuspended;
        wil::slim_event_manual_reset bResume;
        std::thread b;
        // B must not call Terminal::Write here: A is suspended inside StateMachine::ProcessString, whose
        // per-call parse state lives in members, so a nested parse on B would corrupt A's (build17 0xC0000409).
        // B instead opens its write scope directly on the renderer under the lock, like a second
        // lock-holder (UI thread) would, then suspends inside it and finally scrolls and redraws.
        f.terminal.SetPlayMidiNoteCallback([&](const int, const int, const std::chrono::microseconds) {
            const auto suspension = f.terminal.SuspendLock();
            b = std::thread{ [&] {
                const auto lock = f.terminal.LockForWriting();
                const Renderer::DeferredRedrawScope scope{ f.renderer };
                {
                    const auto bSuspension = f.terminal.SuspendLock();
                    bSuspended.SetEvent();
                    bResume.wait();
                }
                // Back under the lock, still inside B's scope: scroll the engines, then touch row 4.
                const til::point delta{ 0, 1 };
                f.renderer.TriggerScroll(&delta);
                f.renderer.TriggerRedraw(Microsoft::Console::Types::Viewport::FromDimensions({ 0, 4 }, { 20, 1 }));
            } };
            bSuspended.wait();
            r.invalidationsBeforeAExit = f.engine.invalidations;
        });
        f.Write(L"\x1b[3;1Hx\x1b[0;0;0,~\x1b[1;1Hy");
        // A has released the lock; B is still suspended inside its own scope.
        r.invalidationsAfterAExit = f.engine.invalidations;
        r.rowsAfterAExit = f.engine.rows;
        bResume.SetEvent();
        b.join();
        r.finalRows = f.engine.rows;
        return r;
    };

    const auto immediate = run(false);
    const auto deferred = run(true);
    VERIFY_IS_TRUE(deferred.invalidationsAfterAExit > deferred.invalidationsBeforeAExit,
                   L"A must flush its post-resume union at its own final scope exit");
    VERIFY_IS_TRUE(deferred.rowsAfterAExit == immediate.rowsAfterAExit, L"A's rows are delivered before A releases the lock");
    VERIFY_IS_TRUE(deferred.finalRows == immediate.finalRows, L"B's scroll shifts A's rows exactly as on the immediate path");
}

namespace
{
    struct RotationRun
    {
        DeferRowModelEngine::Rows rows{};
        size_t scrolls{};
        std::vector<DeferRowModelEngine::Rows> paintedRows;
        std::vector<std::wstring> text;
        til::point shiftedAnchor;
        til::point shiftedEnd;
        til::point anchor;
        til::point end;
        std::vector<til::point_span> spans;
    };

    bool RowsCover(const DeferRowModelEngine::Rows& outer, const DeferRowModelEngine::Rows& inner)
    {
        return inner.first >= inner.second || (outer.first <= inner.first && outer.second >= inner.second);
    }

    // write -> rotation scroll -> write -> rotation scroll -> selection, all inside one DeferredRedrawScope.
    // A selection exists before the scope so the renderer's previous-selection rects are scrolled too.
    RotationRun RunRotationInterleave(const bool optIn, const uint8_t mutation, const std::span<const std::wstring_view> writes)
    {
        DeferRenderFixture f{ optIn, 0, mutation };
        {
            const auto lock = f.terminal.LockForWriting();
            f.terminal.SetSelectionAnchor({ 2, 4 });
            f.terminal.SetSelectionEnd({ 8, 5 });
            f.renderer.TriggerSelection();
        }
        RotationRun r{};
        f.Settle();
        {
            const auto lock = f.terminal.LockForWriting();
            const Renderer::DeferredRedrawScope scope{ f.renderer };
            for (const auto w : writes)
            {
                f.terminal.Write(w);
            }
            r.shiftedAnchor = f.terminal.GetSelectionAnchor();
            r.shiftedEnd = f.terminal.GetSelectionEnd();
            f.terminal.SetSelectionAnchor({ 1, 1 });
            f.terminal.SetSelectionEnd({ 6, 3 });
            f.renderer.TriggerSelection();
        }
        r.rows = f.engine.rows;
        r.scrolls = f.engine.scrolls;
        THROW_IF_FAILED(f.renderer.PaintFrame());
        r.paintedRows = f.engine.paintedRows;
        const auto lock = f.terminal.LockForWriting();
        auto& buffer = f.terminal.GetTextBuffer();
        for (til::CoordType y = 0; y < buffer.GetSize().Height(); ++y)
        {
            r.text.emplace_back(buffer.GetRowByOffset(y).GetText());
        }
        r.anchor = f.terminal.GetSelectionAnchor();
        r.end = f.terminal.GetSelectionEnd();
        const auto spans = f.terminal.GetSelectionSpans();
        r.spans.assign(spans.begin(), spans.end());
        return r;
    }
}

void TerminalApiTest::DeferredRotationScrollCoalescesAsSuperset()
{
    // history 0: the viewport is the whole buffer, so a LF on the last row rotates it (TriggerRotationScroll).
    static constexpr std::array<std::wstring_view, 4> writes{
        L"\x1b[3;1Hab",
        L"\x1b[6;1Hrow\r\n",
        L"\x1b[2;5Hcd",
        L"\x1b[6;1H\r\nx\r\n\r\n",
    };
    const auto immediate = RunRotationInterleave(false, Renderer::DeferMutationNone, writes);
    const auto uncoalesced = RunRotationInterleave(true, Renderer::DeferMutationNoScrollCoalesce, writes);
    const auto coalesced = RunRotationInterleave(true, Renderer::DeferMutationNone, writes);

    VERIFY_IS_TRUE(uncoalesced.scrolls >= 4, L"the per-line path scrolls the engines once per rotation");
    VERIFY_IS_TRUE(coalesced.scrolls < uncoalesced.scrolls, L"rotations inside the scope are coalesced");
    for (const auto* baseline : { &immediate, &uncoalesced })
    {
        VERIFY_IS_TRUE(RowsCover(coalesced.rows, baseline->rows), L"dirty rows are a superset of the per-line path");
        VERIFY_ARE_EQUAL(baseline->paintedRows.size(), coalesced.paintedRows.size());
        for (size_t i = 0; i < coalesced.paintedRows.size(); ++i)
        {
            VERIFY_IS_TRUE(RowsCover(coalesced.paintedRows[i], baseline->paintedRows[i]), L"painted rows are a superset");
        }
        VERIFY_IS_TRUE(coalesced.text == baseline->text, L"buffer contents are identical");
        VERIFY_ARE_EQUAL(baseline->shiftedAnchor, coalesced.shiftedAnchor, L"rotation moves the prior selection identically");
        VERIFY_ARE_EQUAL(baseline->shiftedEnd, coalesced.shiftedEnd);
        VERIFY_ARE_EQUAL(baseline->anchor, coalesced.anchor);
        VERIFY_ARE_EQUAL(baseline->end, coalesced.end);
        VERIFY_IS_TRUE(coalesced.spans == baseline->spans, L"selection state is identical");
    }
}

void TerminalApiTest::DeferredRotationScrollMarginsAndAltBufferStayPerLine()
{
    // DECSTBM with a bottom margin above the page bottom, and the alt buffer: never coalesced.
    static constexpr std::array<std::wstring_view, 2> margins{ L"\x1b[1;4r\x1b[4;1Ha\r\nb\r\n", L"\x1b[4;1Hc\r\n\x1b[r" };
    static constexpr std::array<std::wstring_view, 2> alt{ L"\x1b[?1049h\x1b[6;1Ha\r\nb\r\n", L"\x1b[6;1Hc\r\n" };
    for (const auto writes : { std::span<const std::wstring_view>{ margins }, std::span<const std::wstring_view>{ alt } })
    {
        const auto uncoalesced = RunRotationInterleave(true, Renderer::DeferMutationNoScrollCoalesce, writes);
        const auto coalesced = RunRotationInterleave(true, Renderer::DeferMutationNone, writes);
        VERIFY_ARE_EQUAL(uncoalesced.scrolls, coalesced.scrolls);
        VERIFY_IS_TRUE(uncoalesced.rows == coalesced.rows);
        VERIFY_IS_TRUE(uncoalesced.paintedRows == coalesced.paintedRows);
        VERIFY_IS_TRUE(uncoalesced.text == coalesced.text);
    }
}
void TerminalApiTest::RendererRedrawClipsInvisibleRows()
{
    using Microsoft::Console::Types::Viewport;
    KittyRenderFixture fixture{ { 10, 4 }, 8 };
    auto& buffer = fixture.terminal.GetTextBuffer();
    buffer.GetCursor().SetPosition({ 0, 4 });
    buffer.SetCurrentLineRendition(LineRendition::DoubleWidth, TextAttribute{});

    fixture.engine.ResetInvalidation();
    fixture.renderer.TriggerRedraw(Viewport::FromExclusive({ 1, 3, 3, 5 }));
    VERIFY_ARE_EQUAL(size_t{ 1 }, fixture.engine.InvalidationCount());
    const til::rect clippedSingleWidth{ 1, 3, 3, 4 };
    VERIFY_IS_TRUE(fixture.engine.LastInvalidation() == clippedSingleWidth);

    fixture.engine.ResetInvalidation();
    fixture.renderer.TriggerRedraw(Viewport::FromExclusive({ 1, 4, 3, 5 }));
    fixture.renderer.TriggerRedraw(Viewport::FromExclusive({ 10, 0, 12, 1 }));
    VERIFY_ARE_EQUAL(size_t{ 0 }, fixture.engine.InvalidationCount());

    buffer.GetCursor().SetPosition({ 0, 2 });
    buffer.SetCurrentLineRendition(LineRendition::DoubleWidth, TextAttribute{});
    fixture.engine.ResetInvalidation();
    fixture.renderer.TriggerRedraw(Viewport::FromExclusive({ 1, 2, 3, 5 }));
    VERIFY_ARE_EQUAL(size_t{ 1 }, fixture.engine.InvalidationCount());
    const til::rect clippedDoubleWidth{ 1, 2, 6, 4 };
    VERIFY_IS_TRUE(fixture.engine.LastInvalidation() == clippedDoubleWidth);

    fixture.terminal._mutableViewport = Viewport::FromDimensions({ 0, 3 }, { 10, 4 });
    fixture.engine.ResetInvalidation();
    fixture.renderer.TriggerRedraw(Viewport::FromExclusive({ 1, 2, 3, 4 }));
    VERIFY_ARE_EQUAL(size_t{ 1 }, fixture.engine.InvalidationCount());
    const til::rect clippedAboveViewport{ 1, 0, 3, 1 };
    VERIFY_IS_TRUE(fixture.engine.LastInvalidation() == clippedAboveViewport);
}

void TerminalApiTest::InprocSnapshotTracksDivergence()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 10, 4 }, 0, renderer);
    auto lock = term.LockForWriting();

    InprocSnapshot::Data snapshot;
    term.Write(L"ab\x1b[31mc");
    VERIFY_IS_TRUE(term.CaptureInprocSnapshot(1, snapshot));
    VERIFY_ARE_EQUAL(10, snapshot.width);
    VERIFY_ARE_EQUAL(4, snapshot.height);
    VERIFY_ARE_EQUAL(3, snapshot.cursorX);
    VERIFY_ARE_EQUAL(0, snapshot.cursorY);
    VERIFY_ARE_EQUAL(uint64_t{ 0 }, snapshot.externalWrites);
    VERIFY_IS_TRUE(WI_IsFlagSet(snapshot.flags, InprocSnapshot::ParserGround));
    VERIFY_IS_FALSE(WI_IsFlagSet(snapshot.flags, InprocSnapshot::AltBuffer));
    VERIFY_IS_FALSE(snapshot.text.empty());
    const auto resizes = snapshot.resizes;

    // The Terminal parsed more connection output than the caller has accounted for: refuse.
    VERIFY_IS_FALSE(term.CaptureInprocSnapshot(2, snapshot));

    // A write that didn't come from the connection, and a reset, both count as divergence.
    term.Write(L"d");
    VERIFY_IS_TRUE(term.CaptureInprocSnapshot(1, snapshot));
    VERIFY_ARE_EQUAL(uint64_t{ 1 }, snapshot.externalWrites);
    term.HardResetWithoutErase();
    VERIFY_IS_TRUE(term.CaptureInprocSnapshot(2, snapshot));
    VERIFY_ARE_EQUAL(uint64_t{ 1 }, snapshot.externalWrites);

    // Parser continuation and the alternate buffer are reported.
    term.Write(L"\x1b[?1049h\x1b[3");
    VERIFY_IS_TRUE(term.CaptureInprocSnapshot(3, snapshot));
    VERIFY_IS_TRUE(WI_IsFlagSet(snapshot.flags, InprocSnapshot::AltBuffer));
    VERIFY_IS_FALSE(WI_IsFlagSet(snapshot.flags, InprocSnapshot::ParserGround));
    term.Write(L"1m\x1b[?1049l");
    VERIFY_IS_TRUE(term.CaptureInprocSnapshot(4, snapshot));
    VERIFY_IS_FALSE(WI_IsFlagSet(snapshot.flags, InprocSnapshot::AltBuffer));
    VERIFY_IS_TRUE(WI_IsFlagSet(snapshot.flags, InprocSnapshot::ParserGround));
    VERIFY_ARE_EQUAL(resizes, snapshot.resizes);

    // A resize is counted.
    VERIFY_SUCCEEDED(term.UserResize({ 12, 4 }));
    VERIFY_IS_TRUE(term.CaptureInprocSnapshot(4, snapshot));
    VERIFY_ARE_EQUAL(resizes + 1, snapshot.resizes);
    VERIFY_ARE_EQUAL(12, snapshot.width);

    // Content conhost can't represent is refused rather than approximated.
    term.Write(L"\x1b#6");
    VERIFY_IS_FALSE(term.CaptureInprocSnapshot(5, snapshot));
}

void TerminalApiTest::SetColorTableEntry()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    auto settings = winrt::make<MockTermSettings>(100, 100, 100);
    term.UpdateSettings(settings);

    VERIFY_NO_THROW(term._renderSettings.SetColorTableEntry(0, 100));
    VERIFY_NO_THROW(term._renderSettings.SetColorTableEntry(128, 100));
    VERIFY_NO_THROW(term._renderSettings.SetColorTableEntry(255, 100));

    VERIFY_THROWS(term._renderSettings.SetColorTableEntry(512, 100), std::exception);
}

// Terminal::_WriteBuffer used to enter infinite loops under certain conditions.
// This test ensures that Terminal::_WriteBuffer doesn't get stuck when
// PrintString() is called with more code units than the buffer width.
void TerminalApiTest::PrintStringOfSurrogatePairs()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 3, renderer);

    std::wstring text;
    text.reserve(600);

    for (size_t i = 0; i < 100; ++i)
    {
        text.append(L"𐐌𐐜𐐬");
    }

    struct Baton
    {
        HANDLE done;
        std::wstring text;
        Terminal* pTerm;
    } baton{
        CreateEventW(nullptr, TRUE, FALSE, L"done signal"),
        text,
        &term,
    };

    Log::Comment(L"Launching thread to write data.");
    const auto thread = CreateThread(
        nullptr,
        0,
        [](LPVOID data) -> DWORD {
            const auto& baton = *reinterpret_cast<Baton*>(data);
            Log::Comment(L"Writing data.");
            baton.pTerm->_stateMachine->ProcessString(baton.text);
            Log::Comment(L"Setting event.");
            SetEvent(baton.done);
            return 0;
        },
        (LPVOID)&baton,
        0,
        nullptr);

    Log::Comment(L"Waiting for the write.");
    switch (WaitForSingleObject(baton.done, 2000))
    {
    case WAIT_OBJECT_0:
        Log::Comment(L"Didn't get stuck. Success.");
        break;
    case WAIT_TIMEOUT:
        Log::Comment(L"Wait timed out. It got stuck.");
        Log::Result(WEX::Logging::TestResults::Failed);
        break;
    case WAIT_FAILED:
        Log::Comment(L"Wait failed for some reason. We didn't expect this.");
        Log::Result(WEX::Logging::TestResults::Failed);
        break;
    default:
        Log::Comment(L"Wait return code that no one expected. Fail.");
        Log::Result(WEX::Logging::TestResults::Failed);
        break;
    }

    TerminateThread(thread, 0);
    CloseHandle(baton.done);
    return;
}

void TerminalApiTest::CursorVisibilityViaStateMachine()
{
    // This is a nearly literal copy-paste of ScreenBufferTests::TestCursorIsOn, adapted for the Terminal
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    auto& tbi = *(term._mainBuffer);
    auto& stateMachine = *(term._stateMachine);
    auto& cursor = tbi.GetCursor();

    stateMachine.ProcessString(L"Hello World");
    VERIFY_IS_TRUE(cursor.IsBlinking());
    VERIFY_IS_TRUE(cursor.IsVisible());

    stateMachine.ProcessString(L"\x1b[?12l");
    VERIFY_IS_FALSE(cursor.IsBlinking());
    VERIFY_IS_TRUE(cursor.IsVisible());

    stateMachine.ProcessString(L"\x1b[?12h");
    VERIFY_IS_TRUE(cursor.IsBlinking());
    VERIFY_IS_TRUE(cursor.IsVisible());

    stateMachine.ProcessString(L"\x1b[?12l");
    VERIFY_IS_FALSE(cursor.IsBlinking());
    VERIFY_IS_TRUE(cursor.IsVisible());

    stateMachine.ProcessString(L"\x1b[?12h");
    VERIFY_IS_TRUE(cursor.IsBlinking());
    VERIFY_IS_TRUE(cursor.IsVisible());

    stateMachine.ProcessString(L"\x1b[?25l");
    VERIFY_IS_TRUE(cursor.IsBlinking());
    VERIFY_IS_FALSE(cursor.IsVisible());

    stateMachine.ProcessString(L"\x1b[?25h");
    VERIFY_IS_TRUE(cursor.IsBlinking());
    VERIFY_IS_TRUE(cursor.IsVisible());

    stateMachine.ProcessString(L"\x1b[?12;25l");
    VERIFY_IS_FALSE(cursor.IsBlinking());
    VERIFY_IS_FALSE(cursor.IsVisible());
}

void TerminalCoreUnitTests::TerminalApiTest::AddHyperlink()
{
    // This is a nearly literal copy-paste of ScreenBufferTests::TestAddHyperlink, adapted for the Terminal

    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    auto& tbi = *(term._mainBuffer);
    auto& stateMachine = *(term._stateMachine);

    // Process the opening osc 8 sequence
    stateMachine.ProcessString(L"\x1b]8;;test.url\x1b\\");
    VERIFY_IS_TRUE(tbi.GetCurrentAttributes().IsHyperlink());
    VERIFY_ARE_EQUAL(tbi.GetHyperlinkUriFromId(tbi.GetCurrentAttributes().GetHyperlinkId()), L"test.url");

    // Send any other text
    stateMachine.ProcessString(L"Hello World");
    VERIFY_IS_TRUE(tbi.GetCurrentAttributes().IsHyperlink());
    VERIFY_ARE_EQUAL(tbi.GetHyperlinkUriFromId(tbi.GetCurrentAttributes().GetHyperlinkId()), L"test.url");

    // Process the closing osc 8 sequences
    stateMachine.ProcessString(L"\x1b]8;;\x1b\\");
    VERIFY_IS_FALSE(tbi.GetCurrentAttributes().IsHyperlink());
}

void TerminalCoreUnitTests::TerminalApiTest::AddHyperlinkCustomId()
{
    // This is a nearly literal copy-paste of ScreenBufferTests::TestAddHyperlinkCustomId, adapted for the Terminal

    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    auto& tbi = *(term._mainBuffer);
    auto& stateMachine = *(term._stateMachine);

    // Process the opening osc 8 sequence
    stateMachine.ProcessString(L"\x1b]8;id=myId;test.url\x1b\\");
    VERIFY_IS_TRUE(tbi.GetCurrentAttributes().IsHyperlink());
    VERIFY_ARE_EQUAL(tbi.GetHyperlinkUriFromId(tbi.GetCurrentAttributes().GetHyperlinkId()), L"test.url");
    VERIFY_ARE_EQUAL(tbi.GetHyperlinkId(L"test.url", L"myId"), tbi.GetCurrentAttributes().GetHyperlinkId());

    // Send any other text
    stateMachine.ProcessString(L"Hello World");
    VERIFY_IS_TRUE(tbi.GetCurrentAttributes().IsHyperlink());
    VERIFY_ARE_EQUAL(tbi.GetHyperlinkUriFromId(tbi.GetCurrentAttributes().GetHyperlinkId()), L"test.url");
    VERIFY_ARE_EQUAL(tbi.GetHyperlinkId(L"test.url", L"myId"), tbi.GetCurrentAttributes().GetHyperlinkId());

    // Process the closing osc 8 sequences
    stateMachine.ProcessString(L"\x1b]8;;\x1b\\");
    VERIFY_IS_FALSE(tbi.GetCurrentAttributes().IsHyperlink());
}

void TerminalCoreUnitTests::TerminalApiTest::AddHyperlinkCustomIdDifferentUri()
{
    // This is a nearly literal copy-paste of ScreenBufferTests::TestAddHyperlinkCustomId, adapted for the Terminal

    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    auto& tbi = *(term._mainBuffer);
    auto& stateMachine = *(term._stateMachine);

    // Process the opening osc 8 sequence
    stateMachine.ProcessString(L"\x1b]8;id=myId;test.url\x1b\\");
    VERIFY_IS_TRUE(tbi.GetCurrentAttributes().IsHyperlink());
    VERIFY_ARE_EQUAL(tbi.GetHyperlinkUriFromId(tbi.GetCurrentAttributes().GetHyperlinkId()), L"test.url");
    VERIFY_ARE_EQUAL(tbi.GetHyperlinkId(L"test.url", L"myId"), tbi.GetCurrentAttributes().GetHyperlinkId());

    const auto oldAttributes{ tbi.GetCurrentAttributes() };

    // Send any other text
    stateMachine.ProcessString(L"\x1b]8;id=myId;other.url\x1b\\");
    VERIFY_IS_TRUE(tbi.GetCurrentAttributes().IsHyperlink());
    VERIFY_ARE_EQUAL(tbi.GetHyperlinkUriFromId(tbi.GetCurrentAttributes().GetHyperlinkId()), L"other.url");
    VERIFY_ARE_EQUAL(tbi.GetHyperlinkId(L"other.url", L"myId"), tbi.GetCurrentAttributes().GetHyperlinkId());

    // This second URL should not change the URL of the original ID!
    VERIFY_ARE_EQUAL(tbi.GetHyperlinkUriFromId(oldAttributes.GetHyperlinkId()), L"test.url");
    VERIFY_ARE_NOT_EQUAL(oldAttributes.GetHyperlinkId(), tbi.GetCurrentAttributes().GetHyperlinkId());
}

void TerminalApiTest::RepeatedAltBufferEntryKeepsLiveSize()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 30 }, 0, renderer);

    auto settings = winrt::make<MockTermSettings>(0, 30, 100);
    term.UpdateSettings(settings);

    term.UseAlternateScreenBuffer(TextAttribute{});
    VERIFY_ARE_EQUAL(term.GetTextBuffer().GetSize().Width(), 100);

    // While the alt buffer is active, a resize only updates _altBufferSize.
    VERIFY_SUCCEEDED(term.UserResize({ 120, 40 }));
    VERIFY_ARE_EQUAL(term.GetTextBuffer().GetSize().Width(), 120);

    // Activating the alternate screen buffer a second time must not change its size.
    term.UseAlternateScreenBuffer(TextAttribute{});
    VERIFY_ARE_EQUAL(term.GetTextBuffer().GetSize().Width(), 120);
    VERIFY_ARE_EQUAL(term.GetTextBuffer().GetSize().Height(), 40);
}

void TerminalCoreUnitTests::TerminalApiTest::SetTaskbarProgress()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    auto& stateMachine = *(term._stateMachine);

    // Initial values for taskbar state and progress should be 0
    VERIFY_ARE_EQUAL(term.GetTaskbarState(), gsl::narrow<size_t>(0));
    VERIFY_ARE_EQUAL(term.GetTaskbarProgress(), gsl::narrow<size_t>(0));

    // Set some values for taskbar state and progress through state machine
    stateMachine.ProcessString(L"\x1b]9;4;1;50\x1b\\");
    VERIFY_ARE_EQUAL(term.GetTaskbarState(), gsl::narrow<size_t>(1));
    VERIFY_ARE_EQUAL(term.GetTaskbarProgress(), gsl::narrow<size_t>(50));

    // Reset to 0
    stateMachine.ProcessString(L"\x1b]9;4;0;0\x1b\\");
    VERIFY_ARE_EQUAL(term.GetTaskbarState(), gsl::narrow<size_t>(0));
    VERIFY_ARE_EQUAL(term.GetTaskbarProgress(), gsl::narrow<size_t>(0));

    // Set an out of bounds value for state
    stateMachine.ProcessString(L"\x1b]9;4;5;50\x1b\\");
    // Nothing should have changed (dispatch should have returned false)
    VERIFY_ARE_EQUAL(term.GetTaskbarState(), gsl::narrow<size_t>(0));
    VERIFY_ARE_EQUAL(term.GetTaskbarProgress(), gsl::narrow<size_t>(0));

    // Set an out of bounds value for progress
    stateMachine.ProcessString(L"\x1b]9;4;1;999\x1b\\");
    // Progress should have been clamped to 100
    VERIFY_ARE_EQUAL(term.GetTaskbarState(), gsl::narrow<size_t>(1));
    VERIFY_ARE_EQUAL(term.GetTaskbarProgress(), gsl::narrow<size_t>(100));

    // Don't specify any params
    stateMachine.ProcessString(L"\x1b]9;4\x1b\\");
    // State and progress should both be reset to 0
    VERIFY_ARE_EQUAL(term.GetTaskbarState(), gsl::narrow<size_t>(0));
    VERIFY_ARE_EQUAL(term.GetTaskbarProgress(), gsl::narrow<size_t>(0));

    // Specify additional params
    stateMachine.ProcessString(L"\x1b]9;4;1;80;123\x1b\\");
    // Additional params should be ignored, state and progress still set normally
    VERIFY_ARE_EQUAL(term.GetTaskbarState(), gsl::narrow<size_t>(1));
    VERIFY_ARE_EQUAL(term.GetTaskbarProgress(), gsl::narrow<size_t>(80));

    // Edge cases + trailing semicolon testing
    stateMachine.ProcessString(L"\x1b]9;4;2;\x1b\\");
    // String should be processed correctly despite the trailing semicolon,
    // taskbar progress should remain unchanged from previous value
    VERIFY_ARE_EQUAL(term.GetTaskbarState(), gsl::narrow<size_t>(2));
    VERIFY_ARE_EQUAL(term.GetTaskbarProgress(), gsl::narrow<size_t>(80));

    stateMachine.ProcessString(L"\x1b]9;4;3;75\x1b\\");
    // Given progress value should be ignored because this is the indeterminate state,
    // so the progress value should remain unchanged
    VERIFY_ARE_EQUAL(term.GetTaskbarState(), gsl::narrow<size_t>(3));
    VERIFY_ARE_EQUAL(term.GetTaskbarProgress(), gsl::narrow<size_t>(80));

    stateMachine.ProcessString(L"\x1b]9;4;0;50\x1b\\");
    // Taskbar progress should be 0 (the given value should be ignored)
    VERIFY_ARE_EQUAL(term.GetTaskbarState(), gsl::narrow<size_t>(0));
    VERIFY_ARE_EQUAL(term.GetTaskbarProgress(), gsl::narrow<size_t>(0));

    stateMachine.ProcessString(L"\x1b]9;4;2;\x1b\\");
    // String should be processed correctly despite the trailing semicolon,
    // taskbar progress should be set to a 'minimum', non-zero value
    VERIFY_ARE_EQUAL(term.GetTaskbarState(), gsl::narrow<size_t>(2));
    VERIFY_IS_GREATER_THAN(term.GetTaskbarProgress(), gsl::narrow<size_t>(0));
}

void TerminalCoreUnitTests::TerminalApiTest::SetWorkingDirectory()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    auto& stateMachine = *(term._stateMachine);

    // Test setting working directory using OSC 9;9
    // Initial CWD should be empty
    VERIFY_IS_TRUE(term.GetWorkingDirectory().empty());

    // Invalid sequences should not change CWD
    stateMachine.ProcessString(L"\x1b]9;9\x1b\\");
    VERIFY_IS_TRUE(term.GetWorkingDirectory().empty());

    stateMachine.ProcessString(L"\x1b]9;9\"\x1b\\");
    VERIFY_IS_TRUE(term.GetWorkingDirectory().empty());

    stateMachine.ProcessString(L"\x1b]9;9\"C:\\\"\x1b\\");
    VERIFY_IS_TRUE(term.GetWorkingDirectory().empty());

    stateMachine.ProcessString(L"\x1b"
                               LR"(]9;9;"C:\invalid path "with" quotes")"
                               L"\x1b\\");
    VERIFY_IS_TRUE(term.GetWorkingDirectory().empty());

    // These OSC 9;9 sequences will result in invalid CWD. It should end up empty, like above.
    stateMachine.ProcessString(L"\x1b]9;9;\"\x1b\\");
    VERIFY_IS_TRUE(term.GetWorkingDirectory().empty());

    stateMachine.ProcessString(L"\x1b]9;9;\"\"\x1b\\");
    VERIFY_IS_TRUE(term.GetWorkingDirectory().empty());

    stateMachine.ProcessString(L"\x1b]9;9;\"\"\"\x1b\\");
    VERIFY_IS_TRUE(term.GetWorkingDirectory().empty());

    stateMachine.ProcessString(L"\x1b]9;9;\"\"\"\"\x1b\\");
    VERIFY_IS_TRUE(term.GetWorkingDirectory().empty());

    stateMachine.ProcessString(L"\x1b]9;9;No quotes \"until\" later\x1b\\");
    VERIFY_IS_TRUE(term.GetWorkingDirectory().empty());

    // Valid sequences should change CWD
    stateMachine.ProcessString(L"\x1b]9;9;\"C:\\\"\x1b\\");
    VERIFY_ARE_EQUAL(term.GetWorkingDirectory(), L"C:\\");

    stateMachine.ProcessString(L"\x1b]9;9;\"C:\\Program Files\"\x1b\\");
    VERIFY_ARE_EQUAL(term.GetWorkingDirectory(), L"C:\\Program Files");

    stateMachine.ProcessString(L"\x1b]9;9;\"D:\\中文\"\x1b\\");
    VERIFY_ARE_EQUAL(term.GetWorkingDirectory(), L"D:\\中文");

    // Test OSC 9;9 sequences without quotation marks
    stateMachine.ProcessString(L"\x1b]9;9;C:\\\x1b\\");
    VERIFY_ARE_EQUAL(term.GetWorkingDirectory(), L"C:\\");

    stateMachine.ProcessString(L"\x1b]9;9;C:\\Program Files\x1b\\");
    VERIFY_ARE_EQUAL(term.GetWorkingDirectory(), L"C:\\Program Files");

    stateMachine.ProcessString(L"\x1b]9;9;D:\\中文\x1b\\");
    VERIFY_ARE_EQUAL(term.GetWorkingDirectory(), L"D:\\中文");
}

void TerminalApiTest::GetCellSizeFallsBackWhenFontUnset()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    // Before the renderer reports the real font, _fontInfo is a placeholder whose
    // width is 0. GetCellSize must fall back to a real grid, not a degenerate 1px
    // cell that would stretch Kitty/Sixel images ~cell-width times horizontally.
    const auto cellSize = term.GetCellSize();
    VERIFY_IS_GREATER_THAN(cellSize.width, 1, L"cell width must not be a degenerate 1px");
    VERIFY_IS_GREATER_THAN(cellSize.height, 1, L"cell height must not be a degenerate 1px");
}

void TerminalApiTest::DirectImageRendererPreservesSharedSurfaceGeometryAndLifetime()
{
    KittyRenderFixture fixture{ { 6, 3 }, 0 };
    auto& buffer = *fixture.terminal._mainBuffer;

    auto pixels = std::make_shared<std::vector<RGBQUAD>>(8, RGBQUAD{ 0, 0, 128, 128 });
    pixels->at(1) = RGBQUAD{ 0, 0, 255, 255 };
    const auto surface = std::make_shared<Image>(til::size{ 4, 2 }, pixels);
    const ImagePlacement::PixelGeometry croppedGeometry{
        .cellSize = { 10, 20 },
        .targetWidth = 40,
        .targetHeight = 40,
        .offset = { 2, 3 },
    };
    const ImagePlacement::PixelGeometry fullGeometry{
        .cellSize = { 10, 20 },
        .targetWidth = 20,
        .targetHeight = 40,
    };

    fixture.terminal.LockConsole();
    auto unlock = wil::scope_exit([&fixture]() {
        fixture.terminal.UnlockConsole();
    });
    auto& images = buffer.GetMutableImages();
    images.AddOrReplace(ImagePlacement{
        { 9, 100 },
        surface,
        { 0, 1, 2, 3 },
        ImagePlacement::BackgroundZThreshold - 1,
        { 1, 0, 3, 2 },
        croppedGeometry,
    });
    images.AddOrReplace(ImagePlacement{
        { 9, 101 },
        surface,
        { 2, 0, 4, 2 },
        -2,
        { 0, 0, 4, 2 },
        fullGeometry,
    });
    images.AddOrReplaceArea(ImagePlacement::FromFragment(
        { 9, 102 },
        surface,
        { 4, 0, 5, 1 },
        { 4, 0, 6, 2 },
        5,
        { 0, 0, 4, 2 },
        fullGeometry));
    images.AddOrReplaceArea(ImagePlacement::FromFragment(
        { 9, 102 },
        surface,
        { 5, 1, 6, 2 },
        { 4, 0, 6, 2 },
        5,
        { 0, 0, 4, 2 },
        fullGeometry));
    unlock.reset();

    fixture.StartPainting();
    auto frame = fixture.engine.Snapshot();
    VERIFY_ARE_EQUAL(size_t{ 1 }, frame.imageFramePreparations, L"placements must be queried once per engine frame");
    VERIFY_ARE_EQUAL(size_t{ 1 }, frame.surfaceUploads, L"all placements and fragments must share one complete upload");
    VERIFY_ARE_EQUAL(size_t{ 0 }, frame.surfaceRefreshes);
    VERIFY_ARE_EQUAL(static_cast<BYTE>(128), surface->Pixels().front().rgbReserved, L"surface alpha must remain intact");
    VERIFY_IS_TRUE(std::ranges::all_of(frame.images, [&](const auto& image) {
        return image.surface == surface.get();
    }));

    const auto cropped = std::ranges::find_if(frame.images, [](const auto& image) {
        return image.key.layerId == 100;
    });
    VERIFY_IS_TRUE(cropped != frame.images.end());
    if (cropped != frame.images.end())
    {
        VERIFY_ARE_EQUAL((til::rect{ 1, 0, 3, 2 }), cropped->source);
        VERIFY_ARE_EQUAL(uint64_t{ 40 }, cropped->geometry.targetWidth);
        VERIFY_ARE_EQUAL(uint64_t{ 40 }, cropped->geometry.targetHeight);
        VERIFY_ARE_EQUAL((til::point{ 2, 3 }), cropped->geometry.offset);
        VERIFY_ARE_EQUAL(static_cast<int>(ImagePlacement::RenderPosition::BehindBackground), static_cast<int>(cropped->position));
    }

    const auto fragmentCount = std::ranges::count_if(frame.images, [](const auto& image) {
        return image.key.layerId == 102;
    });
    VERIFY_ARE_EQUAL(ptrdiff_t{ 2 }, fragmentCount, L"disjoint fragments must reuse one placement surface");
    std::vector<int32_t> rowOneZ;
    for (const auto& image : frame.images)
    {
        if (image.targetRow == 1)
        {
            rowOneZ.push_back(image.zIndex);
        }
    }
    VERIFY_IS_TRUE(std::ranges::is_sorted(rowOneZ), L"the renderer must preserve stable z composition across all three phases");

    fixture.terminal.LockConsole();
    auto unlockAfterScroll = wil::scope_exit([&fixture]() {
        fixture.terminal.UnlockConsole();
    });
    buffer.GetMutableImages().AdvanceRows(1, buffer.GetSize().Height());
    unlockAfterScroll.reset();
    fixture.Repaint();
    frame = fixture.engine.Snapshot();
    VERIFY_ARE_EQUAL(size_t{ 0 }, frame.surfaceUploads, L"epoch scrolling must reuse the cached surface");
    const auto scrolledFragment = std::ranges::find_if(frame.images, [](const auto& image) {
        return image.key.layerId == 102;
    });
    VERIFY_IS_TRUE(scrolledFragment != frame.images.end());
    if (scrolledFragment != frame.images.end())
    {
        VERIFY_ARE_EQUAL(0, scrolledFragment->bounds.top);
        VERIFY_ARE_EQUAL(-1, scrolledFragment->originalBounds.top, L"logical bounds must follow the monotonic row epoch");
    }

    auto changedPixels = std::make_shared<std::vector<RGBQUAD>>(15);
    changedPixels->front() = RGBQUAD{ 0, 255, 0, 192 };
    fixture.terminal.LockConsole();
    auto unlockAfterRevision = wil::scope_exit([&fixture]() {
        fixture.terminal.UnlockConsole();
    });
    surface->UpdatePixels({ 5, 3 }, std::move(changedPixels));
    unlockAfterRevision.reset();
    fixture.Repaint();
    frame = fixture.engine.Snapshot();
    VERIFY_ARE_EQUAL(size_t{ 0 }, frame.surfaceUploads);
    VERIFY_ARE_EQUAL(size_t{ 1 }, frame.surfaceRefreshes, L"a new revision must refresh the existing cached surface");
    VERIFY_IS_TRUE(std::ranges::all_of(frame.images, [](const auto& image) {
                       return image.surfaceSize == til::size{ 5, 3 };
                   }),
                   L"renderer frames must retain dimensions with their immutable pixel snapshot");

    fixture.terminal.LockConsole();
    auto unlockAfterDelete = wil::scope_exit([&fixture]() {
        fixture.terminal.UnlockConsole();
    });
    buffer.GetMutableImages().Clear();
    unlockAfterDelete.reset();
    fixture.Repaint();
    frame = fixture.engine.Snapshot();
    VERIFY_IS_TRUE(frame.images.empty());
    VERIFY_ARE_EQUAL(size_t{ 1 }, frame.surfaceEvictions, L"deletion must release the backend cache entry");
}

void TerminalApiTest::KittyAnimationSurvivesFontAndRendererRefresh()
{
    KittyRenderFixture fixture{ { 6, 3 }, 0 };
    auto& buffer = *fixture.terminal._mainBuffer;
    auto& stateMachine = *fixture.terminal._stateMachine;

    stateMachine.ProcessString(L"\x1b_Ga=T,i=7,f=24,s=1,v=1,c=1,r=1,C=1,z=5000,q=2;/wAA\x1b\\");
    stateMachine.ProcessString(L"\x1b_Ga=f,i=7,f=24,s=1,v=1,z=1000,q=2;AP8A\x1b\\");
    stateMachine.ProcessString(L"\x1b_Ga=a,i=7,c=1,r=1,z=5000,s=3,v=1,q=2;\x1b\\");
    fixture.StartPainting();
    auto frame = fixture.engine.Snapshot();
    VERIFY_IS_TRUE(FrameContainsKittyColor(frame, 7, false), L"frame 1 must be visible before the lifecycle transition");
    VERIFY_ARE_EQUAL(size_t{ 1 }, frame.imageFramePreparations);
    VERIFY_ARE_EQUAL(size_t{ 1 }, frame.surfaceUploads, L"the complete image must upload once per shared surface");

    const auto placements = buffer.GetImages().All();
    VERIFY_ARE_EQUAL(size_t{ 1 }, placements.size());
    const auto surface = placements.front().SurfacePointer();
    VERIFY_IS_NOT_NULL(surface.get());

    // Simulate an out-of-date backend-facing surface while the animation source of
    // truth remains frame 1 (red). A font refresh must update the same shared object.
    auto stalePixels = std::make_shared<std::vector<RGBQUAD>>(1, RGBQUAD{ 0, 255, 0, 0 });
    fixture.terminal.LockConsole();
    auto unlockAfterStaleSurface = wil::scope_exit([&fixture]() {
        fixture.terminal.UnlockConsole();
    });
    surface->UpdatePixels(std::move(stalePixels));
    unlockAfterStaleSurface.reset();
    fixture.Repaint();
    frame = fixture.engine.Snapshot();
    VERIFY_IS_TRUE(FrameContainsKittyColor(frame, 7, true), L"the test must reproduce a stale shared animation surface");
    VERIFY_ARE_EQUAL(size_t{ 0 }, frame.surfaceUploads);
    VERIFY_ARE_EQUAL(size_t{ 1 }, frame.surfaceRefreshes, L"a revision change must refresh rather than allocate another surface");

    fixture.terminal.LockConsole();
    auto unlockAfterFontChange = wil::scope_exit([&fixture]() {
        fixture.terminal.UnlockConsole();
    });
    FontInfo resizedFont;
    resizedFont.SetFromEngine(DEFAULT_FONT_FACE, TMPF_TRUETYPE, 10, CP_UTF8, 12.0f, CellSizeInDIP{ 12.0f, 24.0f }, til::size{ 12, 24 });
    fixture.terminal.SetFontInfo(resizedFont);
    unlockAfterFontChange.reset();
    fixture.Repaint();
    frame = fixture.engine.Snapshot();
    VERIFY_IS_TRUE(FrameContainsKittyColor(frame, 7, false), L"font/DPI recreation must restore the current animation frame");
    if (!frame.images.empty())
    {
        VERIFY_ARE_EQUAL(surface.get(), frame.images.front().surface, L"refresh must retain the complete shared surface");
    }
    VERIFY_ARE_EQUAL(size_t{ 1 }, frame.surfaceRefreshes);

    fixture.terminal.LockConsole();
    stateMachine.ProcessString(L"\x1b_Ga=a,i=7,r=1,z=20,q=2;\x1b\\");
    fixture.terminal.UnlockConsole();
    // Painting ticks the renderer's timers, so the frame the animation is waiting to
    // show arrives by painting again once its gap has elapsed -- no render thread, and
    // no waiting on one to be scheduled. The gap is 20ms; sleep a little and repaint
    // until the next frame appears.
    auto advanced = FrameContainsKittyColor(fixture.engine.Snapshot(), 7, true);
    for (auto attempt = 0; attempt < 50 && !advanced; ++attempt)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        fixture.Repaint();
        advanced = FrameContainsKittyColor(fixture.engine.Snapshot(), 7, true);
    }
    VERIFY_IS_TRUE(advanced, L"animation playback must continue to the next frame after recreation");
}

// --- Kitty graphics file-transmission host I/O ------------------------------------
//
// These build a Terminal in TestDummyMarker mode and call ReadLocalFile against
// real files, validating the security-critical behavior the adapter-level mock cannot:
// local fixed-drive enforcement, temp-dir + "tty-graphics-protocol" marker gated
// deletion via the open handle, offset/size slicing, and the 32 MiB read bound.
namespace
{
    // The system temp directory (ends with a backslash), or empty on failure.
    std::wstring KittyTempDir()
    {
        wchar_t buf[MAX_PATH + 1]{};
        const auto len = GetTempPathW(ARRAYSIZE(buf), buf);
        if (len == 0 || len >= ARRAYSIZE(buf))
        {
            return {};
        }
        return std::wstring{ buf, len };
    }

    // The process's current directory (ends with a backslash); used as a location that
    // is reliably NOT under the system temp directory.
    std::wstring KittyCurrentDir()
    {
        wchar_t buf[MAX_PATH + 1]{};
        const auto len = GetCurrentDirectoryW(ARRAYSIZE(buf), buf);
        if (len == 0 || len >= ARRAYSIZE(buf))
        {
            return {};
        }
        std::wstring dir{ buf, len };
        if (!dir.empty() && dir.back() != L'\\')
        {
            dir.push_back(L'\\');
        }
        return dir;
    }

    std::wstring KittyUniquePath(const std::wstring& dir, const std::wstring& namePart)
    {
        static unsigned int counter = 0;
        return dir + namePart + std::to_wstring(GetCurrentProcessId()) + L"-" +
               std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(counter++) + L".bin";
    }

    bool KittyWriteAllBytes(const std::wstring& path, const std::vector<uint8_t>& bytes)
    {
        wil::unique_hfile file{ CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr) };
        if (!file)
        {
            return false;
        }
        if (bytes.empty())
        {
            return true;
        }
        DWORD written = 0;
        return WriteFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) && written == bytes.size();
    }

    bool KittyFileExists(const std::wstring& path)
    {
        return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
    }

    struct KittyMountPointReparseBuffer
    {
        ULONG reparseTag;
        USHORT reparseDataLength;
        USHORT reserved;
        USHORT substituteNameOffset;
        USHORT substituteNameLength;
        USHORT printNameOffset;
        USHORT printNameLength;
        WCHAR pathBuffer[MAX_PATH * 2];
    };

    bool KittyCreateJunction(const std::wstring& junctionPath, const std::wstring& targetPath)
    {
        static constexpr DWORD fsctlSetReparsePoint{ 0x000900A4 };

        if (!CreateDirectoryW(junctionPath.c_str(), nullptr))
        {
            return false;
        }

        wil::unique_hfile junction{ CreateFileW(junctionPath.c_str(),
                                                GENERIC_WRITE,
                                                0,
                                                nullptr,
                                                OPEN_EXISTING,
                                                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
                                                nullptr) };
        if (!junction)
        {
            return false;
        }

        const auto substituteName = L"\\??\\" + targetPath;
        const auto substituteBytes = substituteName.size() * sizeof(wchar_t);
        const auto printBytes = targetPath.size() * sizeof(wchar_t);
        KittyMountPointReparseBuffer buffer{};
        if (substituteBytes + printBytes + 2 * sizeof(wchar_t) > sizeof(buffer.pathBuffer))
        {
            return false;
        }

        buffer.reparseTag = IO_REPARSE_TAG_MOUNT_POINT;
        buffer.substituteNameLength = static_cast<USHORT>(substituteBytes);
        buffer.printNameOffset = static_cast<USHORT>(substituteBytes + sizeof(wchar_t));
        buffer.printNameLength = static_cast<USHORT>(printBytes);
        memcpy(buffer.pathBuffer, substituteName.c_str(), substituteBytes);
        memcpy(reinterpret_cast<std::byte*>(buffer.pathBuffer) + buffer.printNameOffset, targetPath.c_str(), printBytes);

        const auto pathBytes = buffer.printNameOffset + buffer.printNameLength + sizeof(wchar_t);
        buffer.reparseDataLength = static_cast<USHORT>(8 + pathBytes);
        const auto inputBytes = static_cast<DWORD>(FIELD_OFFSET(KittyMountPointReparseBuffer, pathBuffer) + pathBytes);
        DWORD returned{};
        return DeviceIoControl(junction.get(), fsctlSetReparsePoint, &buffer, inputBytes, nullptr, 0, &returned, nullptr) != FALSE;
    }

    std::wstring KittyUniqueMappingName()
    {
        static unsigned int counter = 0;
        return L"Local\\tty-graphics-protocol-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
               std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(counter++);
    }

    wil::unique_handle KittyCreateMapping(const std::wstring& name,
                                          const uint64_t size,
                                          const std::span<const uint8_t> content = {},
                                          const DWORD protection = PAGE_READWRITE)
    {
        wil::unique_handle mapping{ CreateFileMappingW(INVALID_HANDLE_VALUE,
                                                       nullptr,
                                                       protection,
                                                       static_cast<DWORD>(size >> 32),
                                                       static_cast<DWORD>(size),
                                                       name.c_str()) };
        if (!mapping || content.empty())
        {
            return mapping;
        }

        const auto view = MapViewOfFile(mapping.get(), FILE_MAP_WRITE, 0, 0, content.size());
        if (!view)
        {
            return {};
        }
        memcpy(view, content.data(), content.size());
        UnmapViewOfFile(view);
        return mapping;
    }

    // What the adapter passes for t=t: only a temporary file carrying this in its
    // name may be deleted after a successful read.
    constexpr std::wstring_view TempFileMarker{ L"tty-graphics-protocol" };
}

void TerminalApiTest::ReadLocalFileReadsFromTemp()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    const auto dir = KittyTempDir();
    VERIFY_IS_FALSE(dir.empty(), L"need a usable system temp directory");
    const auto path = KittyUniquePath(dir, L"tty-graphics-protocol-read-");
    const std::vector<uint8_t> content{ 1, 2, 3, 4, 5 };
    VERIFY_IS_TRUE(KittyWriteAllBytes(path, content), L"failed to create the test file");

    std::vector<uint8_t> out;
    VERIFY_IS_TRUE(til::read_file_result::ok == term.ReadLocalFile(path, 0, 0, false, TempFileMarker, out), L"a readable local temp file must succeed");
    VERIFY_ARE_EQUAL(content.size(), out.size());
    VERIFY_IS_TRUE(out == content, L"the bytes read must equal the file contents");
    VERIFY_IS_TRUE(KittyFileExists(path), L"deleteAfter=false must not remove the file");

    DeleteFileW(path.c_str());
}

void TerminalApiTest::ReadLocalFileMarkerGatesDeletion()
{
    // A t=t read only deletes the file it read when the file is under the system temp
    // directory AND its name carries the "tty-graphics-protocol" marker AND the caller
    // passes that same marker. Every other combination must leave the file in place --
    // the gate exists so a client cannot turn "read this file" into "delete that file".

    // Under temp, marked name, marker passed: the file is deleted.
    {
        Terminal term{ Terminal::TestDummyMarker{} };
        DummyRenderer renderer{ &term };
        term.Create({ 100, 100 }, 0, renderer);

        const auto dir = KittyTempDir();
        VERIFY_IS_FALSE(dir.empty());
        const auto path = KittyUniquePath(dir, L"tty-graphics-protocol-del-");
        VERIFY_IS_TRUE(KittyWriteAllBytes(path, { 9, 8, 7 }));

        std::vector<uint8_t> out;
        VERIFY_IS_TRUE(til::read_file_result::ok == term.ReadLocalFile(path, 0, 0, true, TempFileMarker, out), L"the read should succeed");
        VERIFY_ARE_EQUAL(static_cast<size_t>(3), out.size());
        VERIFY_IS_FALSE(KittyFileExists(path), L"a temp file carrying the kitty marker must be deleted after a t=t read");

        if (KittyFileExists(path))
        {
            DeleteFileW(path.c_str());
        }
    }

    // Outside the temp dir: never deleted, even with the marker and deleteAfter.
    {
        Terminal term{ Terminal::TestDummyMarker{} };
        DummyRenderer renderer{ &term };
        term.Create({ 100, 100 }, 0, renderer);

        // The current directory (the test's output folder) is a local, writable location
        // that is not under the system temp directory.
        const auto dir = KittyCurrentDir();
        VERIFY_IS_FALSE(dir.empty());
        const auto path = KittyUniquePath(dir, L"tty-graphics-protocol-outside-");
        VERIFY_IS_TRUE(KittyWriteAllBytes(path, { 4, 5, 6 }));

        std::vector<uint8_t> out;
        VERIFY_IS_TRUE(til::read_file_result::ok == term.ReadLocalFile(path, 0, 0, true, TempFileMarker, out), L"the read should still succeed");
        VERIFY_IS_TRUE(KittyFileExists(path), L"a file OUTSIDE the temp dir must never be deleted, even with deleteAfter (anti arbitrary-delete)");

        DeleteFileW(path.c_str());
    }

    // Under temp but the name lacks the marker: not deleted.
    {
        Terminal term{ Terminal::TestDummyMarker{} };
        DummyRenderer renderer{ &term };
        term.Create({ 100, 100 }, 0, renderer);

        const auto dir = KittyTempDir();
        VERIFY_IS_FALSE(dir.empty());
        // Under temp, but the name lacks the "tty-graphics-protocol" marker.
        const auto path = KittyUniquePath(dir, L"kitty-no-marker-");
        VERIFY_IS_TRUE(KittyWriteAllBytes(path, { 1, 1, 1 }));

        std::vector<uint8_t> out;
        VERIFY_IS_TRUE(til::read_file_result::ok == term.ReadLocalFile(path, 0, 0, true, TempFileMarker, out), L"the read should succeed");
        VERIFY_IS_TRUE(KittyFileExists(path), L"a temp file WITHOUT the kitty marker must not be auto-deleted");

        DeleteFileW(path.c_str());
    }

    // Marked name under temp, but the caller passes an EMPTY marker: deletes nothing.
    {
        Terminal term{ Terminal::TestDummyMarker{} };
        DummyRenderer renderer{ &term };
        term.Create({ 100, 100 }, 0, renderer);

        const auto dir = KittyTempDir();
        VERIFY_IS_FALSE(dir.empty());
        // Named exactly the way a caller that DOES pass a marker would name it, so the only
        // thing standing between this file and deletion is the empty marker below.
        const auto path = KittyUniquePath(dir, L"tty-graphics-protocol-nomarker-");
        VERIFY_IS_TRUE(KittyWriteAllBytes(path, { 1, 1, 1 }));

        std::vector<uint8_t> out;
        VERIFY_IS_TRUE(til::read_file_result::ok == term.ReadLocalFile(path, 0, 0, true, L"", out), L"the read should succeed");
        VERIFY_IS_TRUE(KittyFileExists(path), L"an empty marker must delete nothing: a caller cannot opt out of the name check by omitting it");

        DeleteFileW(path.c_str());
    }

    // The marker on a PARENT directory does not authorize deleting a file inside it.
    {
        Terminal term{ Terminal::TestDummyMarker{} };
        DummyRenderer renderer{ &term };
        term.Create({ 100, 100 }, 0, renderer);

        const auto dir = KittyTempDir();
        VERIFY_IS_FALSE(dir.empty());
        const auto subdir = KittyUniquePath(dir, L"tty-graphics-protocol-parent-");
        VERIFY_IS_TRUE(CreateDirectoryW(subdir.c_str(), nullptr) != FALSE, L"failed to create the marked parent directory");
        const auto path = KittyUniquePath(subdir + L"\\", L"unrelated-");
        VERIFY_IS_TRUE(KittyWriteAllBytes(path, { 1, 2, 3 }));

        std::vector<uint8_t> out;
        VERIFY_IS_TRUE(til::read_file_result::ok == term.ReadLocalFile(path, 0, 0, true, TempFileMarker, out), L"the read should succeed");
        VERIFY_IS_TRUE(KittyFileExists(path), L"a marker in a parent directory must not authorize deleting an unrelated file");

        DeleteFileW(path.c_str());
        RemoveDirectoryW(subdir.c_str());
    }
}

void TerminalApiTest::ReadLocalFileOffsetAndSizeSlice()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    const auto dir = KittyTempDir();
    VERIFY_IS_FALSE(dir.empty());
    const auto path = KittyUniquePath(dir, L"tty-graphics-protocol-slice-");
    const std::vector<uint8_t> content{ 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H' };
    VERIFY_IS_TRUE(KittyWriteAllBytes(path, content));

    std::vector<uint8_t> out;
    VERIFY_IS_TRUE(til::read_file_result::ok == term.ReadLocalFile(path, 2, 3, false, TempFileMarker, out), L"offset+size read should succeed");
    const std::vector<uint8_t> expected{ 'C', 'D', 'E' };
    VERIFY_ARE_EQUAL(expected.size(), out.size());
    VERIFY_IS_TRUE(out == expected, L"O=2,S=3 must read exactly bytes [2,5) of the file");

    DeleteFileW(path.c_str());
}

void TerminalApiTest::ReadLocalFileOversizeSizeClampsToEof()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    const auto dir = KittyTempDir();
    VERIFY_IS_FALSE(dir.empty());
    const auto path = KittyUniquePath(dir, L"tty-graphics-protocol-clamp-");
    const std::vector<uint8_t> content{ 10, 20, 30, 40, 50 };
    VERIFY_IS_TRUE(KittyWriteAllBytes(path, content));

    std::vector<uint8_t> out;
    // Ask for far more than the file holds; the read must clamp to the file's size.
    VERIFY_IS_TRUE(til::read_file_result::ok == term.ReadLocalFile(path, 0, 100ull * 1024 * 1024, false, TempFileMarker, out), L"read should succeed");
    VERIFY_ARE_EQUAL(content.size(), out.size(), L"an oversize S= must clamp to EOF (the file size)");
    VERIFY_IS_TRUE(out == content);

    DeleteFileW(path.c_str());
}

void TerminalApiTest::ReadLocalFileRejectsInvalidPaths()
{
    // A path that is malformed or does not name a readable regular file is refused before
    // any bytes are returned, and a rejected read always leaves the output empty. Each
    // class of bad path reports its own result code.

    // A UNC path is rejected up front (no SMB connection, no NTLM handshake): invalid.
    {
        Terminal term{ Terminal::TestDummyMarker{} };
        DummyRenderer renderer{ &term };
        term.Create({ 100, 100 }, 0, renderer);

        std::vector<uint8_t> out{ 7, 7, 7 };
        VERIFY_IS_TRUE(til::read_file_result::invalid == term.ReadLocalFile(L"\\\\127.0.0.1\\share\\never.bin", 0, 0, false, TempFileMarker, out), L"a UNC path must be rejected as an invalid request");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), out.size(), L"a rejected read must leave the output empty");
    }

    // A relative path is rejected so a client cannot read a file resolved against the
    // terminal's own working directory: invalid.
    {
        Terminal term{ Terminal::TestDummyMarker{} };
        DummyRenderer renderer{ &term };
        term.Create({ 100, 100 }, 0, renderer);

        std::vector<uint8_t> out;
        VERIFY_IS_TRUE(til::read_file_result::invalid == term.ReadLocalFile(L"relative\\file.bin", 0, 0, false, TempFileMarker, out), L"a non-absolute path must be rejected as an invalid request");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), out.size());
    }

    // A well-formed absolute path that names no file reports not_found (ENOENT).
    {
        Terminal term{ Terminal::TestDummyMarker{} };
        DummyRenderer renderer{ &term };
        term.Create({ 100, 100 }, 0, renderer);

        const auto dir = KittyTempDir();
        VERIFY_IS_FALSE(dir.empty());
        // A unique path we never create.
        const auto path = KittyUniquePath(dir, L"tty-graphics-protocol-missing-");

        std::vector<uint8_t> out;
        VERIFY_IS_TRUE(til::read_file_result::not_found == term.ReadLocalFile(path, 0, 0, false, TempFileMarker, out), L"a missing file must report not_found (ENOENT)");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), out.size());
    }

    // A real, drive-absolute directory passes every pre-open path check but must not be
    // readable as an image. FILE_NON_DIRECTORY_FILE reports it as read_error (EBADF).
    {
        Terminal term{ Terminal::TestDummyMarker{} };
        DummyRenderer renderer{ &term };
        term.Create({ 100, 100 }, 0, renderer);

        const auto dir = KittyTempDir();
        VERIFY_IS_FALSE(dir.empty());
        const auto subdir = KittyUniquePath(dir, L"tty-graphics-protocol-dir-");
        VERIFY_IS_TRUE(CreateDirectoryW(subdir.c_str(), nullptr) != FALSE, L"failed to create the test directory");

        std::vector<uint8_t> out{ 1, 2, 3 };
        VERIFY_IS_TRUE(til::read_file_result::read_error == term.ReadLocalFile(subdir, 0, 0, false, TempFileMarker, out), L"a directory must be refused as unreadable (EBADF): only regular files may be read");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), out.size(), L"a rejected read must leave the output empty");

        RemoveDirectoryW(subdir.c_str());
    }
}

void TerminalApiTest::ReadLocalFileNormalizesWin32Path()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    const auto dir = KittyTempDir();
    VERIFY_IS_FALSE(dir.empty());
    const auto path = KittyUniquePath(dir, L"tty-graphics-protocol-normalize-");
    const auto filename = path.substr(path.find_last_of(L'\\') + 1);
    const std::vector<uint8_t> content{ 1, 2, 3 };
    VERIFY_IS_TRUE(KittyWriteAllBytes(path, content));

    const auto equivalentPath = dir + L".\\unused\\..\\\\" + filename + L".";
    std::vector<uint8_t> out;
    VERIFY_IS_TRUE(til::read_file_result::ok == term.ReadLocalFile(equivalentPath, 0, 0, false, TempFileMarker, out), L"Win32-equivalent dot segments, duplicate separators, and a trailing period must resolve to the same file");
    VERIFY_IS_TRUE(out == content);

    DeleteFileW(path.c_str());
}

void TerminalApiTest::ReadLocalFileRejectsIntermediateJunction()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    const auto dir = KittyTempDir();
    VERIFY_IS_FALSE(dir.empty());
    const auto targetDir = KittyUniquePath(dir, L"kitty-junction-target-");
    const auto junctionPath = KittyUniquePath(dir, L"kitty-junction-link-");
    const auto targetFile = targetDir + L"\\payload.bin";
    const auto junctionFile = junctionPath + L"\\payload.bin";
    auto cleanup = wil::scope_exit([&]() {
        DeleteFileW(targetFile.c_str());
        RemoveDirectoryW(junctionPath.c_str());
        RemoveDirectoryW(targetDir.c_str());
    });

    VERIFY_IS_TRUE(CreateDirectoryW(targetDir.c_str(), nullptr) != FALSE, L"failed to create the junction target directory");
    VERIFY_IS_TRUE(KittyWriteAllBytes(targetFile, { 1, 2, 3 }), L"failed to create the junction target file");
    VERIFY_IS_TRUE(KittyCreateJunction(junctionPath, targetDir), L"failed to create the test junction");

    std::vector<uint8_t> out{ 7, 7, 7 };
    VERIFY_IS_TRUE(til::read_file_result::read_error == term.ReadLocalFile(junctionFile, 0, 0, false, TempFileMarker, out), L"an intermediate reparse point must be rejected before its target is opened");
    VERIFY_ARE_EQUAL(static_cast<size_t>(0), out.size());
}

void TerminalApiTest::ReadLocalFileRejectsCharDevice()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    const auto dir = KittyTempDir();
    VERIFY_IS_FALSE(dir.empty());
    // DOS device aliases resolve in any directory, with optional extensions and legacy
    // superscript digits. They must retain EBADF semantics after switching to native opens.
    for (const auto deviceName : { L"NUL", L"NUL.txt", L"COM\u00B9", L"LPT\u00B3.txt" })
    {
        const auto devicePath = dir.substr(0, 3) + deviceName; // e.g. "C:\\NUL"
        std::vector<uint8_t> out{ 1, 2, 3 };
        VERIFY_IS_TRUE(til::read_file_result::read_error == term.ReadLocalFile(devicePath, 0, 0, false, TempFileMarker, out), L"a DOS character device must be refused as unreadable (EBADF): only regular files may be read");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), out.size(), L"a rejected read must leave the output empty");
    }
}

void TerminalApiTest::ReadLocalFileCapsAtMaxBytes()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    const auto dir = KittyTempDir();
    VERIFY_IS_FALSE(dir.empty());
    const auto path = KittyUniquePath(dir, L"tty-graphics-protocol-huge-");

    // The 32 MiB hard cap in til::read_file_as_bytes. Kept in sync by intent; a mismatch here
    // means the cap moved and this test must be revisited.
    constexpr uint64_t cap = 32ull * 1024 * 1024;

    // Create a file LARGER than the cap WITHOUT writing 33 MiB of data: extend the size with
    // SetEndOfFile so the [0, EOF) range reads back as zeros via NTFS valid-data-length
    // semantics (no bulk disk I/O), which is enough to exercise the read bound.
    {
        wil::unique_hfile f{ CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr) };
        VERIFY_IS_TRUE(static_cast<bool>(f), L"failed to create the oversize test file");
        LARGE_INTEGER eof{};
        eof.QuadPart = static_cast<LONGLONG>(cap + 1024 * 1024); // 33 MiB, comfortably over the cap
        VERIFY_IS_TRUE(SetFilePointerEx(f.get(), eof, nullptr, FILE_BEGIN) != FALSE);
        VERIFY_IS_TRUE(SetEndOfFile(f.get()) != FALSE, L"failed to size the oversize test file");
    }

    std::vector<uint8_t> out;
    // S=0 means "read the whole file"; the cap must still bound the result so a client cannot
    // make the terminal allocate/return an unbounded amount from a huge (or lying) file.
    VERIFY_IS_TRUE(til::read_file_result::ok == term.ReadLocalFile(path, 0, 0, false, TempFileMarker, out), L"reading a huge file must still succeed (clamped)");
    VERIFY_ARE_EQUAL(static_cast<size_t>(cap), out.size(), L"the read must be capped at 32 MiB regardless of the file's size");

    DeleteFileW(path.c_str());
}

void TerminalApiTest::ReadLocalFileFailedReadKeepsTempFile()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    const auto dir = KittyTempDir();
    VERIFY_IS_FALSE(dir.empty());
    // A temp file that satisfies BOTH deletion gates (under %TEMP% AND carrying the
    // "tty-graphics-protocol" marker), so a *successful* t=t read WOULD delete it.
    const auto path = KittyUniquePath(dir, L"tty-graphics-protocol-faildelete-");
    VERIFY_IS_TRUE(KittyWriteAllBytes(path, { 1, 2, 3, 4 }));

    // Force the operation to FAIL with an offset past EOF. deleteAfter=true opens the file
    // WITH delete access, but deletion is decided only AFTER a successful read -- so a failed
    // t=t must never delete its target. This proves a malformed/failed transfer cannot be
    // turned into an arbitrary-delete primitive on a file that otherwise qualifies.
    std::vector<uint8_t> out{ 9, 9, 9 };
    VERIFY_IS_TRUE(til::read_file_result::invalid == term.ReadLocalFile(path, 1000, 0, true, TempFileMarker, out), L"an offset past EOF must fail as an invalid request");
    VERIFY_ARE_EQUAL(static_cast<size_t>(0), out.size(), L"a failed read must leave the output empty");
    VERIFY_IS_TRUE(KittyFileExists(path), L"a failed t=t read must NOT delete its target, even a marked temp file");

    DeleteFileW(path.c_str());
}

void TerminalApiTest::ReadSharedMemoryCopiesSliceAndCloses()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    const auto name = KittyUniqueMappingName();
    const std::vector<uint8_t> content{ 'A', 'B', 'C', 'D', 'E', 'F' };
    auto mapping = KittyCreateMapping(name, content.size(), content);
    VERIFY_IS_TRUE(static_cast<bool>(mapping), L"failed to create the shared-memory test object");

    std::vector<uint8_t> out;
    VERIFY_IS_TRUE(Microsoft::Console::Utils::ReadSharedMemoryResult::ok == term.ReadSharedMemory(name, 2, 3, out));
    const std::vector<uint8_t> expected{ 'C', 'D', 'E' };
    VERIFY_IS_TRUE(out == expected, L"O=2,S=3 must copy exactly bytes [2,5)");

    // The protocol requires Windows terminals to close (not unlink) the object. Once
    // the creator closes its handle, no leaked terminal handle may keep the name alive.
    mapping.reset();
    wil::unique_handle reopened{ OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str()) };
    VERIFY_IS_FALSE(static_cast<bool>(reopened), L"the terminal must close its mapping handle before returning");
}

void TerminalApiTest::ReadSharedMemoryCapsAtMaxBytes()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    constexpr uint64_t cap = 32ull * 1024 * 1024;
    const auto name = KittyUniqueMappingName();
    auto mapping = KittyCreateMapping(name, cap + 1024 * 1024);
    VERIFY_IS_TRUE(static_cast<bool>(mapping), L"failed to create the oversize shared-memory object");

    std::vector<uint8_t> out;
    VERIFY_IS_TRUE(Microsoft::Console::Utils::ReadSharedMemoryResult::ok == term.ReadSharedMemory(name, 0, 0, out));
    VERIFY_ARE_EQUAL(static_cast<size_t>(cap), out.size(), L"S=0 must still honor the 32 MiB hard cap");
}

void TerminalApiTest::ReadSharedMemoryRejectsUnsafeNames()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    std::vector<uint8_t> out{ 1, 2, 3 };
    VERIFY_IS_TRUE(Microsoft::Console::Utils::ReadSharedMemoryResult::invalid == term.ReadSharedMemory(L"Global\\service-object", 0, 1, out), L"cross-session Global objects must be unreachable");
    VERIFY_IS_TRUE(Microsoft::Console::Utils::ReadSharedMemoryResult::invalid == term.ReadSharedMemory(L"Session\\1\\object", 0, 1, out), L"system and nested object-manager paths must be rejected");
    VERIFY_IS_TRUE(Microsoft::Console::Utils::ReadSharedMemoryResult::invalid == term.ReadSharedMemory(L"Local\\nested\\object", 0, 1, out), L"Local names may not escape into nested namespaces");
    const std::wstring nulName{ L"Local\\foo\0bar", 13 };
    VERIFY_IS_TRUE(Microsoft::Console::Utils::ReadSharedMemoryResult::invalid == term.ReadSharedMemory(nulName, 0, 1, out), L"embedded NULs must not truncate the opened name");
    VERIFY_ARE_EQUAL(static_cast<size_t>(0), out.size());
}

void TerminalApiTest::ReadSharedMemoryMissingFails()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    const auto name = KittyUniqueMappingName();
    std::vector<uint8_t> out;
    VERIFY_IS_TRUE(Microsoft::Console::Utils::ReadSharedMemoryResult::not_found == term.ReadSharedMemory(name, 0, 1, out));
    VERIFY_ARE_EQUAL(static_cast<size_t>(0), out.size());
}

void TerminalApiTest::ReadSharedMemoryRejectsOffsetPastEnd()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    const auto name = KittyUniqueMappingName();
    auto mapping = KittyCreateMapping(name, 4096);
    VERIFY_IS_TRUE(static_cast<bool>(mapping));

    std::vector<uint8_t> out{ 1 };
    VERIFY_IS_TRUE(Microsoft::Console::Utils::ReadSharedMemoryResult::invalid == term.ReadSharedMemory(name, 128 * 1024, 1, out));
    VERIFY_ARE_EQUAL(static_cast<size_t>(0), out.size());
}

void TerminalApiTest::ReadSharedMemoryRejectsReservedPages()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    const auto name = KittyUniqueMappingName();
    auto mapping = KittyCreateMapping(name, 64 * 1024, {}, PAGE_READWRITE | SEC_RESERVE);
    VERIFY_IS_TRUE(static_cast<bool>(mapping), L"failed to create the reserved shared-memory object");

    std::vector<uint8_t> out{ 1 };
    VERIFY_IS_TRUE(Microsoft::Console::Utils::ReadSharedMemoryResult::read_error == term.ReadSharedMemory(name, 0, 1, out));
    VERIFY_ARE_EQUAL(static_cast<size_t>(0), out.size());
}

void TerminalApiTest::ReadSharedMemoryRejectsPartiallyCommittedMapping()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    SYSTEM_INFO systemInfo{};
    GetSystemInfo(&systemInfo);
    const auto pageSize = static_cast<uint64_t>(systemInfo.dwPageSize);
    const auto name = KittyUniqueMappingName();
    auto mapping = KittyCreateMapping(name, pageSize * 2, {}, PAGE_READWRITE | SEC_RESERVE);
    VERIFY_IS_TRUE(static_cast<bool>(mapping), L"failed to create the reserved shared-memory object");

    const auto view = MapViewOfFile(mapping.get(), FILE_MAP_WRITE, 0, 0, 0);
    VERIFY_IS_NOT_NULL(view);
    const auto unmap = wil::scope_exit([&]() noexcept { UnmapViewOfFile(view); });
    VERIFY_ARE_EQUAL(view, VirtualAlloc(view, gsl::narrow_cast<size_t>(pageSize), MEM_COMMIT, PAGE_READWRITE));
    *static_cast<uint8_t*>(view) = 42;

    std::vector<uint8_t> out{ 1 };
    VERIFY_IS_TRUE(Microsoft::Console::Utils::ReadSharedMemoryResult::read_error == term.ReadSharedMemory(name, 0, 0, out));
    VERIFY_ARE_EQUAL(static_cast<size_t>(0), out.size());
}

void TerminalApiTest::KittyPlaceholderRendersInRealTerminal()
{
    Terminal term{ Terminal::TestDummyMarker{} };
    DummyRenderer renderer{ &term };
    term.Create({ 100, 100 }, 0, renderer);

    auto& tbi = *(term._mainBuffer);
    auto& sm = *(term._stateMachine);

    // Virtually store a 1x1 red image as id 1 (U=1 => no cursor draw).
    sm.ProcessString(L"\x1b_Ga=T,i=1,U=1,f=24,s=1,v=1;/wAA\x1b\\");
    // Foreground = image id 1 (RGB 0,0,1), then print one U+10EEEE placeholder cell.
    sm.ProcessString(L"\x1b[38;2;0;0;1m");
    sm.ProcessString(std::wstring{ L'\xDBFB', L'\xDEEE' });

    const auto placements = tbi.GetImages().All();
    VERIFY_ARE_EQUAL(size_t{ 1 }, placements.size(), L"the placeholder must register one direct-renderer fragment");
    if (!placements.empty())
    {
        const auto& pixel = placements.front().Surface().Pixels().front();
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), pixel.rgbRed);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), pixel.rgbGreen);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), pixel.rgbBlue);
        VERIFY_ARE_EQUAL((til::rect{ 0, 0, 1, 1 }), placements.front().CellBounds());
    }
}

// An engine that withholds the text pass's background fill from the cells an image
// covers has to paint those backgrounds itself, or the image composites over the
// default background instead of the cell's own. That means the row's per-column
// background colors have to reach the engine, not just which of them are default.
void TerminalApiTest::KittyImageRowCarriesEachCellsBackgroundColor()
{
    KittyRenderFixture fixture{ { 8, 3 }, 0 };
    auto& stateMachine = *fixture.terminal._stateMachine;

    // Two cells with an explicit background, then two that keep the default one.
    stateMachine.ProcessString(L"\x1b[48;2;4;5;6m  \x1b[0m  ");
    stateMachine.ProcessString(L"\x1b[1;1H");
    stateMachine.ProcessString(PlaceRedKittyImageBehindText);

    fixture.StartPainting();
    const auto frame = fixture.engine.Snapshot();

    const auto painted = std::ranges::find(frame.images, til::CoordType{ 0 }, &PaintedImage::targetRow);
    VERIFY_IS_TRUE(painted != frame.images.end(), L"the image row was never handed to the engine");

    const std::vector<uint8_t> expectedMask{ 0, 0, 1, 1, 1, 1, 1, 1 };
    VERIFY_ARE_EQUAL(expectedMask, painted->defaultBackgroundMask, L"only the two cells with an explicit background are non-default");

    VERIFY_ARE_EQUAL(size_t{ 8 }, painted->cellBackgrounds.size(), L"the engine needs one color per visible column");
    VERIFY_ARE_EQUAL(RGB(4, 5, 6), painted->cellBackgrounds.at(0), L"a cell's own background color must survive to the engine");
    VERIFY_ARE_EQUAL(RGB(4, 5, 6), painted->cellBackgrounds.at(1), L"a cell's own background color must survive to the engine");
    VERIFY_ARE_EQUAL(painted->cellBackgrounds.at(2), painted->cellBackgrounds.at(3), L"the default-background cells must agree");
    VERIFY_ARE_NOT_EQUAL(RGB(4, 5, 6), painted->cellBackgrounds.at(2), L"a default cell must not inherit the colored one");
}

void TerminalApiTest::RendererRetriesImagePreparationFailure()
{
    KittyRenderFixture fixture{ { 8, 3 }, 0 };
    fixture.terminal._stateMachine->ProcessString(L"X");
    fixture.engine.FailNextImagePreparation(E_OUTOFMEMORY);

    fixture.StartPainting();

    VERIFY_ARE_EQUAL(size_t{ 2 }, fixture.engine.ImageFramePreparationCalls(), L"a failed image preparation must escape the engine frame and trigger the renderer retry path");
    const auto frame = fixture.engine.Snapshot();
    VERIFY_IS_TRUE(std::ranges::any_of(frame.clusters, [](const auto& cluster) { return cluster.text.find(L'X') != std::wstring::npos; }), L"the retry must re-invalidate content consumed by the aborted frame");
}

void TerminalApiTest::KittyPlaceholderSuppressesGlyphOnPaintAndRepaint()
{
    KittyRenderFixture fixture{ { 8, 3 }, 0 };
    auto& buffer = *fixture.terminal._mainBuffer;
    auto& stateMachine = *fixture.terminal._stateMachine;

    stateMachine.ProcessString(StoreRedKittyImage);
    stateMachine.ProcessString(L"XY");
    stateMachine.ProcessString(SelectKittyImageAndBackground);
    stateMachine.ProcessString(KittyPlaceholder);

    const til::point placeholderPosition{ 2, 0 };
    VERIFY_ARE_EQUAL((til::point{ 3, 0 }), buffer.GetCursor().GetPosition(), L"the placeholder must advance the cursor by one cell");
    VERIFY_ARE_EQUAL(std::wstring{ KittyPlaceholder }, std::wstring{ buffer.GetRowByOffset(0).GlyphAt(2) }, L"glyph suppression must not alter stored text");
    const auto placeholderAttribute = buffer.GetRowByOffset(0).GetAttrByColumn(2);

    stateMachine.ProcessString(L"\x1b[0m\x1b[2;1H");
    stateMachine.ProcessString(OrdinaryCombiningText);

    fixture.StartPainting();
    auto frame = fixture.engine.Snapshot();
    VerifyPlaceholderFrame(frame, placeholderPosition, placeholderAttribute, 1);

    const auto ordinary = std::ranges::find(frame.clusters, til::point{ 0, 1 }, &PaintedCluster::position);
    VERIFY_IS_TRUE(ordinary != frame.clusters.end(), L"the ordinary combining sequence was not painted");
    if (ordinary != frame.clusters.end())
    {
        VERIFY_ARE_EQUAL(std::wstring{ OrdinaryCombiningText }, ordinary->text, L"ordinary Unicode combining sequences must remain unchanged");
    }

    fixture.Repaint();
    VerifyPlaceholderFrame(fixture.engine.Snapshot(), placeholderPosition, placeholderAttribute, 1);
}

void TerminalApiTest::KittyPlaceholderLeavesUnrecognizedTextUntouched()
{
    KittyRenderFixture fixture{ { 6, 2 }, 0 };
    auto& buffer = *fixture.terminal._mainBuffer;
    fixture.terminal._stateMachine->ProcessString(KittyPlaceholder);

    VERIFY_IS_NULL(buffer.GetRowByOffset(0).GetImageCellRef(0), L"no stored virtual placement should leave the private-use text unrecognized");
    fixture.StartPainting();

    const auto frame = fixture.engine.Snapshot();
    const auto cluster = std::ranges::find(frame.clusters, til::point{ 0, 0 }, &PaintedCluster::position);
    VERIFY_IS_TRUE(cluster != frame.clusters.end(), L"the unrecognized private-use text was not painted");
    if (cluster != frame.clusters.end())
    {
        VERIFY_ARE_EQUAL(std::wstring{ KittyPlaceholder }, cluster->text, L"unrecognized private-use text must reach the glyph renderer unchanged");
        VERIFY_ARE_EQUAL(1, cluster->columns);
    }
}

void TerminalApiTest::KittyPlaceholderSuppressesGlyphAfterResize()
{
    KittyRenderFixture fixture{ { 12, 4 }, 0 };
    auto& initialBuffer = *fixture.terminal._mainBuffer;
    auto& stateMachine = *fixture.terminal._stateMachine;

    stateMachine.ProcessString(StoreRedKittyImage);
    stateMachine.ProcessString(L"0123456789");
    stateMachine.ProcessString(SelectKittyImageAndBackground);
    stateMachine.ProcessString(KittyPlaceholder);

    const til::point oldPosition{ 10, 0 };
    VERIFY_IS_NOT_NULL(initialBuffer.GetRowByOffset(oldPosition.y).GetImageCellRef(oldPosition.x));
    const auto sixelSurface = std::make_shared<Image>(
        til::size{ 1, 1 },
        std::vector<RGBQUAD>{ RGBQUAD{ 255, 0, 0, 255 } });
    initialBuffer.GetMutableImages().Add(ImagePlacement{
        { 0, 1, ImagePlacement::Key::Protocol::Sixel },
        sixelSurface,
        { 0, 0, 1, 1 },
        0,
        {},
        {
            .cellSize = { 1, 1 },
            .targetWidth = 1,
            .targetHeight = 1,
        },
    });
    fixture.StartPainting();

    fixture.terminal.LockConsole();
    auto unlockAfterResize = wil::scope_exit([&fixture]() {
        fixture.terminal.UnlockConsole();
    });
    VERIFY_SUCCEEDED(fixture.terminal.UserResize({ 6, 4 }));
    unlockAfterResize.reset();
    fixture.Repaint();

    const auto& resizedBuffer = *fixture.terminal._mainBuffer;
    const auto movedPosition = FindKittyPlaceholder(resizedBuffer);
    VERIFY_IS_TRUE(movedPosition.has_value(), L"the placeholder metadata was lost during reflow");
    if (movedPosition)
    {
        VERIFY_ARE_EQUAL((til::point{ 4, 1 }), *movedPosition, L"the placeholder must reflow with its text cell");
        VERIFY_ARE_NOT_EQUAL(oldPosition, *movedPosition, L"the placeholder did not move during reflow");
        VERIFY_ARE_EQUAL(std::wstring{ KittyPlaceholder }, std::wstring{ resizedBuffer.GetRowByOffset(movedPosition->y).GlyphAt(movedPosition->x) });

        const auto screenPosition = *movedPosition - til::point{ 0, fixture.terminal.GetViewport().Top() };
        const auto attribute = resizedBuffer.GetRowByOffset(movedPosition->y).GetAttrByColumn(movedPosition->x);
        VerifyPlaceholderFrame(fixture.engine.Snapshot(), screenPosition, attribute, 1);
    }
    const auto resizedImages = resizedBuffer.GetImages().All();
    const auto resizedSixel = std::ranges::find_if(resizedImages, [](const ImagePlacement& placement) {
        return placement.Identity().protocol == ImagePlacement::Key::Protocol::Sixel;
    });
    VERIFY_IS_TRUE(resizedSixel != resizedImages.end(), L"relocating Kitty pixels must not drop the Sixel placement");
    VERIFY_ARE_EQUAL(sixelSurface.get(), resizedSixel->SurfacePointer().get());
    VERIFY_ARE_EQUAL(static_cast<BYTE>(255), resizedSixel->Surface().Pixels().front().rgbBlue);

    fixture.terminal.LockConsole();
    auto unlockAfterWiden = wil::scope_exit([&fixture]() {
        fixture.terminal.UnlockConsole();
    });
    VERIFY_SUCCEEDED(fixture.terminal.UserResize({ 12, 4 }));
    unlockAfterWiden.reset();
    fixture.Repaint();

    const auto& widenedBuffer = *fixture.terminal._mainBuffer;
    const auto widenedPosition = FindKittyPlaceholder(widenedBuffer);
    VERIFY_IS_TRUE(widenedPosition.has_value(), L"the placeholder metadata was lost while joining wrapped rows");
    if (widenedPosition)
    {
        VERIFY_ARE_EQUAL(oldPosition, *widenedPosition, L"widening must join the placeholder back into its original logical row");
        const auto attribute = widenedBuffer.GetRowByOffset(widenedPosition->y).GetAttrByColumn(widenedPosition->x);
        VerifyPlaceholderFrame(fixture.engine.Snapshot(), *widenedPosition, attribute, 1);
    }
    const auto widenedImages = widenedBuffer.GetImages().All();
    const auto widenedSixel = std::ranges::find_if(widenedImages, [](const ImagePlacement& placement) {
        return placement.Identity().protocol == ImagePlacement::Key::Protocol::Sixel;
    });
    VERIFY_IS_TRUE(widenedSixel != widenedImages.end(), L"joining wrapped rows must preserve the Sixel placement");
    VERIFY_ARE_EQUAL(sixelSurface.get(), widenedSixel->SurfacePointer().get());
}

void TerminalApiTest::KittyPlaceholderSuppressesGlyphAfterScroll()
{
    KittyRenderFixture fixture{ { 6, 3 }, 0 };
    auto& buffer = *fixture.terminal._mainBuffer;
    auto& stateMachine = *fixture.terminal._stateMachine;

    stateMachine.ProcessString(StoreRedKittyImage);
    stateMachine.ProcessString(L"\x1b[2;2H");
    stateMachine.ProcessString(SelectKittyImageAndBackground);
    stateMachine.ProcessString(KittyPlaceholder);

    const til::point oldPosition{ 1, 1 };
    fixture.StartPainting();
    fixture.terminal.LockConsole();
    auto unlockAfterScroll = wil::scope_exit([&fixture]() {
        fixture.terminal.UnlockConsole();
    });
    stateMachine.ProcessString(L"\x1b[3;1H\n");
    unlockAfterScroll.reset();
    fixture.Repaint();

    const auto movedPosition = FindKittyPlaceholder(buffer);
    VERIFY_IS_TRUE(movedPosition.has_value(), L"the placeholder metadata was lost during scrolling");
    if (movedPosition)
    {
        VERIFY_ARE_EQUAL((til::point{ 1, 0 }), *movedPosition, L"the placeholder must move with the scrolled row");
        VERIFY_ARE_NOT_EQUAL(oldPosition, *movedPosition);
        VERIFY_ARE_EQUAL(std::wstring{ KittyPlaceholder }, std::wstring{ buffer.GetRowByOffset(movedPosition->y).GlyphAt(movedPosition->x) });

        const auto attribute = buffer.GetRowByOffset(movedPosition->y).GetAttrByColumn(movedPosition->x);
        VerifyPlaceholderFrame(fixture.engine.Snapshot(), *movedPosition, attribute, 1);
    }
}

void TerminalApiTest::CrLfAndCsiFastPathsMatchSplitProcessing()
{
    // The parser executes a ground-state CR LF pair and a CSI final byte through fast
    // paths. Feeding one character per write bypasses the CR LF fusion (the pair is split
    // across writes), though not necessarily the CSI final-byte dispatch, which
    // StateMachineTest checks against ProcessCharacter. One character per write is the
    // reference for the whole and randomly chunked writes.
    struct Instance
    {
        Terminal term{ Terminal::TestDummyMarker{} };
        DummyRenderer renderer{ &term };
    };

    {
        Log::Comment(L"REP after a CR LF has nothing to repeat");
        Instance instance;
        instance.term.Create({ 20, 6 }, 0, instance.renderer);
        auto lock = instance.term.LockForWriting();
        instance.term.Write(L"abc\r\n\x1b[3b");
        const auto& buffer = *instance.term._mainBuffer;
        VERIFY_ARE_EQUAL(L"abc", buffer.GetRowByOffset(0).GetText().substr(0, 3));
        VERIFY_ARE_EQUAL(L"   ", buffer.GetRowByOffset(1).GetText().substr(0, 3));
        VERIFY_ARE_EQUAL(til::point(0, 1), buffer.GetCursor().GetPosition());
    }

    static constexpr std::wstring_view scenarios[] = {
        L"one\r\ntwo\r\nthree\r\nfour\r\nfive\r\nsix\r\nseven\r\neight\r\nnine\r\nten\r\n",
        L"\x1b[Habc\r\n\x1b[3b",
        L"\x1b[H01234567890123456789\r\nX\x1b[6;1H01234567890123456789\r\nY",
        L"\x1b[2;4r\x1b[4;1Ha\r\nb\r\nc\r\n\x1b[r",
        L"\x1b[2;3r\x1b[5;1Hz\r\nw\r\nv\r\n\x1b[r",
        L"\x1b[2;4r\x1b[?6h\x1b[Hp\r\nq\r\nr\r\ns\r\n\x1b[?6l\x1b[r",
        L"\x1b[?69h\x1b[3;10s\x1b[3;3Hx\r\ny\r\nz\x1b[?69l",
        L"\x1b[20hab\r\ncd\nef\r\n\x1b[20l",
        L"\x1b[44mbg\r\nbg\r\nbg\r\nbg\r\nbg\r\nbg\r\nbg\r\n\x1b[m",
        L"\x1b[?2lab\r\ncd\x1bY\"#ef\r\n\x1b<",
        L"\x1b[2 Pp2\r\nq2\r\n\x1b[1 P\x1b[U\r\nnp\r\n\x1b[V",
        L"\x1b[?1049hA\r\nB\r\nC\r\nD\r\nE\r\nF\r\nG\x1b[?1049l",
        L"\x1b[5H\x1b[5;10H\x1b[?25l\x1b[?25h\x1b[1:2m\x1b[5 q\x1b[12\x18\x1b[1\r;2H\x1b[m",
    };
    static constexpr std::wstring_view tokens[] = {
        L"a", L"Zq", L"0123456789", L"abcdefghijklmnopqrstuvwxy", L" ", L"\u304b",
        L"\r", L"\n", L"\r\n", L"\r\n", L"\r\n", L"\r\n", L"\r\r\n", L"\n\r", L"\t", L"\b",
        L"\x1b[2;4r", L"\x1b[r", L"\x1b[?6h", L"\x1b[?6l", L"\x1b[20h", L"\x1b[20l",
        L"\x1b[H", L"\x1b[3;7H", L"\x1b[6;1H", L"\x1b[A", L"\x1b[2B", L"\x1b[K", L"\x1b[3b",
        L"\x1b[31m", L"\x1b[44m", L"\x1b[m", L"\x1b[?69h\x1b[2;8s", L"\x1b[?69l",
        L"\x1b[?7l", L"\x1b[?7h", L"\x1b" L"D", L"\x1bM", L"\x1b[S", L"\x1b[L",
        L"\x1b[U", L"\x1b[V", L"\x1b[2 P", L"\x1b[1 P", L"\x1b[?1049h", L"\x1b[?1049l",
    };

    uint32_t seed = 0;
    const auto next = [&](const uint32_t bound) {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 8) % bound;
    };

    const auto dumpBuffer = [](const TextBuffer& buffer, std::wstring& text, std::vector<TextAttribute>& attrs) {
        const auto height = buffer.GetSize().Height();
        for (til::CoordType y = 0; y < height; ++y)
        {
            const auto& row = buffer.GetRowByOffset(y);
            text.append(row.GetText());
            text.append(row.WasWrapForced() ? L"|w" : L"|-");
            text.append(std::to_wstring(static_cast<int>(row.GetLineRendition())));
            text.push_back(L'\n');
            attrs.insert(attrs.end(), row.AttrBegin(), row.AttrEnd());
        }
        const auto& cursor = buffer.GetCursor();
        const auto position = cursor.GetPosition();
        text.append(L"cursor " + std::to_wstring(position.x) + L',' + std::to_wstring(position.y));
        if (const auto& delayed = cursor.GetDelayEOLWrap())
        {
            text.append(L" delayed " + std::to_wstring(delayed->x) + L',' + std::to_wstring(delayed->y));
        }
        text.append(cursor.IsVisible() ? L" visible\n" : L" hidden\n");
        attrs.push_back(buffer.GetCurrentAttributes());
    };
    const auto dump = [&](Terminal& term, std::vector<TextAttribute>& attrs) {
        std::wstring text;
        dumpBuffer(*term._mainBuffer, text, attrs);
        if (term._altBuffer)
        {
            text.append(L"alt\n");
            dumpBuffer(*term._altBuffer, text, attrs);
        }
        const auto viewport = term._mutableViewport;
        text.append(L"viewport " + std::to_wstring(viewport.Left()) + L',' + std::to_wstring(viewport.Top()) + L' ' +
                    std::to_wstring(viewport.Width()) + L'x' + std::to_wstring(viewport.Height()));
        text.append(term._inAltBuffer() ? L" alt" : L" main");
        return text;
    };

    const auto check = [&](const til::size size, const til::CoordType history) {
        Log::Comment(WEX::Common::NoThrowString().Format(L"Terminal %dx%d, %d rows of scrollback", size.width, size.height, history));
        std::array<std::unique_ptr<Instance>, 3> instances;
        std::vector<std::unique_lock<til::recursive_ticket_lock>> locks;
        for (auto& instance : instances)
        {
            instance = std::make_unique<Instance>();
            instance->term.Create(size, history, instance->renderer);
            locks.emplace_back(instance->term.LockForWriting());
        }
        auto& whole = instances[0]->term;
        auto& charwise = instances[1]->term;
        auto& chunked = instances[2]->term;

        // A wide glyph can't be placed in a single column, so leave it out there.
        seed = 0x2545F491;
        std::vector<std::wstring> inputs{ std::begin(scenarios), std::end(scenarios) };
        for (auto n = 0; n < 40; ++n)
        {
            auto& input = inputs.emplace_back();
            for (auto k = 0; k < 80; ++k)
            {
                const auto token = tokens[next(static_cast<uint32_t>(std::size(tokens)))];
                if (size.width > 1 || token != L"\u304b")
                {
                    input.append(token);
                }
            }
        }

        for (size_t index = 0; index < inputs.size(); ++index)
        {
            const std::wstring_view input{ inputs[index] };
            whole.Write(input);
            for (const auto& ch : input)
            {
                charwise.Write({ &ch, 1 });
            }
            for (size_t offset = 0; offset < input.size();)
            {
                const auto length = std::min<size_t>(1 + next(7), input.size() - offset);
                chunked.Write(input.substr(offset, length));
                offset += length;
            }

            std::vector<TextAttribute> wholeAttrs, charwiseAttrs, chunkedAttrs;
            const auto expected = dump(charwise, charwiseAttrs);
            const auto actualWhole = dump(whole, wholeAttrs);
            const auto actualChunked = dump(chunked, chunkedAttrs);
            if (expected != actualWhole || expected != actualChunked || charwiseAttrs != wholeAttrs || charwiseAttrs != chunkedAttrs)
            {
                Log::Comment(WEX::Common::NoThrowString().Format(L"Diverged after input %zu", index));
            }
            VERIFY_ARE_EQUAL(expected, actualWhole);
            VERIFY_ARE_EQUAL(expected, actualChunked);
            VERIFY_IS_TRUE(charwiseAttrs == wholeAttrs);
            VERIFY_IS_TRUE(charwiseAttrs == chunkedAttrs);
        }
    };

    check({ 20, 6 }, 4);
    // A single column page can't take the fused path, so this checks its fallback.
    check({ 1, 4 }, 2);
}
