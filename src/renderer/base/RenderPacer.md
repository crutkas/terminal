# Software-adapter frame pacing

`Renderer` opts into `RenderPacer` only when an engine reports a software adapter.
Only AtlasEngine does so, based on the selected DXGI adapter's
`DXGI_ADAPTER_FLAG_SOFTWARE`, not the requested graphics API or a user preference.
This covers both Direct2D (Automatic on WARP) and Direct3D. Hardware adapters retain
their existing DXGI pacing, including high-refresh displays.

Frame starts are separated by `min(100 ms, max(16 ms, 2.5 * previous cost))`.
The pure policy accepts caller-supplied steady-clock timestamps. The existing
atomic redraw predicate coalesces notifications until painting takes the console
lock; notifications during the paced wait neither restart it nor queue frames.
After the previous deadline has passed, a request is immediate and clears the old
sample. The pacer never creates redraw requests or periodic idle wakeups.

## Cost measurement

The sample begins immediately before `PaintFrame` and ends after the next
`_waitUntilCanRender`, **before** waiting for redraws/timers or adaptive pacing.
This includes preparation, backend drawing, `Present1(1)` (and fallback
`Present(1)`), and DXGI's subsequent frame-latency wait. Timing only `PaintFrame`
would miss asynchronous WARP rasterizer work on worker threads.

This is deliberately a conservative **wall-time readiness proxy**, not measured
WARP CPU time or a GPU fence. It includes vsync/compositor/scheduling delays and
other engines' readiness waits; when no presentation occurred it also includes
AtlasEngine's existing 8 ms throttle. The 40% policy applies to this proxy only
until the 100 ms ceiling is reached; it is not a guarantee of process-wide CPU
duty. DXGI readiness is not proof that every WARP worker is idle.

Adapter discovery happens during the initial present, so the first frame cannot
be sampled as software; sampling starts with the next frame. Adapter removal or
switching away from software resets the sample. Disabled painting resets it on
the next loop. All pacing state is render-thread-owned.

## Waiting and cancellation

A lazily created high-resolution waitable timer uses
`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`; unsupported versions fall back to a
normal waitable timer. Other high-resolution creation failures are logged before
trying the fallback. Timer setup/wait failures fail fast, matching existing
renderer waits rather than spinning or silently removing pacing.

The paced wait also waits on shutdown and painting-disabled events. Redraw
notifications deliberately do not interrupt it. Timer expiry is rechecked against
the steady-clock deadline. No console lock is held while waiting. The existing
DXGI readiness wait and redraw/timer wait are unchanged.

## Standalone policy tests

From this directory in an x64 Visual Studio developer command prompt:

```
cl /nologo /std:c++20 /EHsc /W4 /WX RenderPacerTests.cpp
RenderPacerTests.exe
```

Tests cover immediate idle frames, the 16 ms floor, 40% cost spacing, the 100 ms
ceiling, asynchronous-ready samples, burst deadline stability and the renderer's
atomic coalescing protocol, reset, and defensive clock handling. They do not
exercise the full renderer, DXGI, or prove performance. Full build and VM
head-to-head validation are required before promotion.
