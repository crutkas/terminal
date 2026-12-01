# Rejected 0.0.4.136 candidate: x64 VM gate run vs `.135` (Nov 30, 2026)

**Result: not released. `.135` remains the latest release.** The candidate failed its fixed ship rule on two cells:
- cursor CPU per MiB, +7.86%, with 10 of 10 trials above the `.135` median;
- cold window show, 227.3 vs 219.5 ms (+3.54%), with 8 of 10 trials worse.

SGR passed on both graphics APIs. Memory was flat. The cause of the two failures is unknown. The B-06 visual check was not run, because it was conditional on a pass. There is no retry.

The same run also re-measured the released `.135` against the checksum-pinned Ghostty port (second table below).

## Candidate

- Source: `main` at [`b785fd00`](https://github.com/crutkas/WinUI3_Terminal/commit/b785fd00351012fcf271008658fb4641f7532fba). It is `.135` plus the vertical-only scrollbar template, the B-06 opacity fix and the color-premultiply fix.
- x64 PGO build, relinked against the `.135` training profile.
- Static exception: the repository's SGR code-placement check failed on this binary, because the CSI-parameter loop spans three 64-byte cache lines against a limit of two. The gate owner waived it for this exact binary only, to let the SGR cells decide; the repository default is unchanged.

## Method

- One GPU-less nested Hyper-V VM; the terminal renders through WARP (software).
- Three builds, interleaved:
  - the `.136` candidate;
  - released `.135`;
  - the checksum-pinned Ghostty port (a pinned layout, not the downloadable v1.4.0-win.1 binaries), on the Automatic cells only.
- Cells: seven workloads with the Automatic graphics setting, plus `sgr` and `ascii` with Direct2D forced.
- Each build ran 10 trials per cell: 250 counted trials and 0 failures. The writer-reported payload bytes per workload were the same across all three builds. The historical writer did not prove that each write call completed; there is no evidence that any measured write failed.
- Every WT3 trial ran in-process.
- Throughput is measured from writer start to the DA1 reply, not to paint.
- CPU is the terminal's process tree, in milliseconds per MiB; lower is better.
- Values are medians.

### Throughput and CPU, Automatic graphics

| Workload | `.136` MiB/s | `.135` MiB/s | Ghostty MiB/s | `.135` / Ghostty | `.136` CPU ms/MiB | `.135` CPU ms/MiB | Ghostty CPU ms/MiB | `.135` CPU vs Ghostty |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| seq | 52.55 | 53.11 | 27.66 | 1.92× | 31.37 | 31.62 | 52.00 | −39.2% |
| cursor | 62.02 | 62.09 | 38.28 | 1.62× | 33.51 | 31.07 | 43.88 | −29.2% |
| ascii | 302.37 | 305.96 | 94.92 | 3.22× | 7.23 | 7.23 | 15.96 | −54.7% |
| sgr | 100.15 | 99.28 | 48.46 | 2.05× | 20.93 | 21.05 | 50.83 | −58.6% |
| unicode | 127.43 | 127.87 | 46.59 | 2.74× | 19.47 | 19.59 | 52.55 | −62.7% |
| scroll_region | 99.03 | 100.38 | 29.57 | 3.39× | 18.13 | 18.07 | 45.35 | −60.2% |
| url | 217.37 | 210.74 | 102.46 | 2.06× | 12.45 | 11.72 | 15.38 | −23.8% |

- `.136` vs `.135`: geometric mean throughput −0.01% and CPU per MiB +1.73%.
- Only cursor CPU (+7.86%, 10 of 10 trials worse) met the regression rule: more than 2% worse **and** at least 8 of 10 trials worse, on the same metric.

### Direct2D forced

| Workload | `.136` MiB/s | `.135` MiB/s | Throughput | `.136` CPU ms/MiB | `.135` CPU ms/MiB | CPU per MiB |
|---|---:|---:|---:|---:|---:|---:|
| sgr | 95.35 | 95.03 | +0.34% | 23.43 | 23.55 | −0.52% |
| ascii | 263.31 | 260.33 | +1.14% | 5.83 | 6.10 | −4.50% |

### Startup (ms, median of 10)

| Measure | `.136` | `.135` | Change | `.136` trials worse |
|---|---:|---:|---:|---:|
| cold window shown | 227.3 | 219.5 | +3.54% | 8 of 10 |
| cold first captured output marker | 347.3 | 339.1 | +2.41% | 9 of 10 |
| warm window shown | 93.3 | 93.7 | −0.46% | 5 of 10 |
| warm first captured output marker | 203.8 | 205.3 | −0.71% | 4 of 10 |

The first-captured-marker rows are the first captured frame showing the test child's output, an upper bound, not display latency.

### Memory

Settled one-tab private commit, process tree, n = 70 each:
- `.136` 30.05 MiB;
- `.135` 30.11 MiB;
- Ghostty 20.94 MiB.

## `.135` vs Ghostty

On this x64 software-rendered VM, released `.135` was 1.62–3.39× faster than the checksum-pinned Ghostty port at median writer-to-DA1 throughput, with 23.8–62.7% lower CPU per MiB, across all seven Automatic workloads (10 trials each). Settled one-tab private commit favored Ghostty: 20.94 vs 30.11 MiB. This is not hardware input or display latency, and it is not ARM64 evidence.

## Notes

- The separate check that the forced-Direct2D cells really used the Direct2D backend first read an archived profile file that had been modified after the build. It was redone with a corrected check. The two failures and the Ghostty comparison do not depend on that check.
- Not measured: real GPU hardware, ARM64, typing latency.

## Evidence (SHA-256)

| Artifact | SHA-256 |
|---|---|
| `.136` candidate portable x64 ZIP | `831E9A5E7AE9DC4C8B041E64FF72088CBF8909C4C2B81F90C58E6183587D5FD5` |
| `.136` `Microsoft.Terminal.Control.dll` | `4F1C4FD1A8D64CF100D055E53F72F42375EAE4BEC600AA6061D5FE4F4EF5DDCC` |
| `.135` released portable x64 ZIP | `00FF75C02A82F97D2D6DE8906F1D2EE2703B85EA8834D4E1543D34F041D74569` |
| Ghostty layout manifest (838 files) | `40A91D01A531768E06C259B24A24FB680C40C3FE0DF79F8BCD5D9BDE63C3A327` |
| Output writer (`vtwriter.exe`) | `67CDCB5B0A56B9D92CD3F47B61BF1719EC4412B23DF6539E76C30E79E0B22C65` |
| Terminal settings | `E9C286EAC7834B15EF45B8CFCE677998076C61B176F138BAAE5B5F2EC894A089` |
| Raw trials (`trials.jsonl`) | `6513DBC6183F1DCA056156447AABC6BFD2CFC0E3742F0EFACA2E5756D0CD7BD2` |
| Startup rows (`all.jsonl`) | `78561C55F012EE35064AE938D12D161CEFDB7597978C255C6ECFB1DF5D0C63D4` |
| Medians (`medians.json`) | `A29FECAC634B71D5AFF5BD18138DEFC5BEF8A5FE02DD53E6370BABA6E15A1C9F` |
| Ship-gate verdict (`shipgate.json`) | `DC90BEBBD44EF1322C259DC89C507250650085A5CDEC0C680D4C3B8A63708450` |
