# Release gate rules

A WT3 build is released only if it passes a speed gate against the build it replaces. Both builds run interleaved in the same GPU-less nested Hyper-V VM: all seven workloads with the Automatic graphics setting plus `sgr` and `ascii` with Direct2D forced, 10 trials per build per workload in each boot, plus cold and warm startup (window shown and first captured output) and settled memory. The pinned Ghostty build runs in the same boots for comparison only and never decides anything. The visual, functional and unit-test checks are separate, and a release needs all of them.

A boot counts only when it is complete and valid: all 250 trials counted and matched to the output writer's records, Direct2D confirmed where it is forced, no write-evidence failures and no power events.

## Rule v3

Frozen on December 4, 2026, before any `.147` run ([#15](https://github.com/crutkas/WinUI3_Terminal/issues/15)). Two boots, the second with the slots reversed.

- Fail: in either boot, any workload, under either graphics setting, more than 2% worse in throughput or write phase with at least 8 of 10 trials worse, or settled memory more than 0.5 MiB higher.
- Hold, not released: CPU per MiB or the final DA1 wait more than 2% worse, or a startup measure more than 3% slower, pooled over both boots and worse in at least 17 of 20 trials. Pooled is the geometric mean of the two within-boot median ratios.
- Otherwise pass.
- An improvement is claimed only when it is at least 2% (startup 3%) pooled and better in at least 17 of 20 trials.

v3 replaced [rule v2](gate-calibration/summary.md#rule-v2-prospective-applies-from-the-next-candidate). Under v2, a CPU, startup or final-DA1-wait flag in the first boot needed one reversed confirmation boot: the same flag again failed the build, and a new flag or a combined ratio still past its limit kept it on hold. `.145` and `.146` keep their v2 holds.

`.154` was the first release judged by v3. Its release notes, and `.155`'s, did not link this rule as #15 required. Release notes are not edited after the fact, so this page is the record.

## The .155 waiver

`.155` shipped two correctness fixes with a known cost on `sgr`. Limits set before its boots replaced v3's fail line for throughput and write phase: pooled no worse than −4.0% for `sgr` under either graphics setting and −3.0% for every other workload. CPU per MiB, startup and memory were judged as in v3, and the final DA1 wait was reported only. Details are in the [`.155` release notes](https://github.com/crutkas/WinUI3_Terminal/releases/tag/v0.0.4.155-preview).

## The .156 one-boot rule

`.156` is `.155` plus four Settings and title-bar fixes. Its terminal control and console host have the same code as `.155`, which was measured over two boots. `WindowsTerminal.exe` changed, and parts of its startup path lost their profile training counts, so startup is judged on a single boot, at 8 of 10 trials instead of v3's pooled 17 of 20. One boot against `.155` decides, checked in this order:

- Invalid, no decision: the boot is incomplete or invalid.
- Fail: settled memory more than 0.5 MiB higher.
- Hold: any startup measure more than 3% slower with at least 8 of 10 trials slower. A second boot then runs with the slots reversed, and rule v3 decides over both boots.
- Needs a ruling from the gate owner: any workload past v3's fail line for throughput or write phase.
- Otherwise pass. CPU per MiB and the final DA1 wait are reported, not judged.

The focus checks run in the same boot must also pass; if they don't, the gate owner rules on their raw records. This rule was set on December 6, 2026, before any `.156` speed boot.
