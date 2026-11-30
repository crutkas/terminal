# Terminal .133 vs historical stock: measured values and an estimate

Stock Terminal did **not** run in [the official .133 comparison (A5)](https://github.com/crutkas/WinUI3_Terminal/blob/976d94a8e44120abe4c16f87cdf9ab98caa5a4fd/doc/performance/rc133-a5/summary.md). The measured stock values below are from the retained **1.18-based** build in the earlier November 17 run (h2h12), **not current retail 1.25**. The estimated columns answer a narrower question: what if that older stock build had changed in the same proportion as Ghostty between the two runs?

### Output throughput (MiB/s; higher is better)

| Workload | Stock, measured Nov 17 | Stock, estimated under A5 conditions | .133, measured in A5 | .133 vs estimated stock |
|---|---:|---:|---:|---:|
| Sequential | 25.60 | 23.97 | 38.63 | +61.1% |
| Cursor | 35.27 | 34.05 | 46.23 | +35.8% |
| ASCII | 87.54 | 77.78 | 211.40 | +171.8% |
| Styled text (SGR) | 50.89 | 46.14 | 76.65 | +66.2% |
| Unicode | 48.15 | 47.25 | 103.47 | +119.0% |
| Scroll region | 29.08 | 27.98 | 80.39 | +187.4% |

### CPU cost (CPU ms/MiB; lower is better)

| Workload | Stock, measured Nov 17 | Stock, estimated under A5 conditions | .133, measured in A5 | .133 vs estimated stock |
|---|---:|---:|---:|---:|
| Sequential | 94.79 | 111.14 | 42.36 | -61.9% |
| Cursor | 72.08 | 75.18 | 42.85 | -43.0% |
| ASCII | 24.96 | 29.34 | 9.95 | -66.1% |
| Styled text (SGR) | 52.05 | 60.43 | 26.97 | -55.4% |
| Unicode | 47.54 | 48.88 | 24.11 | -50.7% |
| Scroll region | 83.98 | 91.31 | 22.09 | -75.8% |

For each workload and metric, multiply its historical stock median by the A5 Ghostty median divided by the historical Ghostty median. The calculations use unrounded medians (six trials per build and workload in h2h12; ten in A5). CPU includes the separate console host where applicable. Throughput measures output through the terminal reply, not time to paint.

Both plans pin identical Ghostty files (838 of 838) and configuration. Even so, Ghostty throughput fell 1.9-11.2% and its CPU cost rose 2.8-17.5% between runs. There is no same-run stock observation to verify that stock would have moved proportionally. URL is omitted: h2h12 did not verify URL detection. Memory and startup are not estimated, and this calculation does not change A5's verdict.

Source records (SHA-256): h2h12 parent postflight `F4E2C78C4B1B2B8EACF086294BF8A901442BC35FD21C8BEEC358A13FD01F6EB2`; A5 score `8FD245BC7400B0ED363B978AFE2A1C23E5876C87CC046D1046128F3C5669685B`.
