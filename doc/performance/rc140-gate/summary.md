# Rejected 0.0.4.140 candidate: x64 VM gate runs vs `.138` under rule v2 (Dec 1, 2026)

**Result: not released. `.138` remains the latest release.** `.140` is the first candidate judged by [rule v2](../gate-calibration/summary.md). The first boot flagged one cell, the scroll_region final DA1 wait (+2.68%, 8 of 10 trials worse), and nothing else, so v2 required one confirmation boot with the build order reversed. The confirmation flagged the same cell again (+4.53%, 8/10). The equal-weight geometric mean of the two within-boot median ratios is 1.0360, above the 1.02 limit, so the decision is **FAIL** (reproduced). There is no further boot.

Neither boot had a hard breach: throughput, write phase and memory passed in both. Geometric mean over the seven Automatic workloads: throughput +0.69% and +0.48%, CPU per MiB +1.02% and −1.18%. Settled one-tab private commit was −0.14 and −0.20 MiB vs `.138`.

**Also flagged on the confirmation boot:** cold first captured output marker 348.6 vs 337.0 ms (+3.43%, 8/10), which was +0.56% (6/10) on the first boot. On the confirmation boot the cold window shown was +6.58% with 6 of 10 trials worse, below the trial-count threshold.

**Observation, not a cause:** `OpenConsoleInproc.dll`'s hot code section was identical to `.138`'s, and the scroll_region write phase passed on both boots (−0.34% and +0.58%). So the flagged time falls after the last write, in the final DA1 wait. This run cannot separate code changes, profile/layout changes or measurement variation, and no cause is claimed.

## Candidate

- Source: `main`'s code at [`d3b9f490`](https://github.com/crutkas/WinUI3_Terminal/commit/d3b9f49081f124e33b7545ef14848f227f8c17a9), which is `.138`'s DA1 fix plus the unreleased B-06 opacity, premultiply and vertical-only scrollbar changes. Later `main` commits are documentation only.
- x64 PGO: only `Microsoft.Terminal.Control.dll` was retrained, because its `.135` profile was stale for `main`'s Control changes. The other modules kept the `.135` profile, as in `.138`.
- The release visual gate (opacity, premultiply, scrollbar, 150% DPI) was not run, because the performance decision failed first.
- ARM64 was not measured.

## Method

- The same GPU-less nested Hyper-V VM (WARP), kit, workloads, writer and settings as the [`.139` gate](../rc139-gate/summary.md), with the candidate renamed. Baseline: released `.138`. Three builds interleaved, including the checksum-pinned Ghostty port (a pinned layout, not the downloadable v1.4.0-win.1 binaries).
- Two boots, each with 10 trials per build per cell and 250 counted trials, all 250 matched to writer records. The confirmation boot reversed the Terminal build order and slots. Payload bytes are writer-reported.
- First-boot limits: throughput, CPU per MiB, write phase and final DA1 wait more than 2% worse with at least 8 of 10 trials worse; startup more than 3% worse with at least 8 of 10; memory more than 0.5 MiB higher. Under v2, a throughput, write-phase or memory breach fails at once; CPU, startup or DA1-wait flags alone get one confirmation boot, and the same cell flagged again fails.

## First boot

Change is `.140` vs `.138`, with the number of `.140` trials worse than `.138`'s median. For throughput and the write phase a negative change is worse; for CPU per MiB, the DA1 wait and startup a positive change is worse.

| Workload | Graphics | Throughput to DA1 | Write phase | CPU per MiB | Final DA1 wait, ms `.140` / `.138` | DA1 wait change |
|---|---|---:|---:|---:|---|---:|
| seq | Automatic | +0.70% (3/10) | +0.71% (3/10) | −0.39% (5/10) | 15.17 / 14.41 | +5.22% (7/10) |
| cursor | Automatic | +1.50% (1/10) | +1.53% (1/10) | −0.19% (5/10) | 13.64 / 13.22 | +3.13% (7/10) |
| ascii | Automatic | +1.63% (1/10) | +1.64% (1/10) | +1.75% (8/10) | 5.37 / 5.26 | +2.20% (5/10) |
| sgr | Automatic | +1.81% (0/10) | +1.79% (0/10) | −0.58% (4/10) | 10.37 / 10.74 | −3.45% (2/10) |
| unicode | Automatic | −0.74% (9/10) | −0.74% (9/10) | −0.33% (4/10) | 4.55 / 4.71 | −3.49% (4/10) |
| scroll_region | Automatic | −0.28% (8/10) | −0.34% (8/10) | +1.43% (6/10) | 11.16 / 10.87 | **+2.68% (8/10) flag** |
| url | Automatic | +0.25% (3/10) | +0.86% (1/10) | +5.56% (6/10) | 4.59 / 4.54 | +1.02% (7/10) |
| sgr | Direct2D | +0.50% (3/10) | +0.48% (3/10) | +0.00% (5/10) | 10.55 / 10.54 | +0.09% (5/10) |
| ascii | Direct2D | +1.45% (2/10) | +1.51% (1/10) | +1.14% (6/10) | 5.20 / 5.42 | −4.03% (3/10) |

| Measure | `.140` | `.138` | Change |
|---|---:|---:|---:|
| cold window shown | 206.4 | 207.7 | −0.64% (4/10) |
| cold first captured output marker | 326.8 | 325.0 | +0.56% (6/10) |
| warm window shown | 89.1 | 90.7 | −1.69% (2/10) |
| warm first captured output marker | 198.0 | 191.8 | +3.27% (7/10) |

## Confirmation boot (order reversed)

| Workload | Graphics | Throughput to DA1 | Write phase | CPU per MiB | Final DA1 wait, ms `.140` / `.138` | DA1 wait change |
|---|---|---:|---:|---:|---|---:|
| seq | Automatic | −0.43% (6/10) | −0.43% (6/10) | +0.00% (5/10) | 14.56 / 14.34 | +1.54% (6/10) |
| cursor | Automatic | +1.98% (1/10) | +2.03% (1/10) | −5.95% (2/10) | 13.54 / 13.74 | −1.46% (2/10) |
| ascii | Automatic | +1.56% (1/10) | +1.47% (1/10) | +0.00% (5/10) | 5.71 / 5.68 | +0.47% (5/10) |
| sgr | Automatic | +0.63% (1/10) | +0.62% (1/10) | −2.55% (1/10) | 10.73 / 10.91 | −1.60% (4/10) |
| unicode | Automatic | −0.50% (8/10) | −0.54% (8/10) | −0.98% (4/10) | 4.71 / 4.70 | +0.07% (5/10) |
| scroll_region | Automatic | +0.48% (2/10) | +0.58% (2/10) | −1.06% (4/10) | 11.37 / 10.87 | **+4.53% (8/10) flag** |
| url | Automatic | −0.33% (7/10) | −0.56% (7/10) | +2.50% (5/10) | 4.59 / 4.55 | +0.84% (6/10) |
| sgr | Direct2D | +1.09% (1/10) | +1.10% (1/10) | −0.58% (3/10) | 10.66 / 10.41 | +2.40% (7/10) |
| ascii | Direct2D | +1.87% (1/10) | +1.85% (1/10) | −3.95% (0/10) | 5.36 / 5.62 | −4.52% (2/10) |

| Measure | `.140` | `.138` | Change |
|---|---:|---:|---:|
| cold window shown | 226.6 | 212.6 | +6.58% (6/10) |
| cold first captured output marker | 348.6 | 337.0 | **+3.43% (8/10) flag** |
| warm window shown | 90.1 | 91.2 | −1.27% (2/10) |
| warm first captured output marker | 195.3 | 202.4 | −3.50% (0/10) |

## v2 decision

| Cell | First boot `.140`/`.138` | Confirmation `.140`/`.138` | Combined (geometric mean) | Limit | Outcome |
|---|---:|---:|---:|---:|---|
| scroll_region (Automatic) final DA1 wait | 1.0268 (8/10) | 1.0453 (8/10) | 1.0360 | 1.02 | flagged again: FAIL |
| cold first captured output marker | 1.0056 (6/10) | 1.0343 (8/10) | 1.0198 | 1.03 | new flag on the confirmation |

The decision is performance only. It would not have authorized publication by itself; the visual, correctness and release gates are separate.

## Evidence (SHA-256)

| Artifact | SHA-256 |
|---|---|
| `.140` candidate portable x64 ZIP | `99ABB559B03EC703E4A0E8AFCB0BC6A19C749A89F362C02CFBEF56CB847AAAF1` |
| `.138` released portable x64 ZIP | `96306143F48053897412653C8FFFD38C0CF1F607D1D1C8B9CEB6900E08E88531` |
| Ghostty layout manifest (838 files) | `40A91D01A531768E06C259B24A24FB680C40C3FE0DF79F8BCD5D9BDE63C3A327` |
| Output writer (`vtwriter.exe`) | `67CDCB5B0A56B9D92CD3F47B61BF1719EC4412B23DF6539E76C30E79E0B22C65` |
| Terminal settings | `E9C286EAC7834B15EF45B8CFCE677998076C61B176F138BAAE5B5F2EC894A089` |
| Scorer (`shipgate139.py`, unchanged) | `C119D66C576C2989B50BADF2A9FE9A5ED5263D1E5038DF3A770F06450F9F15FE` |
| First-boot kit manifest | `B4FB5E6AA02A45EBE0EA51A854251581980C5580DC7A6DA7D9641A2F32883367` |
| Confirmation-boot kit manifest | `CF4C2DA160FEB167D2DB5A1022C07779DD7686D4CFE9F2B285EEF6A830909EDD` |
| First boot raw trials (`trials.jsonl`) | `BE8C79BDA2738F5EFC1AD75A5413B6790602F74205A4A91737B0AE7AEF7BF7BE` |
| First boot ship-gate output (`shipgate.json`) | `937B9E1DBF1E8973D2633283AFBE1EE2F483A14D04B23AFF1907C8C95C650CE1` |
| First boot scored archive manifest (`sha256.txt`) | `1C253BC6248783340151DD80B43F2F3F4963038FAF05F236DF706FB54B405EBF` |
| Confirmation boot raw trials (`trials.jsonl`) | `EEE7BD4481B8E137B683DA369BB7473A5D2EE783B20E45EFCC8CD1D7E5462F12` |
| Confirmation boot ship-gate output (`shipgate.json`) | `9403D51FEFF2E56A837B1FEFA41BA75259D1FCB897B19AB4FCB629FE7B43B5D9` |
| Confirmation boot scored archive manifest (`sha256.txt`) | `246F0B688697FA68EF880202C4CA015C121B0B51CD8AC4239CF3DC6B9F8F7015` |
| Two-boot v2 decision (`wt3pgo-140-twoboot-v2.json`) | `4594BBBD00529DE6F28ED07904563704E888183C552510072667C2F4CC72639C` |
| Two-boot seal (`wt3pgo-140-twoboot-supp-sha256.txt`) | `6F2F0DE8D88C6F95078F3F3351CF595F0001D1560D5645057782D154873BDB79` |
