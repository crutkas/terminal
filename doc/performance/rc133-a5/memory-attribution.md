# Where Terminal .133's extra memory goes

On a Windows 11 24H2 VM with **no hardware GPU**, WinUI 3 Terminal `.133` used **11.20 MiB more private commit than stock at one tab** and **7.45 MiB more at three tabs**. Software rendering (WARP) was the largest difference in *live heap allocations*. This is not a measurement of WARP on a hardware-accelerated PC, or of how much memory a change would save.

## What users pay per tab

Settled private commit in MiB, counting the terminal and its console hosts but not the identical test shells. The [startup and tab-memory run](startup-and-tab-memory.md) measured all three builds at all three tab counts. The separate allocation-tracing run took one sample per arm at one and three tabs only.

| Run and build | 1 tab | 2 tabs | 3 tabs |
|---|---:|---:|---:|
| Earlier, four-sweep median: `.133` | 30.17 | 35.21 | 40.49 |
| Earlier: stock `1.25.3131.0` | 18.77 | 25.77 | 32.77 |
| Earlier: Ghostty `1.4.0-win.1` | 18.04 | 33.09 | 44.10 |
| Allocation run, mode A: `.133` | 30.45 | Not measured | 40.88 |
| Allocation run, mode A: stock | 19.24 | Not measured | 33.42 |

These are OS private-commit counters (`GetProcessMemoryInfo`, `PrivateUsage`), not resident RAM or a sum of mapped DLL sizes. Stock included one `OpenConsole.exe` per tab; `.133` had none. At one tab the traced totals differed from the earlier medians by +0.28 MiB for `.133` and +0.47 MiB for stock. Deltas use the measurements before display rounding.

## Private commit vs. allocation events

Mode A recorded VirtualAlloc/VirtualFree without enabling heap tracing. Each page was tracked within its own process address space from commit to decommit/release. The residual is the OS counter minus commit accounted for by those events. It has **no proven allocator**.

| MiB | `.133`, 1 tab | Stock, 1 tab | `.133`, 3 tabs | Stock, 3 tabs |
|---|---:|---:|---:|---:|
| OS private commit | 30.45 | 19.24 | 40.88 | 33.42 |
| Outstanding commit tracked by VirtualAlloc events | 25.91 | 13.32 | 36.04 | 24.20 |
| Unattributed residual | 4.53 | 5.93 | 4.84 | 9.23 |

**Most of the difference was commit requested by the heap manager:** 21.18 vs. 10.35 MiB at one tab (**+10.83 MiB**), and 28.11 vs. 18.14 MiB at three (**+9.97 MiB**). This identifies how the pages were committed, not which components still held allocations on them.

| Breakdown of the tracked commit above, MiB | `.133`, 1 tab | Stock, 1 tab | `.133`, 3 tabs | Stock, 3 tabs |
|---|---:|---:|---:|---:|
| Heap manager on the commit stack | 21.18 | 10.35 | 28.11 | 18.14 |
| Other matched VirtualAlloc paths | 3.84 | 2.13 | 6.41 | 4.51 |
| Thread-stack class (creation or inferred guard-page growth) | 0.88 | 0.76 | 1.49 | 1.34 |
| Ambiguous stack match | 0.02 | 0.08 | 0.03 | 0.21 |

These are subdivisions of the VirtualAlloc subtotal, not additional memory. The offline replay matches the stack walk by timestamp, not its position in xperf's text export: unrelated events can appear between an allocation and its stack. Multiple tracked commits, threads or stack walks at the same timestamp are left ambiguous, even if the walks come from one thread. Cells are rounded independently.

## Who requested heap memory

Mode B measured **requested bytes still live on the heap**, not committed heap pages. These are separate runs and different quantities: **do not add the numbers below to mode A or divide them into shares of the 11.20 MiB private-commit gap.** The ETW heap run retained the segment heap and its process-tree private commit stayed within 0.90 MiB of mode A in all four comparisons. Snapshot mode (C) changed heap debug settings and increased memory; it is excluded.

| Live heap MiB, mode B | `.133`, 1 tab | Stock, 1 tab | `.133`, 3 tabs | Stock, 3 tabs |
|---|---:|---:|---:|---:|
| WARP software renderer | 10.16 | 2.10 | 13.78 | 5.67 |
| Binary XAML resource loading (XBF) | 2.00 | 0.20 | 2.00 | 0.19 |
| XAML framework, excluding XBF | 1.99 | 2.07 | 2.85 | 3.29 |
| D3D runtime | 1.32 | 0.69 | 1.78 | 1.32 |
| Composition | 0.91 | 0.26 | 0.98 | 0.30 |
| Direct2D | 0.81 | 0.56 | 1.35 | 1.06 |
| Terminal modules | 0.76 | 0.78 | 1.18 | 1.16 |
| DirectWrite | 0.43 | 0.30 | 0.63 | 0.48 |
| All other, unresolved and unlisted stacks (balance) | 1.66 | 1.72 | 2.08 | 2.31 |
| **Global outstanding requested bytes** | **20.04** | **8.68** | **26.63** | **15.78** |

Owners are allocation-stack classifications, not separate processes. XBF requires a binary-XAML load frame; a mapped XAML DLL is not counted as heap. Terminal-owned allocations are reported at module granularity. The balance includes allocations outside xperf's top-stack exports. There is no two-tab or Ghostty stack sample; the earlier report gives their region breakdown, not an allocator attribution.

## Two places to investigate

- **WARP worker pools.** The WARP live-heap difference at one tab was **+8.06 MiB**. Matching stacks containing `WarpPlatform::AllocPoolAllocator`, `Task_Transform` and `ThreadPool::WorkCallBack` accounted for **5.75 MiB in `.133` vs. 0.89 MiB in stock**: 4.86 MiB of that difference. These worker stacks do not identify the upstream requester. Separately, WARP stacks with Composition or XAML callers totaled 2.76 MiB in `.133` vs. 0.32 MiB in stock: **about 2.44 MiB extra**, not 2.76 MiB extra. Compare hardware and software rendering before generalizing the result.
- **Startup resource loading.** The XBF live-heap difference was **+1.80 MiB at one tab** and changed little at three. Two individual 631.8 KiB allocations in `.133` had a call path through `TerminalApp::App::Initialize` and `XamlControlsResources` into binary resource loading. This identifies a startup path worth testing; it does not prove the resources are duplicates or safe to remove. By comparison, the Terminal-module live-heap difference at one tab was **-0.02 MiB**.

Source: `wt3attr-133`, November 30, 2026. The `.133` and stock executables matched the earlier run. The two measured markers had the intended tab counts in both arms. xperf reported zero lost buffers and zero lost events in all four A/B traces. Raw system-wide traces are retained locally and are not published.
