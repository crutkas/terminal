# Rejected 0.0.4.139 candidate: x64 VM gate run vs `.138` (Dec 1, 2026)

**Result: not released. `.138` remains the latest release.** The candidate failed the published ship rule (to the final DA1 reply), the write-phase rule and the final-DA1-wait rule, all fixed before the run. Failing cells:
- sgr (automatic) CPU per MiB +4.06%, 10 of 10 trials worse;
- unicode (automatic) throughput −2.55%, 10 of 10 trials worse;
- sgr (direct2d) CPU per MiB +2.65%, 8 of 10 trials worse;
- unicode (automatic) write-phase throughput −2.63%, 10 of 10 trials worse;
- scroll_region (automatic) final DA1 wait +8.60%, 9 of 10 trials worse;
- startup cold window shown 216.1 vs 209.0 ms (+3.42%), 9 of 10 trials worse;
- startup cold first captured output marker 346.8 vs 330.7 ms (+4.85%), 8 of 10 trials worse.

Geometric mean over the seven Automatic workloads: throughput −0.77% and CPU per MiB +0.26%. Settled one-tab private commit was 30.15 MiB for `.139` vs 30.07 MiB for `.138` (Ghostty 20.88 MiB), within the limit.

**What differs from `.138`:** the other app binaries (`WindowsTerminal.exe`, `TerminalApp.dll`, `Microsoft.Terminal.Control.dll`, `TerminalConnection.dll`, Settings, UI) match `.138` in executable code, though not necessarily in every byte. Only `OpenConsoleInproc.dll` differed in executable code on the measured WT path. It carries four console-host commits (a REP correctness fix, exact replay outside ANSI mode, more query sequences kept log-eligible, and a comment) **and** a retrained PGO profile with a new code layout. This run cannot separate code changes, profile/layout changes, or measurement variation, and no cause is claimed. A follow-up experiment measures the gate's own noise floor and the retrain/layout band separately.

**Known issue still in the latest release (`.138`):** after a non-SGR CSI sequence with colon subparameters (for example `CSI 1:2 C`), the in-process console host's snapshot can lose the remembered character, so a following REP (`CSI Ps b`) can give console-API readers different cells than the terminal shows. The rejected `.139` contained the fix.

## Candidate

- Source: local commit `1ee3489a` (not published), which is the `.138` commit [`8e847c32`](https://github.com/crutkas/WinUI3_Terminal/commit/8e847c3233d72dee80ed4c164d0d37885d062a69) plus four reviewed console-host commits. `src/host` only.
- x64 PGO: Control and the app modules were linked against the same `.135` profile as `.138`. Only `OpenConsoleInproc.dll` was retrained (28 new training profiles), because the classifier changes removed the profile from five hot functions. `OpenConsole.exe` stayed on the `.135` profile and does not run in the in-process trials.
- ARM64 was not measured.

## Method

- The same GPU-less nested Hyper-V VM (WARP) and the same kit as the `.138` gate, with only the arms renamed. Baseline: released `.138`.
- Three builds, interleaved: `.139`, `.138`, and the checksum-pinned Ghostty port on the Automatic cells. Ghostty is a pinned layout, not the downloadable v1.4.0-win.1 binaries.
- 10 trials per build per cell; 250 counted trials, with writer records matched for 250. Payload bytes are writer-reported.
- Regression rules, fixed before the run and applied per metric:
  - throughput, CPU per MiB, write-phase throughput and final DA1 wait: more than 2% worse **and** at least 8 of 10 trials worse;
  - startup: median more than 3% worse **and** at least 8 of 10 trials worse;
  - memory: settled one-tab private commit median more than 0.5 MiB above `.138`.

### Throughput to the final DA1 reply, and CPU through DA1 + 5 s

| Workload | Graphics | `.139` MiB/s | `.138` MiB/s | Throughput | Trials worse | `.139` CPU ms/MiB | `.138` CPU ms/MiB | CPU per MiB | Trials worse |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| seq | Automatic | 54.06 | 54.29 | −0.43% | 7/10 | 30.88 | 30.82 | +0.20% | 5/10 |
| cursor | Automatic | 62.99 | 63.49 | −0.78% | 8/10 | 32.96 | 32.35 | +1.89% | 6/10 |
| ascii | Automatic | 307.51 | 309.37 | −0.60% | 6/10 | 7.20 | 7.26 | −0.84% | 4/10 |
| sgr | Automatic | 101.73 | 101.81 | −0.08% | 5/10 | 21.90 | 21.05 | +4.06% | 10/10 |
| unicode | Automatic | 135.10 | 138.63 | −2.55% | 10/10 | 18.55 | 18.61 | −0.33% | 5/10 |
| scroll_region | Automatic | 104.56 | 104.70 | −0.13% | 7/10 | 17.15 | 17.21 | −0.35% | 5/10 |
| url | Automatic | 283.42 | 285.76 | −0.82% | 6/10 | 9.03 | 9.28 | −2.63% | 2/10 |
| sgr | Direct2D | 102.26 | 102.35 | −0.09% | 6/10 | 21.29 | 20.75 | +2.65% | 8/10 |
| ascii | Direct2D | 305.27 | 304.46 | +0.27% | 2/10 | 5.46 | 5.25 | +4.07% | 7/10 |

### Write phase and final DA1 wait

| Workload | Graphics | Write throughput | Trials worse | Final DA1 wait, ms `.139` / `.138` | Change | Trials worse |
|---|---|---:|---:|---|---:|---:|
| seq | Automatic | −0.48% | 7/10 | 14.17 / 13.88 | +2.06% | 7/10 |
| cursor | Automatic | −0.78% | 8/10 | 13.64 / 13.33 | +2.31% | 7/10 |
| ascii | Automatic | −0.60% | 6/10 | 5.67 / 5.64 | +0.46% | 5/10 |
| sgr | Automatic | −0.16% | 7/10 | 10.18 / 10.86 | −6.29% | 0/10 |
| unicode | Automatic | −2.63% | 10/10 | 4.77 / 4.75 | +0.46% | 5/10 |
| scroll_region | Automatic | −0.06% | 6/10 | 11.15 / 10.27 | +8.60% | 9/10 |
| url | Automatic | −0.93% | 6/10 | 4.41 / 4.67 | −5.50% | 3/10 |
| sgr | Direct2D | −0.17% | 6/10 | 10.08 / 10.46 | −3.59% | 2/10 |
| ascii | Direct2D | +0.24% | 4/10 | 5.73 / 5.79 | −1.16% | 4/10 |

### Startup (ms, median of 10)

| Measure | `.139` | `.138` | Change | Trials worse |
|---|---:|---:|---:|---:|
| cold window shown | 216.1 | 209.0 | +3.42% | 9/10 |
| cold first captured output marker | 346.8 | 330.7 | +4.85% | 8/10 |
| warm window shown | 92.0 | 91.6 | +0.41% | 7/10 |
| warm first captured output marker | 194.6 | 202.2 | −3.73% | 3/10 |

The first-captured-marker rows are an upper bound, not display latency.

### Released `.138` vs pinned Ghostty, same run (Automatic)

Both builds were measured in this run, interleaved with `.139`. The `.138` ZIP, Ghostty layout, writer and settings are the same as in the [`.138` run](../rc138-gate/summary.md), and payload bytes were equal per workload across all three builds. Write-phase throughput runs from the start of the workload until the last write returns, so it excludes the final DA1 wait.

| Workload | `.138` / Ghostty write-phase throughput | `.138` / Ghostty throughput to DA1 | `.138` CPU per MiB vs Ghostty | Final DA1 wait, ms `.138` / Ghostty |
|---|---:|---:|---:|---|
| seq | 1.97× | 1.96× | −41.3% | 13.88 / 1.64 |
| cursor | 1.67× | 1.66× | −29.1% | 13.33 / 1.57 |
| ascii | 3.32× | 3.30× | −55.7% | 5.64 / 1.29 |
| sgr | 2.10× | 2.08× | −56.9% | 10.86 / 1.85 |
| unicode | 2.82× | 2.81× | −62.7% | 4.75 / 3.33 |
| scroll_region | 3.50× | 3.47× | −60.5% | 10.27 / 1.28 |
| url | 2.58× | 2.49× | −46.5% | 4.67 / 1.29 |

Ghostty answered the final DA1 sooner in every workload and used less settled one-tab private commit (20.88 vs 30.07 MiB). This is not hardware input or display latency, and it is not ARM64 evidence.

## Evidence (SHA-256)

| Artifact | SHA-256 |
|---|---|
| `.139` candidate portable x64 ZIP | `C771BCE125AACD19ED1DE86AF3062E026F45638329EF2550734787069CC046C5` |
| `.138` released portable x64 ZIP | `96306143F48053897412653C8FFFD38C0CF1F607D1D1C8B9CEB6900E08E88531` |
| Ghostty layout manifest (838 files) | `40A91D01A531768E06C259B24A24FB680C40C3FE0DF79F8BCD5D9BDE63C3A327` |
| Output writer (`vtwriter.exe`) | `67CDCB5B0A56B9D92CD3F47B61BF1719EC4412B23DF6539E76C30E79E0B22C65` |
| Terminal settings | `E9C286EAC7834B15EF45B8CFCE677998076C61B176F138BAAE5B5F2EC894A089` |
| Raw trials (`trials.jsonl`) | `F99BFAB76F31108BDF2E011EDD994A4B89C4C804B34716BDC97C81D26BA8EEC6` |
| Startup rows (`all.jsonl`) | `712350B79A406FA55ABCCA068C0F41078CA62CEF6021C6BE48D2BD723726872B` |
| Medians (`medians.json`) | `15F5A8CD9BB410BB95EDC4D21F1B4DAD29C6351911194AE8741DADBA8058684A` |
| Ship-gate verdict (`shipgate.json`) | `5C1C2D7BEEA56E5CCE8040DCB83423387CD88C2D6B95106F4E3BE6838DEE2C4F` |
| Scored archive manifest (`sha256.txt`) | `4C1F426B4CFAD0FA3E6E30ED8E2B5D51185A666AFE2C111BD3FE0620BA170076` |
