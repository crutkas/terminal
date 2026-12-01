# Rejected 0.0.4.137 candidate: x64 VM gate run vs `.135` (Dec 1, 2026)

**Result: not released. `.135` remains the latest release.** The candidate failed its fixed ship rule on two throughput cells:
- unicode, 130.93 vs 135.59 MiB/s (−3.44%);
- scroll_region, 97.63 vs 100.91 MiB/s (−3.24%).

In both cells, all 10 `.137` trials were below the same-run `.135` median. The cause is unknown. The two cells that rejected `.136` passed this time: cursor CPU per MiB was +2.46% (7 of 10 trials worse) and cold window show 208.8 vs 208.9 ms (5 of 10 worse). The B-06 visual check was not run, because it was conditional on a pass. There is no retry. An earlier attempt the night before was void: the host slept before any measurement, so it is not another data point.

## Candidate

- Source: [`eac23e02`](https://github.com/crutkas/WinUI3_Terminal/commit/eac23e029890d9e441faa1b3db78edbd12649ee0). It is `main` at `b785fd00` plus a placement-robust rewrite of the SGR parser's CSI-parameter digit loop and a build check that enforces it.
- What `b785fd00` adds over `.135`: the vertical-only scrollbar template, the B-06 opacity fix and the color-premultiply fix.
- x64 PGO, retrained on this source.
- The committed code-placement check passed with no exception: the digit loop fits in one cache line, and in two at worst, at every 16-byte placement. The older head-to-`;` block metric still measures three lines and is reported only.

## Method

- One GPU-less nested Hyper-V VM; the terminal renders through WARP (software).
- Three builds, interleaved:
  - the `.137` candidate;
  - released `.135`;
  - the checksum-pinned Ghostty port (a pinned layout, not the downloadable v1.4.0-win.1 binaries), on the Automatic cells only.
- Cells: seven workloads with the Automatic graphics setting, plus `sgr` and `ascii` with Direct2D forced.
- Each build ran 10 trials per cell: 250 counted trials and 0 failures. The writer-reported payload bytes per workload were the same across all three builds. The historical writer did not prove that each write call completed; there is no evidence that any measured write failed.
- Every WT3 trial ran in-process.
- Throughput is measured from writer start to the DA1 reply, not to paint.
- CPU is the terminal's process tree, in milliseconds per MiB; lower is better.
- Values are medians.

### Throughput and CPU, Automatic graphics

| Workload | `.137` MiB/s | `.135` MiB/s | Ghostty MiB/s | `.135` / Ghostty | `.137` CPU ms/MiB | `.135` CPU ms/MiB | Ghostty CPU ms/MiB | `.135` CPU vs Ghostty |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| seq | 52.34 | 52.36 | 27.73 | 1.89× | 31.49 | 31.68 | 52.43 | −39.6% |
| cursor | 62.07 | 61.64 | 38.40 | 1.61× | 33.08 | 32.29 | 44.56 | −27.5% |
| ascii | 307.01 | 302.27 | 93.03 | 3.25× | 7.02 | 7.26 | 16.78 | −56.7% |
| sgr | 101.61 | 98.67 | 49.01 | 2.01× | 20.99 | 21.17 | 49.06 | −56.8% |
| unicode | 130.93 | 135.59 | 49.80 | 2.72× | 19.04 | 18.68 | 49.92 | −62.6% |
| scroll_region | 97.63 | 100.91 | 30.25 | 3.34× | 17.70 | 17.58 | 43.27 | −59.4% |
| url | 257.36 | 261.03 | 115.72 | 2.26× | 9.28 | 9.28 | 15.14 | −38.7% |

- `.137` vs `.135`: geometric mean throughput −0.44% and CPU per MiB +0.03%.
- Regression rule: more than 2% worse **and** at least 8 of 10 trials worse, on the same metric. Only unicode and scroll_region throughput met it.

### Direct2D forced

| Workload | `.137` MiB/s | `.135` MiB/s | Throughput | `.137` CPU ms/MiB | `.135` CPU ms/MiB | CPU per MiB |
|---|---:|---:|---:|---:|---:|---:|
| sgr | 101.96 | 99.21 | +2.76% | 21.05 | 21.66 | −2.82% |
| ascii | 303.27 | 298.62 | +1.56% | 5.40 | 5.55 | −2.75% |

### Startup (ms, median of 10)

| Measure | `.137` | `.135` | Change | `.137` trials worse |
|---|---:|---:|---:|---:|
| cold window shown | 208.8 | 208.9 | −0.07% | 5 of 10 |
| cold first captured output marker | 323.7 | 327.6 | −1.17% | 3 of 10 |
| warm window shown | 89.3 | 92.8 | −3.75% | 1 of 10 |
| warm first captured output marker | 193.2 | 197.5 | −2.17% | 3 of 10 |

The first-captured-marker rows are the first captured frame showing the test child's output, an upper bound, not display latency.

### Memory

Settled one-tab private commit, process tree, n = 70 each:
- `.137` 29.96 MiB;
- `.135` 30.16 MiB;
- Ghostty 20.94 MiB.

## `.135` vs Ghostty

In this run, released `.135` was 1.61–3.34× faster than the checksum-pinned Ghostty port at median writer-to-DA1 throughput, with 27.5–62.6% lower CPU per MiB, across all seven Automatic workloads (10 trials each). Ghostty used less settled one-tab private commit. This is not hardware input or display latency, and it is not ARM64 evidence.

**Write phase vs final DA1 wait (same records):** excluding the final DA1 wait, `.135` had 1.66–3.47× the median writer-reported throughput of the pinned Ghostty build on all seven Automatic workloads. The elapsed time from the last write to the final DA1 reply was 17.59–76.65 ms for `.135` and 1.26–3.37 ms for Ghostty. With the wait included, the 1.61–3.34× throughput, CPU and memory figures above stand. This decomposes the same result; it is not a new run, a speedup, a causal claim or a display-latency claim.

## Notes

- Not measured: real GPU hardware, ARM64, typing latency.

## Evidence (SHA-256)

| Artifact | SHA-256 |
|---|---|
| `.137` candidate portable x64 ZIP | `58F01285D0C3304EA15D0167DC191F95DB8104300A05A98898E834A1A0E74196` |
| `.137` `Microsoft.Terminal.Control.dll` | `F205CE9601E5146F66813AA17B521AADCB668429B50325A3FAF69EEE984A5AB5` |
| `.135` released portable x64 ZIP | `00FF75C02A82F97D2D6DE8906F1D2EE2703B85EA8834D4E1543D34F041D74569` |
| Ghostty layout manifest (838 files) | `40A91D01A531768E06C259B24A24FB680C40C3FE0DF79F8BCD5D9BDE63C3A327` |
| Output writer (`vtwriter.exe`) | `67CDCB5B0A56B9D92CD3F47B61BF1719EC4412B23DF6539E76C30E79E0B22C65` |
| Terminal settings | `E9C286EAC7834B15EF45B8CFCE677998076C61B176F138BAAE5B5F2EC894A089` |
| Raw trials (`trials.jsonl`) | `486A2314C11C993F5B84A5DD38B85F25DDB921E4EAE6AD48C7A9F8FE1C593178` |
| Startup rows (`all.jsonl`) | `1A8325036F084A4A31403339758FB45A69E3235865D9C8E95110D9D9E128DD99` |
| Medians (`medians.json`) | `04C2A733EE97BCA7535546B34C02D1BFDB9D576D66D5718A186448C9AEED1EEC` |
| Ship-gate verdict (`shipgate.json`) | `753C188A37556437B99C52B8825A271267BB4DFD9DACCC9C30A40540FD92F48B` |
