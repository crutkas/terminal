# Performance improvement tally (WT3 / in-process ConPTY prototype)

A running record of major product improvements, verified measurements and their caveats.
The step-by-step admission and reconciliation journal is kept outside the repository.
The rules each release is judged by are in [gate-rules.md](gate-rules.md).

**Latest release (December 7, 2026):** [WinUI 3 Terminal `.156`, x64 (PGO) and ARM64, MSIX, portable ZIP and self-contained portable ZIP](https://github.com/crutkas/WinUI3_Terminal/releases/tag/v0.0.4.156-preview) ([`b36c8cb7`](https://github.com/crutkas/WinUI3_Terminal/commit/b36c8cb79bcdb129a4c013c5170b6f7ef92538db), on `release/0.0.4.156` from `.155`). Command search now shows a currently bound palette shortcut once, hides it when unbound, and puts it in the tooltip when the title bar is narrow. Its text and accessible name use resources. Settings uses a plain "In use" caption for color schemes and neutral Startup tile icons. This is UI cleanup, not a throughput improvement. The terminal control and both console hosts have code identical to `.155`. The four source commits are also on `main`; its `src` tree matches the release.

**`.156` vs `.155` (x64 VM; initial gate and reversed-slot confirmation, not pooled):** Automatic throughput geometric mean was +0.00% / +0.26%, and CPU per MiB +1.61% / -0.44%. Settled one-tab private commit was 29.97 / 30.03 MiB vs 29.93 / 30.00 MiB, deltas +0.037 / +0.029 MiB, below the +0.5 MiB limit. ASCII/Direct2D throughput was -4.72% / +2.70%, write throughput -4.66% / +2.84%, CPU per MiB +11.17% / -3.38%, and final DA1 wait +5.96% / +3.16%. Confirmation ASCII/Automatic DA1 was +4.45% (10/10 longer). CPU and DA1 were report-only under this release's rule. No startup cell met the HOLD condition; confirmation warm window shown was +4.09%, but only 7/10 trials were worse (the rule requires at least 8/10 as well as over 3%).

**`.156` decision: NEEDS_RULING, ruled PASS under pre-registered R2 criteria.** The [.156 one-boot rule](gate-rules.md#the-156-one-boot-rule) sent the initial ASCII/Direct2D throughput and write cells to the gate owner. The reversed confirmation was ruling evidence, not the startup-HOLD path. Neither hard cell repeated, and both confirmation ratios exceeded R2's 0.98 floor. Their worse counts were 9/10 initially and 1/10 in confirmation, relative to each boot's control median, not matched pairs; the confirmation's same-repetition throughput comparison was 2/10 slower. The low tail followed slot s1, consistent with slot/order sensitivity but not proof of cause. Frozen two-boot v3 would still return FAIL_HARD from boot 1; that result is retained, not relabeled PASS. The published notes contain the full ruling (`ruling156-gatec.json`, `1534FA85`). No throughput improvement over `.155` is claimed.

**`.156` checks and limits:** the qualifying functional rerun passed the 14 retained tab checks and all command-search states; maximum screenshot difference was 1.04%, with no size mismatch. Both foreground focus guards passed, with no caught UI Automation errors in either performance boot. Background-focus cases remain failing on both builds; this is not an all-focus-behavior pass. The original functional attempt failed on two harness defects and remains non-qualifying evidence. A guest `ctfmon.exe` error dialog obscured unrelated central Settings content on both builds; the checked controls were visible, not a clean full-page inspection. AppHost startup functions lost PGO training counts (hot code 106,677 to 91,540 bytes; 97.5% instruction coverage), disclosed in the release notes. ARM64 is built and checked statically, not run on hardware. No real-GPU or typing-latency measurement, and no clean-machine self-contained test.

**`.156` vs pinned Ghostty (initial gate boot only, as in the release notes):** all seven Automatic workloads had 1.69-3.55x the checksum-pinned Ghostty Windows build's throughput and lower process-tree CPU per MiB. This is not the downloadable v1.4.0-win.1 build. Ghostty still used less settled one-tab private commit (20.95 vs 29.97 MiB) and answered the final DA1 sooner in every workload. DA1 is a device-query endpoint, not hardware input or display latency. The performance backlog in [#13](https://github.com/crutkas/WinUI3_Terminal/issues/13) and tab right/middle-click [#18](https://github.com/crutkas/WinUI3_Terminal/issues/18) remain open.

**Previous release:** [WinUI 3 Terminal `.155`, x64 (PGO) and ARM64, MSIX, portable ZIP and self-contained portable ZIP](https://github.com/crutkas/WinUI3_Terminal/releases/tag/v0.0.4.155-preview) ([`8c0c28cb`](https://github.com/crutkas/WinUI3_Terminal/commit/8c0c28cb13d9835604ccd4262e5c87b9fc2612e0), on the release line `release/0.0.4.155` taken from `.154`). It adds two correctness fixes and accepts their small measured speed cost: the Unicode narrow-read fix (in a UTF-8 console, an ANSI-API read whose buffer ends partway through an emoji no longer leaves the emoji's second half behind as a stray character for the next read) and opacity ([#6](https://github.com/crutkas/WinUI3_Terminal/issues/6)) with the premultiplied colour fix that goes with it (below 100% profile opacity the terminal body now shows the profile background at that opacity; `.154` drew an empty background there). Tab right/middle-click ([#18](https://github.com/crutkas/WinUI3_Terminal/issues/18)) is still not included. This is a correctness release, not a speedup; styled text is slightly slower than in `.154`.
**`.155` vs `.154` (x64 VM gate, two boots with the second reversed; rule v3 was waived for these two known costs and replaced by limits fixed before the boots: pooled throughput and write phase no worse than −4% for `sgr` and −3% for every other cell, with CPU, startup and memory as in v3; decision NEEDS_RULING, ruled PASS: the boot-2 two-window focus case stopped on a test-harness UI Automation error before taking any reading, and the same build passed that case in boot 1):** pooled over both boots, `sgr` Direct2D −2.21% (20 of 20 trials slower; write phase −2.22%), `sgr` Automatic −2.15% (20 of 20 trials slower; write phase −2.19%), `scroll_region` Automatic −1.01% (20 of 20 trials slower; write phase −1.03%), `url` Automatic −0.68% (14 of 20 trials slower; write phase −0.87%); every other cell was between −0.31% and +0.50%. Across the seven Automatic workloads, throughput moved −0.48% (geometric mean) and CPU per MiB +0.29%; per cell, CPU per MiB ranged from −1.33% (`cursor` Automatic) to +1.66% (`scroll_region` Automatic). The final DA1 wait, reported only, moved between −3.20% (`cursor` Automatic) and +2.88% (`sgr` Direct2D). Without the waiver, rule v3 would have failed this build on `sgr` Automatic throughput and write phase (both boots), `sgr` Direct2D throughput and write phase (both boots). Settled one-tab private commit was 30.11/29.99 vs 29.98/29.99 MiB. Startup private commit was 36.8/36.9 vs 36.9/36.9 MB and working set 95.2/96.5 vs 95.1/95.3 MB. Cold first captured output was 377.7/365.8 vs 375.4/363.2 ms. The body colour was exactly (88,0,16,128) at 50% and (141,0,26,204) at 80% opacity with both renderers, including after a live 50→80% change, and unchanged at 100%. The Unicode fix's unit test passes (29 of 29 input-buffer tests), and in a real console `.155` got 0 of 36 such reads wrong (`.154`: 14 of 36). Functional checks passed 14 of 14; the largest screenshot difference from `.138` was 1.04% of pixels (any colour channel off by more than 24). ARM64 was built from the same commit and checked statically; it was not tested or benchmarked on ARM64 hardware.
**`.155` vs pinned Ghostty (the same two gate boots, each compared within its own boot):** on all seven Automatic workloads, `.155` had 1.69–3.81× the checksum-pinned Ghostty build's median throughput (not the downloadable v1.4.0-win.1 binaries; 1.70–3.84× in the write phase alone) and 30–64% lower process-tree CPU per MiB. Ghostty used less settled one-tab private commit (20.90/20.15 vs 30.11/29.99 MiB) and answered the final DA1 sooner in every workload (1.55–4.02 vs 5.83–16.47 ms). Not hardware input or display latency, and not ARM64 evidence.
**Previous release:** [WinUI 3 Terminal `.154`, x64 (PGO) and ARM64, MSIX, portable ZIP and a new self-contained portable ZIP](https://github.com/crutkas/WinUI3_Terminal/releases/tag/v0.0.4.154-preview) ([`962e00b8`](https://github.com/crutkas/WinUI3_Terminal/commit/962e00b8756fd9f133fbd78450d87af87d551b6a), on the release line `release/0.0.4.154` taken from `.138`). It adds fixes for [#4](https://github.com/crutkas/WinUI3_Terminal/issues/4), [#5](https://github.com/crutkas/WinUI3_Terminal/issues/5) and [#16](https://github.com/crutkas/WinUI3_Terminal/issues/16), the System composition engine, opt-in tmux-style prefix keys, a vertical-only scrollbar template and a self-contained portable (untested on a clean machine). Opacity ([#6](https://github.com/crutkas/WinUI3_Terminal/issues/6)), the premultiply fix, the Unicode narrow-read fix and tab right/middle-click ([#18](https://github.com/crutkas/WinUI3_Terminal/issues/18)) are not included. This is a correctness and feature release, not a speedup.
**`.154` vs `.138` (x64 VM gate, two boots with the second reversed, rule v3 fixed in advance; decision PASS, flags []):** pooled over both boots, the seven Automatic workloads moved +0.39% throughput (geometric mean) and −0.38% CPU per MiB. Every cell was within ±1.7% on throughput. Closest to the limits, neither flagged: `ascii` with Direct2D −1.65% (17 of 20 trials slower, under the 2% limit), and `url` CPU per MiB +3.40% (11 of 20). Settled one-tab private commit was 30.00/29.96 vs 30.16/30.08 MiB (Ghostty 20.93/20.90). Startup private commit was 37.0/36.9 vs 37.7/37.0 MB and working set 93.9/93.9 vs 94.2/95.3 MB. Cold first captured output was 367.4/360.1 vs 368.7/374.2 ms. Boot 2's decision was re-scored after its launch time was first passed without a UTC offset (INVALID, not a measurement result). The same frozen scorer was re-run with the broker-logged launch time, and the earlier result is kept. Functional checks were reused from `.153` (14 of 14), since the only source difference is colour math that is identical at alpha 0 and 255. ARM64 was not tested or benchmarked on ARM64 hardware. The `.138` vs Ghostty throughput comparison below was not re-run for `.154`.
**Rejected `.153` candidate (never published):** the same scope plus the color premultiply fix failed one cell on its first x64 gate boot. `sgr` with Direct2D forced was 88.95 vs 91.95 MiB/s (−3.27%, 8 of 10 trials slower), with the write phase −3.37% and CPU per MiB +2.55%. Every Automatic cell was within ±1.4%, and memory was flat (29.99 vs 30.13 MiB). Removing the premultiply change in `.154` brought that cell to −0.20%. The change did two things. The new formula became a separate cold function, because it had no `.135` profile data. The math inlined into `PaintBufferLine` also grew it from 976 to 979 bytes, which moved eight hot output functions (`ActionPrintString`, `_WriteToBuffer`, `ReplaceText` and five others) 16 bytes later, onto a different 64-byte alignment. The opacity diagnostic build below has the same growth and move but no cold function, and it also lost about 2% on styled text. So the cold function isn't needed to explain the failure; the moved code is the likely cause. Candidates `.142`–`.152` were also not released ([#13](https://github.com/crutkas/WinUI3_Terminal/issues/13)).

**Diagnostic builds on `.154` (December 5–6, not for release; x64 VM, each fix alone vs `.154`, two boots with the second reversed, rule v3):**
- **Unicode read fix** (`3e0bbc9d1`). Its unit test `InputBufferTests::ConsumeUtf8SurrogatePairAcrossReads` had never run in the real test harness until now. On `.154` it fails: after a 2-byte read of an emoji, the low surrogate stays in the input. With the fix it passes, along with all 29 `InputBufferTests`. In a real console read, `.154` got 14 of 36 reads wrong and the fixed build 0 of 36. The gate hard-failed `ascii` on boot 1 only (−3.19%), during a two-minute window when every terminal on the VM slowed, Ghostty included. Boot 2 was −0.20%, and the pooled result was −1.71%. Styled text was about 0.8% slower, with no mechanism found. Memory was flat (29.93/30.00 vs 30.01/30.00 MiB). It shipped in `.155`.
- **Opacity fix** ([#6](https://github.com/crutkas/WinUI3_Terminal/issues/6)). The background is exactly the expected premultiplied colour at 50% and 80% with both renderers, including after a live settings change, and is pixel-identical to `.154` at 100%. At 100%, styled text was about 2% slower: `sgr` −2.12% Automatic (20 of 20 trials slower) and −1.91% Direct2D (19 of 20). `seq` and `scroll_region` were about 1% slower. Across the seven Automatic workloads, throughput moved −0.60% (geometric mean) and CPU per MiB −0.36%. Memory was flat (29.97 vs 29.98/29.99 MiB). One more boot at 80% opacity isn't like-for-like, because `.154` draws an empty background there. `sgr` was still slower (−2.33% Automatic, −1.19% Direct2D, 10 of 10 trials each), the other workloads were between −0.25% and +1.46%, and memory was flat (29.96 vs 29.98 MiB). The fixed build's own `sgr` speed was the same at 80% as at 100%, so the cost comes from the moved code, not from drawing transparency. It shipped as built in `.155`, accepting that cost.

**Earlier release:** [WinUI 3 Terminal `.138`, x64 (PGO) and ARM64, MSIX and portable ZIP](https://github.com/crutkas/WinUI3_Terminal/releases/tag/v0.0.4.138-preview): `.135` plus one console-host fix, so that a DA1 query no longer makes the in-process console host re-parse its output log ([`8e847c32`](https://github.com/crutkas/WinUI3_Terminal/commit/8e847c3233d72dee80ed4c164d0d37885d062a69), on the release line `release/0.0.4.138` taken from `.135`). `main`'s unreleased visual fixes are not in `.138`. The same DA1 fix is also on `main` ([`5b618795`](https://github.com/crutkas/WinUI3_Terminal/commit/5b61879570c2a6dad7c2508c718ba14333d63fc0)).
**`.138` vs `.135` (x64 VM gate run, interleaved, rules fixed in advance; [evidence](rc138-gate/summary.md)):** throughput measured to the final DA1 reply rose +3.75% (geometric mean of the seven workloads; url +13.58%, the others +0.54% to +3.06%), and CPU per MiB through DA1 + 5 s fell 0.25%. The write phase alone, excluding the final DA1 wait, was −0.20%: seq, cursor and unicode writes were slightly slower (−1.02%, −0.31%, −0.89%) in 8–9 of 10 trials, under the 2% rule; the cause isn't established. The final DA1 wait fell 73–88% (seq 77.09 → 14.47 ms) but stays above the pinned Ghostty build's 1.25–3.73 ms. Most of the gain is a cheaper benchmark endpoint, because every workload ends with a DA1 query; this is not faster writing. Startup and memory were flat (30.18 vs 30.20 MiB). ARM64 performance, real GPUs and typing latency were not measured.
**Released `.138` vs pinned Ghostty (x64 VM, two gate runs, each compared within its own run; evidence: [`.138` run](rc138-gate/summary.md), [`.139` run](rc139-gate/summary.md)):** in both runs, `.138` had higher median writer-reported throughput than the checksum-pinned Ghostty build (not the downloadable v1.4.0-win.1 binaries) on all seven Automatic workloads, even with the final DA1 wait excluded: 1.66–3.88× and 1.67–3.50× in the write phase. Process-tree CPU per MiB through DA1 + 5 s was 31–65% and 29–63% lower. Ghostty used less settled one-tab private commit (20.12 vs 30.18 MiB and 20.88 vs 30.07 MiB) and answered the final DA1 sooner in every workload. Both runs used the same `.138` ZIP, Ghostty layout, writer and settings, with 10 trials per build per workload and equal payload bytes. Not hardware input or display latency, and not ARM64 evidence.
**Rejected `.139` candidate (not released; `.138` remains the latest release):** in an x64 VM gate run vs `.138` ([evidence](rc139-gate/summary.md)), seven cells failed the pre-set rules: sgr CPU per MiB +4.06% (Automatic) and +2.65% (Direct2D); unicode throughput −2.55% and write phase −2.63% (10 of 10 worse); scroll_region final DA1 wait +8.60%; cold window shown +3.42% and cold first captured output marker +4.85%. Geometric mean throughput −0.77%, CPU per MiB +0.26%; memory within the limit. Only `OpenConsoleInproc.dll` differed in executable code on the measured WT path (four console-host commits plus a retrained profile and layout). This run cannot separate code changes, profile/layout changes, or measurement variation, and no cause is claimed. The REP divergence those commits fix remains in `.138`: after a non-SGR CSI with colon subparameters, a following REP can give console-API readers different cells than the terminal shows.
**Gate calibration (x64 VM, two control boots; [evidence](gate-calibration/summary.md)):** two identical `.138` builds tripped the regression rule used for `.136`–`.139`: warm first captured output marker +4.57%, and in the reverse direction url CPU per MiB +8.11% and sgr Direct2D final DA1 wait +5.79%. Throughput, write phase and memory stayed within ±0.82%, ±0.84% and 0.01 MiB. This is one control boot, not a population noise bound. A `.138` build with only `OpenConsoleInproc.dll` retrained the `.139` way reproduced none of `.139`'s seven failing cells but failed scroll_region CPU per MiB (+4.32%): mixed, with no share of `.139`'s unicode loss attributed to layout. A revised rule (v2) applies from the next candidate: throughput, write-phase or memory breaches still fail at once, while CPU, startup or DA1-wait flags alone get exactly one reversed-order confirmation boot. Under v2, `.137` and `.139` would still fail on throughput and write phase; `.136` would have needed a confirmation boot that was never run, so it stays rejected and is not requalified.
**Rejected `.140` candidate (not released; `.138` remains the latest release), the first judged by rule v2:** in x64 VM gate runs vs `.138` ([evidence](rc140-gate/summary.md)), the first boot flagged only the scroll_region final DA1 wait (+2.68%, 8 of 10 trials worse). The reversed-order confirmation boot flagged it again (+4.53%, 8/10; combined ratio 1.0360 vs the 1.02 limit), so it failed, and also flagged the cold first captured output marker (+3.43%, 8/10). Throughput, write phase and memory passed on both boots (throughput geometric mean +0.69% and +0.48%). `OpenConsoleInproc.dll`'s hot code section matched `.138`'s, and the scroll_region write phase passed, so the flagged time falls after the last write; no cause is claimed. `.140` was `main`'s code (the DA1 fix plus the B-06 opacity, premultiply and scrollbar changes) with only `Microsoft.Terminal.Control.dll` retrained, so those visual fixes remain unreleased. The release visual gate was not run.

**VOID `.141` first x64 attempt (overnight Dec 1-2; `.138` remains the release):** `.141` isolates the repeat-character correctness fix, and its focused integration regression passed. The first attempt was void because the host hibernated: 38 of 250 measured slots were recorded, none scored. After wake, the VM was confirmed Off and the run was past its deadline. No throughput, CPU, latency, or memory verdict was issued, and there was no publication.
**`.141` first x64 boot (Dec 2; unreleased, `.138` remains the release):** `.141` is the repeat-character correctness fix; its focused integration regression passed. The sealed run record (304 files plus 10 supplement entries) was reconciled. All 250/250 trials completed and the write-only check passed. Across seven Automatic workloads, reply-synced throughput was +0.13% and process-tree CPU per MiB through DA1 + 5 s was −0.77% vs `.138`. Settled one-tab private commit was 30.13 MiB (`.141`), 30.10 MiB (`.138`), and 20.91 MiB (pinned Ghostty). Three CPU cells flagged: SGR Automatic +3.74%, SGR Direct2D +4.09%, and ASCII Direct2D +5.11%; cursor/Automatic complete-DA1 wait was +3.04% (13.69 vs 13.28 ms). Rule v2 outcome: `HOLD_REQUIRES_CONFIRMATION`—not a pass, rejection, or shipped improvement.

**Process-tree private-commit diagnostic (`.138` vs pinned Ghostty, four completed x64 boots: rc138, rc139, rc140 first and reversed):** median per-trial growth from before output to DA1 + 5 s was 25.51-25.66 MiB for WT styled output vs 17.63-18.19 MiB for Ghostty (+7.32-8.04 MiB within each boot). For plain ASCII, WT growth was 5.56-6.11 MiB lower, although WT finished at a higher private-commit level. Across the same boots, all 280 WT and 280 Ghostty writer receipts contained complete DA1 replies: 39 ASCII bytes and 9 bytes, respectively. The frozen writer (67CDCB5B) reads one console input record at a time until the complete reply; these wait measurements are to the complete response, not its first byte. This does not invalidate the measured wait or isolate reader cost. Retained-history limits differ (WT 9,001 lines; Ghostty 10,000,000 bytes), so this is not a leak diagnosis or a memory-savings estimate.
**Earlier release:** [WinUI 3 Terminal `.135`, x64 (PGO) and ARM64, MSIX and portable ZIP](https://github.com/crutkas/WinUI3_Terminal/releases/tag/v0.0.4.135-preview): `.135` adds profile-guided optimization on x64, including `OpenConsoleInproc.dll` ([`05307452`](https://github.com/crutkas/WinUI3_Terminal/commit/053074527c577d938ba0b42c7daa43e8b88d2517)).
**Unreleased on `main` (visual correctness, not a speedup):** with profile opacity below 100%, the terminal body now shows the profile background at that opacity instead of being fully see-through (B-06, [`7daa69ce`](https://github.com/crutkas/WinUI3_Terminal/commit/7daa69ce7212da1e28941c957edc247725d63bda)), plus a fix for a color-premultiply bug that it exposed ([`256da619`](https://github.com/crutkas/WinUI3_Terminal/commit/256da61900047b340233026de31050fbcacc8b73)). In a VM diagnostic capture, `#B00020` at 50% gave a body of exactly (88,0,16,128) premultiplied RGBA, including with Direct2D forced, and (141,0,26,204) after a live change to 80%; 100% is unchanged. `.135` still shows an empty body at partial opacity. Not fixed: acrylic profiles get the tint only, with no blur, and the padding ring stays opaque while the window is inactive. Custom and retro shader input is unchanged. Partial-alpha colors can differ by 1 because the premultiply now rounds. Not in a release yet; no performance claim.
**Rejected `.137` candidate (not released; `.135` remains the latest release):** in an x64 VM gate run vs `.135` ([evidence](rc137-gate/summary.md)), unicode throughput was 130.93 vs 135.59 MiB/s (−3.44%) and scroll_region 97.63 vs 100.91 MiB/s (−3.24%), each with 10 of 10 `.137` trials below the `.135` median. The cells that rejected `.136` passed: cursor CPU per MiB +2.46% (7 of 10 worse) and cold window show 208.8 vs 208.9 ms (5 of 10). Settled one-tab private commit was 29.96 vs 30.16 MiB (Ghostty 20.94). `.137` added a retrained PGO profile and a placement-robust SGR parser loop to the `.136` source. Cause unknown. The release visual gate was not run because the performance gate failed, and there is no retry. An earlier attempt was void (the host slept before any measurement).
**`.135` vs pinned Ghostty in the `.137` run, split at the final DA1 wait ([evidence](rc137-gate/summary.md)):** excluding the final DA1 wait, `.135` had 1.66–3.47× the median writer-reported throughput of the pinned Ghostty build (not the downloadable v1.4.0-win.1 binaries) on all seven Automatic workloads. The elapsed time from the last write to the final DA1 reply was 17.59–76.65 ms for `.135` and 1.26–3.37 ms for Ghostty. With the wait included, the published 1.61–3.34× throughput, CPU and memory figures stand. This decomposes an existing result; it is not a new run, a speedup, a causal claim or a display-latency claim.
**Rejected `.136` candidate (not released; `.135` remains the latest release):** in an x64 VM gate run vs `.135` ([evidence](rc136-gate/summary.md)), cursor CPU per MiB rose 7.86% (10 of 10 trials above the `.135` median) and the cold window show took 227.3 vs 219.5 ms (+3.54%, 8 of 10 trials worse). Automatic throughput geometric mean −0.01%, memory −0.06 MiB; SGR passed on both graphics APIs. Cause unknown. The release visual gate (B-06 on the candidate binary) was not run because the performance gate failed, and there is no retry.
**D-01 static 150% DPI (VM diagnostic on `b785fd00` vs `.135`, not a release gate):** all 6 inactive-window captures at static 150% scaling had the same dimensions on both builds, no blended marker-edge pixels, and padding of 24/18/18 px (16/12/12 px at 100%). At 50% profile opacity in the same run, the `b785fd00` body was premultiplied RGBA (88,0,16,128); `.135`'s was (0,0,0,0). Not a speedup, not a mixed-DPI or live DPI-change test, not a `.137` result, and it does not reverse `.136`'s rejection.
**Released `.135` vs Ghostty (same run, x64 software-rendered VM):** 1.62–3.39× the median writer-to-DA1 throughput and 23.8–62.7% lower process-tree CPU per MiB than the checksum-pinned Ghostty port (not the downloadable v1.4.0-win.1 binaries), across all seven Automatic workloads (10 trials each, the same writer-reported payload bytes per workload across all three builds). Settled one-tab private commit favored Ghostty: 20.94 vs 30.11 MiB. Not hardware or display latency, and not ARM64 evidence.
**Memory after styled output (`.135` vs Ghostty, two archived x64 gate runs):** process-tree private commit about 5 s after the SGR workload was 55.58 vs 37.98 MiB and 55.71 vs 38.18 MiB (10 trials per build per run), the largest gap of the seven workloads both times. Both were sent the same writer-reported output bytes, but not necessarily with the same retained history: WT used its default 9,001-line scrollback and the Ghostty fixture set `scrollback-limit=10000000` bytes. Not peak memory, not a leak diagnosis, not a `.137` result and not a release criterion.
**`.135` vs `.134` (x64 VM gate run, interleaved ABBA, ship rule fixed in advance):** across the seven workloads, geometric mean +14.18% throughput and −12.57% CPU per MiB. seq +21.34% / −15.77%, ascii +21.17% / −15.58%, scroll_region +20.70% / −13.27%, cursor +19.76% / −14.83%, sgr +10.83% / −8.64%, unicode +7.83% / −10.03%, url −0.39% / −9.52% (throughput / CPU per MiB). Forced Direct2D: sgr +9.65% / −7.16%, ascii +21.55% / −9.45%. Startup: cold first output 325.5 vs 339.8 ms, cold shown 208.5 vs 210.9 ms, warm shown and warm first output each 1.3 ms faster. First output is the median to the first *captured* frame with output; output was already in the first capture in 4/10 cold and 10/10 warm `.135` trials (5/10 and 9/10 for `.134`), so these are not exact visible-startup times and neither prove a speedup nor rule out a display-latency regression. Settled one-tab private commit 30.07 vs 30.11 MiB. 250 trials, 0 failures, one GPU-less Hyper-V VM; throughput is write to DA1 reply. PGO is x64 only. The benchmark payloads were not in training, but training exercised the same parser, SGR and scroll paths. In the VM, Automatic graphics selects Direct3D on WARP, which is what was trained; the Direct2D backend (software-adapter fallback) was not trained. The Settings UI was trained only on its Startup and Interaction pages. Not measured: real GPU hardware, ARM64 (non-PGO) performance and startup, or hardware input-to-display typing latency (a posted-character VM diagnostic follows). Plain LTCG on x64: `Microsoft.Terminal.UI.dll`, `Microsoft.Terminal.UI.Markdown.dll`, `TerminalThemeHelpers.dll`, `elevate-shim.exe`, `wtd.exe`, `OpenConsoleProxy.dll`, `WindowsTerminalShellExt.dll`.
**Typing latency, `.135` vs `.134` (x64 VM diagnostic, ABBA ×5, not a counted comparison):** 55.75 vs 55.75 ms (median of 10 per-trial medians, 40 characters per trial; 5 of 10 `.135` trials above the `.134` median, Δ +0.01%); pooled p95 63.4 vs 63.1 ms; all 800 posted characters captured. Neither the gain nor the regression threshold was met. Measured from a posted WM_CHAR to the first window-capture frame showing a raw-echo test app's output, with the terminal in the foreground in a GPU-less (WARP) VM. It is not hardware input-to-display latency (no hardware input path or TSF), was not measured for Ghostty, and has no frame-interval estimate, so no sub-frame precision is claimed.
**[`.134`](https://github.com/crutkas/WinUI3_Terminal/releases/tag/v0.0.4.134-preview) vs `.133` (x64 diagnostic VM ABBA, not a counted comparison):** SGR +4.61% throughput and −2.67% CPU per MiB; the cause of the `.133` SGR loss was code placement (an unchanged parser loop spanning one more cache line), not a source change. Other workloads: seq +4.60% / −4.09%, url +4.29% / −8.77%, cursor +1.58% / +0.29%, ascii +1.40% / +0.32%, unicode −0.68% / −2.84% (throughput / CPU per MiB). Disclosed: scroll_region −1.92% throughput (10 of 10 trials below the `.133` median) and +2.86% CPU per MiB (7 of 10 worse), below the fixed regression rule. Settled one-tab private commit 30.13 vs 30.14 MiB. 210 trials, 0 failures, one GPU-less Hyper-V VM; throughput is write to DA1 reply. ARM64 performance and startup were not measured.
**Historical `.133` result:** the official `.133` comparison (fifth attempt) **qualified against Ghostty** (faster in 7/7 workloads, lower CPU per MiB in 7/7) and was **inconclusive overall versus `.117`** (SGR −7.5%): [scorer report](rc133-a5/summary.md). Separately labelled: a [historical stock Terminal estimate](rc133-a5/stock-throughput-estimate.md) (1.18-based stock, Ghostty-anchored, not a measured run). The earlier attempts below are kept as history.
**Startup and memory (measured on `.133`, Nov 30):** [startup and 1/2/3-tab memory vs stock Terminal 1.25 and Ghostty](rc133-a5/startup-and-tab-memory.md). Ghostty showed its window fastest; `.133` beat stock on warm window show, new tab and split, and showed the cold window 19 ms sooner than stock. Its first-output figures are the first *captured* output marker, an upper bound (the marker was already in the first capture in 123 of 144 launches), so they do not show which build displayed output first. `.133` used the most private memory at one tab and added the least per tab.
**Where the extra memory goes (`.133`, GPU-less VM):** [memory attribution vs stock](rc133-a5/memory-attribution.md). `.133` used 11.20 MiB more private commit than stock at one tab and 7.45 MiB more at three; software rendering (WARP) was the largest live-heap difference, and Terminal's own modules were about the same as stock.
**XBF follow-up (`.133` heap exports, one and three tabs):** about 1.68 MiB of live requested heap bytes sits in two WinUI framework XBF pairs: theme resources (631.8 KiB ×2) and built-in styles (225.9 KiB ×2). In each pair, one buffer is the MRT `ResourceCandidate`; the other is the copy WinUI's `MRTResource` keeps from `GetValueAsBytes`, so about 0.84 MiB is the extra copy. These are requested heap bytes, not measured private-commit savings. They are not an attribution of the whole `.133`–stock delta, and they do not prove that no other app layout could defer any of it. Packaging is unchanged.
Both packages are built from the same commit. The first comparison of the released
`.133` MSIX against Ghostty and Terminal `.117` produced **no score**. The host
collector rejected a sample and did not retain the rejected values, so the exact
condition is unknown. Independently, the host observations used to authorize the
run were taken before the measurement window opened. Neither throughput nor CPU
can be scored against either build. Memory was not measured or gated.

The second `.133` comparison launched inside the authorized window but also produced
**no score**. The host collector rejected a sample without saving its values, so we
can't tell which check failed. Neither attempt produced a valid throughput or CPU
comparison. Memory was not measured.

The third `.133` comparison also produced **no score**. In the retained host sample, the
selected processes accumulated 31.25 ms more CPU time than the system reported as busy over
the same sampling interval. The collector rejected that interval. This identifies the failed
check, not why the counters differed or what happened in the first two attempts. No `.133`
throughput or CPU comparison is reported; memory was not measured.

**Unofficial `.133` results (flagged, not gate-accepted).** The three voided attempts still
completed every guest trial: 630 in total, all of which passed their content and DA1 checks.
The pooled medians below are guest diagnostic results, not an accepted score. All three attempts
are void because host CPU accounting failed: in the third, the selected processes exceeded
system busy by 31.25 ms; the first two failures are unattributed. Throughput is measured from
write to DA1 reply, not final paint. Ghostty CPU includes its ConPTY. One GPU-less Hyper-V VM
with WARP. Memory was not measured. Thirty trials per build per workload (ten in each attempt).

| Workload | `.133` MiB/s | Ghostty MiB/s | `.117` MiB/s | `.133` vs Ghostty | CPU/MiB vs Ghostty | `.133` vs `.117` |
| --- | --- | --- | --- | --- | --- | --- |
| ascii | 232.3 | 88.6 | 236.6 | +162% | -50% | -1.8% |
| seq | 39.7 | 26.4 | 40.3 | +50% | -28% | -1.4% |
| sgr | 80.0 | 45.6 | 84.6 | +75% | -54% | -5.4% |
| unicode | 117.6 | 45.5 | 113.7 | +159% | -59% | +3.5% |
| cursor | 47.8 | 36.2 | 49.9 | +32% | -14% | -4.2% |
| scroll_region | 82.0 | 28.7 | 81.5 | +185% | -55% | +0.6% |
| url | 248.3 | 108.2 | 249.4 | +129% | -34% | -0.4% |

`.133` was faster than Ghostty in every workload in all three attempts (21 of 21). Against `.117`
output throughput and CPU per MiB were flat, within 5.4% and 2.5%; the `.133` changes target
startup, input and memory rather than output throughput.

The fourth `.133` comparison did not start. All 80 prelaunch checks exceeded the 1.5-busy-core host limit (60-second means: 5.18–6.52 cores). No guest trials ran, so this attempt adds no throughput, CPU or memory result.

**Official `.133` comparison (fifth attempt): inconclusive.** Against the pinned Ghostty Windows port, `.133` had
higher median throughput in 7/7 workloads (+41.1% to +202.6%) and lower CPU per MiB in 7/7 (19.7% to 58.3% lower).
Against `.117`, `.133` had higher throughput in 3/7 workloads and lower CPU per MiB in 3/7. SGR throughput was 76.65
vs 82.86 MiB/s (-7.49%) and its CPU was 26.97 vs 25.75 ms/MiB (+4.74%). The scorer's 5% stability checks and the
`.117` tolerance bounds prevent a release pass. The Ghostty-only subscore is qualified, with no errors or failures.
Of the `.117` bound misses, cursor throughput (by 0.0005 MiB/s) and url CPU (by floating-point rounding) are not
meaningful on their own; SGR misses both bounds by visible margins and is the first thing to fix. The host-load meter logged 22 warnings (18 VM CPU consistency, 4 row
load); they are disclosed, not grounds for discarding the run: see the [host warnings](rc133-a5/host-warnings.json).
All 210 trials passed the content and DA1 checks, and all 140 Terminal trials passed the Terminal-only checks. Memory
was not measured or gated. Medians of 10 trials per build and workload; throughput is write to DA1 reply, not paint;
Ghostty CPU includes its ConPTY; one GPU-less Hyper-V VM with WARP. Full scorer output: [summary](rc133-a5/summary.md).
The three earlier attempts above remain unofficial.

| Workload | `.133` MiB/s | Ghostty MiB/s | `.117` MiB/s | `.133` CPU ms/MiB | Ghostty CPU ms/MiB | `.117` CPU ms/MiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| seq | 38.63 | 24.47 | 38.57 | 42.36 | 63.05 | 43.03 |
| cursor | 46.23 | 32.76 | 47.42 | 42.85 | 53.34 | 43.03 |
| ascii | 211.40 | 74.83 | 214.73 | 9.95 | 21.88 | 9.89 |
| sgr | 76.65 | 40.32 | 82.86 | 26.97 | 64.68 | 25.75 |
| unicode | 103.47 | 43.61 | 101.97 | 24.11 | 55.97 | 23.99 |
| scroll_region | 80.39 | 26.57 | 79.39 | 22.09 | 50.23 | 22.34 |
| url | 193.42 | 94.69 | 202.39 | 12.94 | 19.04 | 11.23 |

The `.117` results below are from a separate, completed run.

**Last counted Ghostty comparison:** [`.117`](https://github.com/crutkas/WinUI3_Terminal/releases/tag/v0.0.4.117-inproc-preview)
had higher throughput and lower CPU per MiB than the frozen Windows Ghostty build in
all seven workloads. For example, ASCII output reached 239.9 vs 79.4 MiB/s with
56.3% less CPU per MiB. All 210 trials were valid (10 per workload and build).
This measured writes acknowledged by the terminal, not frame latency. It did not
compare against the downloadable Ghostty release or establish a memory win.
For this exact `.117` benchmark both `WT_INPROC_CONPTY=1` and `WT_INPROC_DIRECT_WRITE=1`
were set. The win is not attributable to switching XAML frameworks alone.

| Change | What improved | What was actually compared |
| --- | --- | --- |
| [Batched scrolling, cheaper parsing and shorter rendering locks](https://github.com/crutkas/WinUI3_Terminal/releases/tag/v0.0.4.117-inproc-preview) | Terminal combined full-screen scroll updates, kept parser parameters inline and moved text shaping outside the console lock. With the changes together, throughput rose 22.4% to 44.2% and CPU per MiB fell 16.4% to 51.8%. | `.117` vs `.106`, ten trials per build in each of seven workloads in the same VM. Both used in-process ConPTY and direct write. The run did not isolate individual changes. |
| [Startup prewarming](https://github.com/crutkas/WinUI3_Terminal/releases/tag/v0.0.4.126-inproc-preview) | Cold window shown: 360 to 319 ms; first output: 490 to 440 ms. | `.125` candidate vs a same-source `.126` test build in a GPU-less VM, not the released `.126` MSIX. |
| [Earlier portable launch handoff](https://github.com/crutkas/WinUI3_Terminal/releases/tag/v0.0.4.130-portable-preview) | Second window shown: 132 to 121 ms; split pane: 144 to 130 ms. | `.129` vs `.130` portable. Cold startup did not improve; two-window private memory stayed at 37.1 MiB. |
| [Compact input buffer](https://github.com/crutkas/WinUI3_Terminal/releases/tag/v0.0.4.131-inproc-preview) | Queuing a paste of 1 Mi characters used 12.5 MiB of extra private memory, down from 108.7 MiB. Writing 1 Mi key events fell from 129 to 84 ms. | `.128` vs `.131` input-buffer comparison. Output throughput and CPU per MiB did not change significantly. |

These changes ship in `.133`; the table reports the earlier builds on which
they were measured, not additional `.133` results.

The earlier output comparisons below ran in a nested Hyper-V VM with WARP (no GPU). Throughput is measured
from the start of a `vtwriter` write to a synchronised DA1 reply, not to the final pixel.
CPU per MiB is `GetProcessTimes` with a fixed 5 s tail. The original six-mode figures are medians of six
interleaved repetitions. Results are descriptive; none is a product qualification.

## What we learned from the Ghostty port

**Handle printable text in runs.** [Ghostty's parser](https://github.com/shenchauhan/Ghostty-Windows/blob/c33dfc15b206b4b41771940fe84cd5785415f1fb/src/terminal/stream.zig#L830-L846) can decode a run of UTF-8 before handling the next control character.
[Terminal already scans for actionable controls and dispatches a printable span](https://github.com/crutkas/WinUI3_Terminal/blob/286f49f89f779073ffcee1ced9e08e4dc142147f/src/terminal/parser/stateMachine.cpp#L2176-L2190). The direct-write change removes a second parse; it does not introduce span parsing.

**Distinguish drawing from presenting.** [Ghostty's D3D11 renderer](https://github.com/shenchauhan/Ghostty-Windows/blob/c33dfc15b206b4b41771940fe84cd5785415f1fb/src/renderer/d3d11/Damage.zig#L1-L20) redraws the frame but uses row changes to tell the compositor which regions changed.
[Terminal's Atlas renderer](https://github.com/crutkas/WinUI3_Terminal/blob/286f49f89f779073ffcee1ced9e08e4dc142147f/src/renderer/atlas/AtlasEngine.r.cpp#L508-L542) passes dirty and scroll rectangles to `Present1`; it does not use Ghostty's row-hash algorithm.
The output benchmark times the terminal's reply, not the displayed frame. It cannot tell us which renderer paints sooner.

## Standing caveats

- **condrv is private.** In-process ConPTY (on by default in in-process builds; `WT_INPROC_CONPTY=0` opts out) talks to the console
  driver through an undocumented interface. This is a feasibility prototype for
  [microsoft/terminal#14000](https://github.com/microsoft/terminal/issues/14000), not a
  shippable design built on public APIs.
- Direct write is on by default on top of in-process ConPTY; `WT_INPROC_DIRECT_WRITE=0` opts out per launched process.
- Numbers from one package version do not transfer to another. Remeasure after any change.
- Comparator CPU counts the terminal plus OpenConsole. In-process ON arms run without
  OpenConsole, so they count the terminal only.
- The stock comparator is the retained 1.18-based Windows Terminal cohort, not the latest
  stock release.

## Product improvements

### 1. In-process ConPTY with direct write (0.0.4.92)

- In-process ConPTY hosts the console server inside the Terminal process.
- Direct write sends `WriteConsole` VT text straight to Terminal's parser, so conhost no
  longer parses it a second time and no pipe is crossed.
- `InprocOutputQueue` (commit `9323bccc`) delivers sink output off the console lock, and
  only after ControlCore has subscribed. Without it, early output and DA1 replies were lost.

**Measured (pkgperf5, OFF→ON on the same package):**

| Mode | OFF MiB/s | ON MiB/s | Change |
|---|---:|---:|---:|
| ascii | 99.7 | 140.1 | +41% |
| unicode | 57.4 | 90.9 | +59% |
| sgr | 52.9 | 61.2 | +16% |
| cursor | 29.4 | 33.3 | +13% |
| scroll_region | 31.3 | 33.0 | +6% |
| seq | 23.8 | 24.4 | +3% |

- Total CPU per MiB (Terminal plus OpenConsole) fell 36–41% in every mode.
- All 36 paired trials improved on both speed and CPU.
- Terminal's own CPU per MiB did not change; the saving is essentially OpenConsole's
  whole share.
- Startup time did not change in any meaningful way.

### 2. Hot-path fixes (0.0.4.93 bundle, then 0.0.4.94)

The bundle is the five-fix portfolio (`a470bb86`). Four further CPU-profile hot-path fixes
were added at `d247c136`..`f19602ea`:

- Skip `ImageCollection::AdvanceRows` when the buffer has no images.
- Clip `Renderer::TriggerRedraw` to the visible viewport.
- Return early from `ParserTracing::TraceCharInput` when tracing is off.
- Classify ASCII eight UTF-16 units at a time with SSE2 in `ROW::ReplaceText`.

Commit `3c6dcc8d` added tier 0 cursor resynchronisation and a tier 1 input-mode scanner.

**Measured on 0.0.4.93 against a pinned Ghostty port:**
- Faster in 4 of 6 throughput modes: ascii +79%, sgr +40%, unicode +104% and
  scroll_region +98%.
- seq and cursor were within 1%.
- CPU per MiB was 7.9% worse than Ghostty on seq.

**0.0.4.94 against 0.0.4.93:**
- ascii +6.6%.
- unicode −3.8%, with CPU per MiB +6.0%.
- The other modes were close.
- .94 is not uniformly faster. The four patches were measured together with tier 0 and
  tier 1, so their individual effects are not separated.

### 3. Direct-write console readback coherence (product correctness fix, 0.0.4.95)

**Problem:** with direct write ON, `ReadConsoleOutput` returned spaces for VT-written text,
because conhost's buffer never saw that text.

**Fix:** direct-write text is now replayed into the console buffer on demand.
- The replay drains before each of 22 readback and state APIs.
- It is bounded at 256K characters and fails closed on error.
- Replies, bell, title, clipboard and MIDI side effects are suppressed, so none of them
  happens twice.

**Tests:** VtIo 23/23, including the four DirectWrite cases. Also ApiRoutines 40/40,
ScreenBuffer 4771/4771, TextBuffer 71/71, Host 71/71, Parser 229/229 and TerminalCore 37/37.

**Compatibility smoke on 0.0.4.95:**
- cmd and pwsh, each with direct write OFF and ON: 14/14 cases, 0 functional failures.
- `ReadConsoleOutput` returns `hello` with direct write ON.
- This is a smoke test, not full compatibility qualification. Keys are injected with
  `WriteConsoleInputW`, which bypasses Terminal's key encoding.

**Not product changes:** the smoke-harness fixes for UTF-16LE `mode con` parsing and pager
continuation corrected the test harness only. They add no product behaviour or speed.

**The fix costs throughput: 0.0.4.95 regressed versus 0.0.4.93.** It is correct, but it no
longer wins everywhere. The comparison used the same VM, the same harness, and 108 timed
trials (h2h2).

- Both control arms were stable or slightly faster than in the .93 run: stock +0.2% to +5.1%
  MiB/s, Ghostty −0.4% to +2.6%.
- With direct write ON, throughput fell in every mode:
  - ascii 144.2 → 101.5 MiB/s (−29.6%)
  - unicode 90.9 → 68.5 (−24.6%)
  - sgr −15.3%
  - cursor −15.4%
  - scroll_region −10.1%
  - seq −4.1%
- Combined CPU per MiB rose 48–70% in every mode.

**Likely cause** (inferred from the code, not profiled): the replay runs eagerly. conhost's
state machine re-parses every direct-written byte in 256 KiB drains. It generates VT output
and then throws it away. The .94-versus-.93 changes (ascii +6.6%, unicode −3.8%) are small
by comparison.

| Mode | .95 vs Ghostty, throughput | .95 vs Ghostty, CPU per MiB | .95 vs stock, throughput / CPU |
|---|---|---|---|
| ascii | +24.5% (ahead) | +19.3% (behind) | +19.4% / −13.8% |
| unicode | +54.2% (ahead) | −33.6% (ahead) | +47.2% / −25.3% |
| scroll_region | +73.7% (ahead) | +5.9% (behind) | +65.4% / −40.6% |
| sgr | +15.8% (ahead) | −4.1% (close) | +4.3% / −3.9% |
| seq | −7.1% (behind) | +86.2% (behind) | −9.1% / +10.5% |
| cursor | −15.6% (behind) | +78.2% (behind) | −17.9% / +20.1% |

For CPU per MiB, lower is better. Direct write engaged in all 37 ON rows (at least 0.495
UTF-16 units per payload byte). Do not carry the .93 numbers forward.

**Next step identified at `.95`:** make the readback coherence lazy, so that workloads which only write never pay for
a conhost parse.

## Known gaps before productization

- Console APIs and behaviours are covered only as far as the smoke and unit tests reach.
  Full compatibility qualification has not been done.
- condrv remains a private interface. A shippable design needs the #13000 spec steps 2–3:
  move the Console API code from Host to Server, then host Server as a library through
  `IApiRoutines`.
- There is only one measurement environment (VM with WARP). No physical-GPU or final-pixel
  latency data exists.
