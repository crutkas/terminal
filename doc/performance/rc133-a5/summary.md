**Released `.133` MSIX — scored comparison: `inconclusive`.**
Memory: not measured in this cohort and not gated.

Scorer reasons: seq CPU per MiB: the middle half of Terminal `.117` trials spanned 5.46% of the median (5% stability limit); ascii throughput: the middle half of Terminal `.117` trials spanned 6.06% of the median (5% stability limit); ascii CPU per MiB: the middle half of Terminal `.117` trials spanned 5.56% of the median (5% stability limit); scroll_region CPU per MiB: the middle half of Terminal `.117` trials spanned 5.05% of the median (5% stability limit); scroll_region CPU per MiB: the first-five and last-five medians for Terminal `.133` differed by 5.52% of the overall median (5% stability limit); url throughput: the middle half of Terminal `.117` trials spanned 6.60% of the median (5% stability limit); url CPU per MiB: the middle half of Terminal `.117` trials spanned 15.22% of the median (5% stability limit); cursor: Terminal `.133` throughput fell below the `.117` tolerance bound (46.23 vs bound 46.23 MiB/s; allowed deviation 2.51%); sgr: Terminal `.133` throughput fell below the `.117` tolerance bound (76.65 vs bound 81.20 MiB/s; allowed deviation 2.00%); sgr: Terminal `.133` CPU per MiB rose above the `.117` tolerance bound (26.97 vs bound 26.69 CPU ms/MiB; allowed deviation 3.67%); url: Terminal `.133` CPU per MiB rose above the `.117` tolerance bound (12.94 vs bound 12.94 CPU ms/MiB; allowed deviation 15.22%).

Medians across 10 trials per build and workload. Throughput is write to DA1 reply, not time to paint. CPU is process CPU milliseconds per MiB; lower is better. It includes the ConPTY process for Ghostty; both Terminal builds host ConPTY in-process. The comparison used one GPU-less Hyper-V VM with software rendering (WARP) and a frozen build of the Ghostty Windows port, not the downloadable release. It does not isolate the effect of WinUI 3.

| Workload | .133 MiB/s | Ghostty MiB/s | .117 MiB/s | .133 CPU ms/MiB | Ghostty CPU ms/MiB | .117 CPU ms/MiB | Stricter host-load check |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| seq | 38.63 | 24.47 | 38.57 | 42.36 | 63.05 | 43.03 | insufficient data |
| cursor | 46.23 | 32.76 | 47.42 | 42.85 | 53.34 | 43.03 | insufficient data |
| ascii | 211.40 | 74.83 | 214.73 | 9.95 | 21.88 | 9.89 | insufficient data |
| sgr | 76.65 | 40.32 | 82.86 | 26.97 | 64.68 | 25.75 | same verdict |
| unicode | 103.47 | 43.61 | 101.97 | 24.11 | 55.97 | 23.99 | not robust to host load |
| scroll_region | 80.39 | 26.57 | 79.39 | 22.09 | 50.23 | 22.34 | same verdict |
| url | 193.42 | 94.69 | 202.39 | 12.94 | 19.04 | 11.23 | same verdict |

Against frozen Ghostty, `.133` had higher median throughput in **7/7** workloads and lower median CPU per MiB in **7/7**.
Across workloads, throughput changed +41.1% to +202.6%; CPU per MiB changed -58.3% to -19.7% (negative is better for CPU).
Against Terminal `.117`, `.133` had higher median throughput in **3/7** workloads and lower median CPU per MiB in **3/7**.
Across workloads, throughput changed -7.5% to +1.5%; CPU per MiB changed -1.6% to +15.2% (negative is better for CPU).
Ties are not wins. These are descriptive medians, not significance tests. The stricter host-load check uses a subset of trials and does not change the full-run verdict.

Archived trial checks: 210/210 passed the content check; 210/210 passed the DA1 reply check. 140/140 Terminal trials passed all four Terminal-only checks (identity, settings, environment and direct write). Those four checks do not apply to Ghostty.

Host diagnostics: 22 events across 22 distinct (reason, interval) pairs. The [complete host warning list](host-warnings.json) includes the affected trial or collection phase, interval and observed counters for every event. Host-load warnings are disclosed, not grounds for discarding this comparison. The host-load estimate is not a proven upper bound; an empty warning list would not prove a quiet host.
Events by reason: foreign_row_limit: 4, vp_consistency: 18.
