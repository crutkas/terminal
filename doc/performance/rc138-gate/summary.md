# Released 0.0.4.138: x64 VM gate run vs `.135` (Dec 1, 2026)

**Result: released as [`v0.0.4.138-preview`](https://github.com/crutkas/WinUI3_Terminal/releases/tag/v0.0.4.138-preview).** The candidate passed the published ship rule, measured to the final DA1 reply, and the write-phase rule that was fixed before the run. **Most of the measured gain comes from the benchmark's endpoint.** Every workload ends with a DA1 query. Before this change, that query made the in-process console host re-parse its output log before the reply could be read. Write-phase throughput, which excludes the final DA1 wait, was flat to slightly lower. This is not faster writing.

## Candidate

- Source: [`8e847c32`](https://github.com/crutkas/WinUI3_Terminal/commit/8e847c3233d72dee80ed4c164d0d37885d062a69). It is `.135` plus one console-host change: plain DA1 (`CSI c`) is added to the direct-write classifier's snapshot-safe sequences. It sits on the release line `release/0.0.4.138`, taken from `.135`. The same change is on `main` as [`5b618795`](https://github.com/crutkas/WinUI3_Terminal/commit/5b61879570c2a6dad7c2508c718ba14333d63fc0), whose `src/host` tree is identical.
- x64 PGO, relinked against `.135`'s training profile with the same coverage. The app modules match `.135` apart from link identity. Only `OpenConsoleInproc.dll` and `OpenConsole.exe` carry the change.
- `main`'s unreleased visual fixes (B-06 opacity, premultiply, vertical-only scrollbar) are not in this candidate.

## Method

- One GPU-less nested Hyper-V VM; the terminal renders through WARP (software).
- Three builds, interleaved:
  - `.138`;
  - released `.135`;
  - the checksum-pinned Ghostty port on the Automatic cells. It is a pinned layout, not the downloadable v1.4.0-win.1 binaries.
- Cells: seven workloads with the Automatic graphics setting, plus `sgr` and `ascii` with Direct2D forced.
- 10 trials per build per cell: 250 counted trials and 0 failures. Payload bytes are writer-reported and were the same per workload across the three builds.
- All 180 measured WT3 trials and all four WT3 warm-ups ran in-process.
- Values are medians.

### Rule 2: throughput to the final DA1 reply, CPU through DA1 + 5 s

Throughput is bytes divided by the time from the start of the workload to the final DA1 reply. CPU per MiB covers the terminal's process tree from before the start until 5 s after the DA1 reply: the write phase, the final DA1 wait and 5 s idle. That window is evidence the removed re-parse isn't deferred within it. It is not proof that no work is deferred past it.

| Workload | Graphics | `.138` MiB/s | `.135` MiB/s | Throughput | `.138` CPU ms/MiB | `.135` CPU ms/MiB | CPU per MiB |
|---|---|---:|---:|---:|---:|---:|---:|
| url | Automatic | 282.14 | 248.42 | +13.58% | 10.25 | 10.01 | +2.44% |
| sgr | Automatic | 101.13 | 98.13 | +3.06% | 21.11 | 21.29 | −0.86% |
| unicode | Automatic | 136.65 | 132.85 | +2.86% | 18.92 | 18.86 | +0.32% |
| scroll_region | Automatic | 103.64 | 100.77 | +2.84% | 17.94 | 17.64 | +1.73% |
| cursor | Automatic | 62.84 | 61.44 | +2.28% | 31.43 | 33.14 | −5.16% |
| seq | Automatic | 53.47 | 52.62 | +1.60% | 31.92 | 31.68 | +0.77% |
| ascii | Automatic | 301.22 | 299.61 | +0.54% | 7.26 | 7.32 | −0.83% |
| sgr | Direct2D | 101.25 | 98.06 | +3.25% | 20.99 | 21.78 | −3.64% |
| ascii | Direct2D | 300.75 | 294.25 | +2.21% | 5.46 | 5.52 | −1.11% |

Geometric mean over the seven Automatic workloads: **+3.75% throughput and −0.25% CPU per MiB**. No cell met the regression rule, which is more than 2% worse **and** at least 8 of 10 trials worse, on the same metric.

### Rule 6: write phase and final DA1 wait, reported separately

Write throughput runs from the start of the workload until the last write returns. The final DA1 wait runs from the last write to the DA1 reply. Both come from each trial's own writer record; all 250 counted trials matched. A write-phase regression would have blocked the release.

| Workload | Graphics | `.138` write MiB/s | `.135` write MiB/s | Write throughput | `.138` trials below `.135` median | Final DA1 wait, ms `.138` / `.135` / Ghostty |
|---|---|---:|---:|---:|---:|---|
| url | Automatic | 293.80 | 286.78 | +2.45% | 2/10 | 4.79 / 17.45 / 1.35 |
| sgr | Automatic | 102.02 | 101.96 | +0.06% | 5/10 | 10.74 / 48.54 / 1.68 |
| unicode | Automatic | 137.38 | 138.62 | −0.89% | 8/10 | 4.70 / 39.85 / 3.73 |
| scroll_region | Automatic | 104.61 | 104.85 | −0.23% | 5/10 | 11.35 / 48.77 / 1.25 |
| cursor | Automatic | 63.26 | 63.45 | −0.31% | 8/10 | 13.60 / 66.46 / 1.70 |
| seq | Automatic | 53.79 | 54.34 | −1.02% | 9/10 | 14.47 / 77.09 / 1.67 |
| ascii | Automatic | 303.07 | 307.39 | −1.41% | 6/10 | 5.12 / 21.51 / 1.28 |
| sgr | Direct2D | 102.11 | 101.86 | +0.25% | 4/10 | 10.77 / 48.60 / — |
| ascii | Direct2D | 302.50 | 301.66 | +0.28% | 4/10 | 5.63 / 21.74 / — |

- Write-phase geometric mean over the seven Automatic workloads: **−0.20%**.
  - `seq`, `cursor` and `unicode` writes were slightly slower in 8–9 of 10 trials. All were under the 2% rule, and the cause isn't established.
- The final DA1 wait fell 73–88%. It is still above the pinned Ghostty build's 1.25–3.73 ms, and the remaining 4.7–14.5 ms isn't attributed.

### Startup (ms, median of 10)

| Measure | `.138` | `.135` | Change | `.138` trials worse |
|---|---:|---:|---:|---:|
| cold window shown | 221.7 | 214.1 | +3.55% | 6 of 10 |
| cold first captured output marker | 339.6 | 339.5 | +0.05% | 5 of 10 |
| warm window shown | 91.1 | 91.4 | −0.26% | 5 of 10 |
| warm first captured output marker | 198.1 | 201.1 | −1.49% | 4 of 10 |

No startup cell met the regression rule, and the startup code is unchanged from `.135`. The first-captured-marker rows are an upper bound, not display latency.

### Memory

Settled one-tab private commit, process tree, n = 70 each:
- `.138` 30.18 MiB;
- `.135` 30.20 MiB;
- pinned Ghostty 20.12 MiB.

### `.138` vs pinned Ghostty, same run (Automatic)

| Workload | `.138` / Ghostty write-phase throughput | `.138` / Ghostty throughput to DA1 | `.138` CPU per MiB vs Ghostty |
|---|---:|---:|---:|
| seq | 1.97× | 1.96× | −41.0% |
| cursor | 1.66× | 1.65× | −31.1% |
| ascii | 3.88× | 3.86× | −62.6% |
| sgr | 2.26× | 2.24× | −60.7% |
| unicode | 3.02× | 3.01× | −65.4% |
| scroll_region | 3.74× | 3.71× | −62.0% |
| url | 3.10× | 2.99× | −34.4% |

`.138` led on all seven workloads even in the write phase, which excludes the final DA1 wait. Ghostty answered the final DA1 sooner in every workload (Rule 6 table) and used less settled one-tab private commit (20.12 vs 30.18 MiB). This is not hardware input or display latency, and it is not ARM64 evidence.

## Notes

- Not measured: real GPU hardware, ARM64 performance and startup, typing latency.
- Other query sequences may still take the console host's re-parse path, for example DSR/CPR, DECRQM, DA2/DA3, XTVERSION and OSC queries. They are unchanged.

## Evidence (SHA-256)

| Artifact | SHA-256 |
|---|---|
| `.138` portable x64 ZIP | `96306143F48053897412653C8FFFD38C0CF1F607D1D1C8B9CEB6900E08E88531` |
| `.135` released portable x64 ZIP | `00FF75C02A82F97D2D6DE8906F1D2EE2703B85EA8834D4E1543D34F041D74569` |
| Ghostty layout manifest (838 files) | `40A91D01A531768E06C259B24A24FB680C40C3FE0DF79F8BCD5D9BDE63C3A327` |
| Output writer (`vtwriter.exe`) | `67CDCB5B0A56B9D92CD3F47B61BF1719EC4412B23DF6539E76C30E79E0B22C65` |
| Terminal settings | `E9C286EAC7834B15EF45B8CFCE677998076C61B176F138BAAE5B5F2EC894A089` |
| Raw trials (`trials.jsonl`) | `92A514AE816EB062C6E92E78FE0E4A15647DC7C642D38162330D0597065DF835` |
| Startup rows (`all.jsonl`) | `6127895F8948FB6827E37C1BF4298EC93C523C3F963B1AC4656E229D1EAAE0A3` |
| Medians (`medians.json`) | `9861EC1BCFF56D5ED5CD520D8B1CE5785040C14790EB69BC28A04AB9ACD36FF9` |
| Ship-gate verdict (`shipgate.json`) | `9BA6F72696E9F23173EEF886B11ADBBCBAEFFAC89D4776690CC70C2A0F2DDF3C` |
