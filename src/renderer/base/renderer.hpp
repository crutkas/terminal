// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include "../../buffer/out/textBuffer.hpp"
#include "../inc/IRenderEngine.hpp"
#include "../inc/RenderSettings.hpp"
#include <memory>

namespace Microsoft::Console::Render
{
    enum class InhibitionSource
    {
        Client, // E.g. VT sequences
        Host, // E.g. because the window is out of focus
        User, // The user turned it off
    };

    class Renderer
    {
    public:
        Renderer(RenderSettings& renderSettings, IRenderData* pData);
        ~Renderer();

        IRenderData* GetRenderData() const noexcept;

        TimerHandle RegisterTimer(const char* description, TimerCallback routine, std::weak_ptr<void> lifetime = {});
        bool IsTimerRunning(TimerHandle handle) const;
        TimerDuration GetTimerInterval(TimerHandle handle) const;
        void StartTimer(TimerHandle handle, TimerDuration delay);
        void StartTimerAt(TimerHandle handle, std::chrono::steady_clock::time_point deadline);
        void StartRepeatingTimer(TimerHandle handle, TimerDuration interval);
        void StopTimer(TimerHandle handle);

        void NotifyPaintFrame() noexcept;
        // For callers holding the console lock, which the render thread also holds
        // while resetting _redraw: a pending redraw can't be missed, so skip the locked RMW.
        void NotifyPaintFrameLocked() noexcept
        {
            if (!_redraw.load(std::memory_order_relaxed))
            {
                NotifyPaintFrame();
            }
        }
        void SynchronizedOutputChanged() noexcept;
        void AllowCursorVisibility(InhibitionSource source, bool enable) noexcept;
        void AllowCursorBlinking(InhibitionSource source, bool enable) noexcept;
        void TriggerSystemRedraw(const til::rect* const prcDirtyClient);
        void TriggerRedraw(const Microsoft::Console::Types::Viewport& region);
        void TriggerRedraw(const til::point* const pcoord);
        void TriggerRedrawAll(const bool backgroundChanged = false, const bool frameChanged = false);
        void TriggerTeardown() noexcept;

        void TriggerSelection();
        void TriggerSearchHighlight(const std::vector<til::point_span>& oldHighlights);
        void TriggerScroll();
        void TriggerScroll(const til::point* const pcoordDelta);
        void TriggerRotationScroll(const til::point* const pcoordDelta);

        void TriggerTitleChange();

        void TriggerNewTextNotification(const std::wstring_view newText);

        void TriggerFontChange(const int iDpi,
                               const FontInfoDesired& FontInfoDesired,
                               _Out_ FontInfo& FontInfo);

        void UpdateSoftFont(const std::span<const uint16_t> bitPattern,
                            const til::size cellSize,
                            const size_t centeringHint);

        [[nodiscard]] HRESULT GetProposedFont(const int iDpi,
                                              const FontInfoDesired& FontInfoDesired,
                                              _Out_ FontInfo& FontInfo);

        bool IsGlyphWideByFont(const std::wstring_view glyph);

        void EnablePainting();

        void AddRenderEngine(_In_ IRenderEngine* const pEngine);
        void RemoveRenderEngine(_In_ IRenderEngine* const pEngine);

        void SetBackgroundColorChangedCallback(std::function<void()> pfn);
        void SetFrameColorChangedCallback(std::function<void()> pfn);
        void SetRendererEnteredErrorStateCallback(std::function<void()> pfn);

        void UpdateHyperlinkHoveredId(uint16_t id) noexcept;
        void UpdateLastHoveredInterval(const std::optional<interval_tree::IntervalTree<til::point, size_t>::interval>& newInterval);

        // GH#14000 prototype: coalesces the TriggerRedraw() calls of one console-locked write
        // into a single engine Invalidate() + NotifyPaintFrame() at scope exit. Only the thread
        // that opened the outermost scope defers, and only while every engine opts in via
        // IRenderEngine::SupportsDeferredInvalidate(). Scopes opened by other threads while the
        // owner has suspended the lock are inert and do not affect the owner's nesting depth. The scope must be opened, used and closed
        // while that thread holds the console lock; the lock must not be released in between
        // without calling FlushDeferredRedraw() first.
        class DeferredRedrawScope
        {
        public:
            explicit DeferredRedrawScope(Renderer& renderer) noexcept;
            ~DeferredRedrawScope();
            DeferredRedrawScope(const DeferredRedrawScope&) = delete;
            DeferredRedrawScope& operator=(const DeferredRedrawScope&) = delete;

        private:
            Renderer& _renderer;
            bool _engaged;
        };
        void FlushDeferredRedraw() noexcept;

        enum DeferMutation : uint8_t
        {
            DeferMutationNone = 0,
            DeferMutationSkipScopeExitFlush = 1,
            DeferMutationSkipPreEngineFlush = 2,
            DeferMutationSkipPaintFlush = 4,
            // Not a fault injection: disables scroll coalescing to model the per-line (uncoalesced) path.
            DeferMutationNoScrollCoalesce = 8,
        };
        void SetDeferMutationForTesting(uint8_t mutation) noexcept;
        size_t PaintNotificationsForTesting() const noexcept;

    protected:
        // Paints one frame on the calling thread. The render thread is the only caller in
        // a real host, which is why this is not public; it is reachable by a derived class
        // so that DummyRenderer can offer tests a paint that does not depend on a thread
        // being scheduled.
        [[nodiscard]] HRESULT PaintFrame();

    private:
        struct TimerRoutine
        {
            const char* description = nullptr;
            TimerRepr interval = 0;
            TimerRepr next = 0;
            // Held by shared_ptr so the render thread can run a callback after
            // releasing the lock, without the slot being reused underneath it.
            std::shared_ptr<TimerCallback> routine;
            // A lifetime-bound timer retires itself once its owner is gone, so a
            // caller that can outlive its own registration doesn't have to
            // unregister from a destructor racing the render thread.
            std::weak_ptr<void> lifetime;
            bool lifetimeBound = false;
        };

        // Caches some essential information about the active composition.
        // This allows us to properly invalidate it between frames, etc.
        struct CompositionCache
        {
            til::point absoluteOrigin;
            TextAttribute baseAttribute;
        };

        static GridLineSet s_GetGridlines(const TextAttribute& textAttribute) noexcept;
        static bool s_IsSoftFontChar(const std::wstring_view& v, const size_t firstSoftFontChar, const size_t lastSoftFontChar);

        // Base rendering loop
        static DWORD WINAPI s_renderThread(void*) noexcept;
        DWORD _renderThread() noexcept;
        [[nodiscard]] bool _waitUntilCanRender() noexcept;

        // Timer handling
        void _startTimer(TimerHandle handle, TimerRepr delay, TimerRepr interval);
        DWORD _calculateTimerMaxWait() noexcept;
        void _waitUntilTimerOrRedraw() noexcept;
        void _tickTimers() noexcept;
        static TimerRepr _timerInstant() noexcept;
        static TimerRepr _timerSaturatingAdd(TimerRepr a, TimerRepr b) noexcept;
        static TimerRepr _timerSaturatingSub(TimerRepr a, TimerRepr b) noexcept;
        static DWORD _timerToMillis(TimerRepr t) noexcept;

        // Actual rendering
        [[nodiscard]] HRESULT _PaintFrame(unsigned int attempt) noexcept;
        [[nodiscard]] HRESULT _PaintFrameForEngine(_In_ IRenderEngine* const pEngine) noexcept;
        void _disablePainting() noexcept;
        void _synchronizeWithOutput() noexcept;
        bool _CheckViewportAndScroll();
        void _scheduleRenditionBlink();
        [[nodiscard]] HRESULT _PaintBackground(_In_ IRenderEngine* const pEngine);
        void _PaintBufferOutput(_In_ IRenderEngine* const pEngine, bool directImagesSupported);
        void _PaintBufferOutputComposition(const ROW& r, ROW& scratch, const Composition& activeComposition) const;
        void _PaintBufferOutputHelper(_In_ IRenderEngine* const pEngine, TextBufferCellIterator it, const til::point target);
        void _prepareImageFrame();
        void _buildImageRowBackgrounds(const ROW& r);
        bool _rowHasDirectImages(til::CoordType row, ImagePlacement::RenderPosition* underlay = nullptr) const noexcept;
        void _PaintBufferOutputGridLineHelper(_In_ IRenderEngine* const pEngine, const TextAttribute textAttribute, const size_t cchLine, const til::point coordTarget, bool hasPattern);
        bool _isHoveredHyperlink(const TextAttribute& textAttribute) const noexcept;
        void _PaintSelection(_In_ IRenderEngine* const pEngine);
        void _PaintCursor(_In_ IRenderEngine* const pEngine);
        [[nodiscard]] HRESULT _UpdateDrawingBrushes(_In_ IRenderEngine* const pEngine, const TextAttribute attr, const bool usingSoftFont, const bool isSettingDefaultBrushes);
        [[nodiscard]] HRESULT _PerformScrolling(_In_ IRenderEngine* const pEngine);
        void _ScrollPreviousSelection(const til::point delta);
        [[nodiscard]] HRESULT _PaintTitle(IRenderEngine* const pEngine);
        bool _isInHoveredInterval(til::point coordTarget, bool hasPattern) const noexcept;
        void _updateCursorInfo();
        void _invalidateCurrentCursor() const;
        void _invalidateOldComposition();
        void _prepareNewComposition();
        [[nodiscard]] HRESULT _PrepareRenderInfo(_In_ IRenderEngine* const pEngine);

        // Constructor parameters, weakly referenced
        RenderSettings& _renderSettings;
        IRenderData* _pData = nullptr; // Non-ownership pointer

        // Base render loop & timer management
        wil::srwlock _threadMutex;
        wil::unique_handle _thread;
        wil::unique_event _shutdownEvent;
        wil::unique_event _paintingDisabledEvent;
        wil::slim_event_manual_reset _enable;
        std::atomic<bool> _redraw;
        std::atomic<bool> _threadKeepRunning{ false };
        std::atomic<DWORD> _renderThreadId{ 0 };
        til::small_vector<IRenderEngine*, 2> _engines;
        // Timers may now be registered and stopped from threads other than the
        // render thread, so the list needs a lock; the two built-in timers no
        // longer have it to themselves.
        mutable wil::srwlock _timerMutex;
        til::small_vector<TimerRoutine, 4> _timers;

        static constexpr size_t _firstSoftFontChar = 0xEF20;
        size_t _lastSoftFontChar = 0;

        uint16_t _hyperlinkHoveredId = 0;
        std::optional<interval_tree::IntervalTree<til::point, size_t>::interval> _hoveredInterval;

        CursorOptions _currentCursorOptions{};
        TimerHandle _cursorBlinker;
        uint64_t _cursorBufferMutationId = 0;
        uint64_t _cursorCursorMutationId = 0; // Stupid name, but it's _cursor related and stores the cursor mutation id.
        til::enumset<InhibitionSource, uint8_t> _cursorVisibilityInhibitors{ InhibitionSource::Host };
        til::enumset<InhibitionSource, uint8_t> _cursorBlinkingInhibitors;
        bool _cursorBlinkerOn = false;

        TimerHandle _renditionBlinker;

        Microsoft::Console::Types::Viewport _viewport;
        std::optional<CompositionCache> _compositionCache;
        std::vector<Cluster> _clusterBuffer;
        std::vector<uint8_t> _backgroundMask;
        std::vector<COLORREF> _backgroundColors;
        std::vector<ImagePlacement> _imagePlacements;
        std::vector<ImageFrameInfo::Surface> _imageSurfaces;
        std::function<void()> _pfnBackgroundColorChanged;
        std::function<void()> _pfnFrameColorChanged;
        std::function<void()> _pfnRendererEnteredErrorState;
        bool _isSynchronizingOutput = false;
        bool _forceUpdateViewport = false;

        til::point_span _lastSelectionPaintSpan{};
        size_t _lastSelectionPaintSize{};
        std::vector<til::rect> _lastSelectionRectsByViewport{};

        bool _beginDeferredRedraw() noexcept;
        void _endDeferredRedraw() noexcept;
        void _flushDeferredRedrawLocked() noexcept;
        void _flushBeforeEngineCall() noexcept;
        // _deferDepth, _deferPending and _deferRect are only accessed under the console lock.
        // _deferOwner is atomic because unlocked callers of TriggerRedraw() compare against it.
        std::atomic<DWORD> _deferOwner{ 0 };
        // True iff every engine returns SupportsDeferredInvalidate(); recomputed on Add/RemoveRenderEngine.
        std::atomic<bool> _deferEnginesOptIn{ false };
        uint32_t _deferDepth = 0;
        bool _deferPending = false;
        til::rect _deferRect{};
        // Sum of coalesced upward buffer-rotation scrolls (<= 0), emitted before _deferRect.
        til::CoordType _deferScrollY = 0;
        uint8_t _deferMutation = DeferMutationNone;
        std::atomic<size_t> _paintNotifications{ 0 };
    };
}
