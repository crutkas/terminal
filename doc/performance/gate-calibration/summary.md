# Gate calibration: identical-build control and retrain-only arm (Dec 1, 2026)

**Result: the regression rule used for the `.136`–`.139` gates flagged differences between two identical builds, so at 10 trials per build it can report noise as a regression in CPU per MiB, startup and the final DA1 wait.** Throughput, write-phase throughput and memory stayed tight. A revised rule (v2, below) applies to future candidates. No release changed, and no published decision is reversed.

This is one control boot. It shows that the rule can trip on identical builds; it is not a population noise bound.

## What was run

Two boots of the same GPU-less nested Hyper-V VM (WARP), with the kit, workloads, writer and settings of the [`.139` gate](../rc139-gate/summary.md), arms renamed. One attempt each; both complete, with 250 counted trials and 250 matched writer records per boot. The pinned Ghostty build ran interleaved as before.

- **Boot 1, A′ vs A.** A is the released `.138` portable ZIP. A′ is `.138` source with only `OpenConsoleInproc.dll` retrained by exactly `.139`'s procedure (same training kit, arm renamed); every other module stays on the `.135` profile.
- **Boot 2, A2 vs A.** A2 is the same `.138` ZIP (identical SHA-256) run under a different arm name. It is scored in both directions, because either build can serve as the baseline.

Readings fixed before launch:
1. If A2 vs A trips any blocking cell, the rule is unsound at this noise and is revised before any further candidate.
2. If A′ vs A reproduces at least half of `.139`'s seven failing cells, `.139`'s failure is retrain/layout.
3. If A′ vs A is clean, `.139`'s cost is in its code.

## Readings

- **1: tripped, so the rule is unsound.** With A2 as the candidate, the warm first captured output marker was +4.57% (8 of 10 trials worse), over the 3% startup rule. With A as the candidate, url CPU per MiB was +8.11% (8/10), unicode CPU per MiB +2.29% (8/10) and the sgr Direct2D final DA1 wait +5.79% (9/10). Throughput to DA1 stayed within ±0.82%, write-phase throughput within ±0.84% and memory within 0.01 MiB, in both directions.
- **2: not met.** A′ reproduced 0 of `.139`'s 7 failing cells.
- **3: not clean.** A′ failed one cell: scroll_region CPU per MiB +4.32% (10/10). The reading is **mixed**, and it was taken with a rule that tripped on identical builds. A′'s unicode throughput (−1.33%) and write phase (−1.36%) were lower in 10 of 10 trials, under the 2% rule. No share of `.139`'s unicode loss is attributed to layout.

## Per cell, within each boot

Change is candidate vs baseline, with the number of candidate trials worse than the baseline median. For throughput a negative change is worse; for CPU per MiB, startup and the DA1 wait a positive change is worse. ◆ marks `.139`'s seven failing cells. Rules: throughput, write phase, CPU per MiB and DA1 wait more than 2% worse with at least 8 of 10 trials worse; startup more than 3% worse with at least 8 of 10; memory more than 0.5 MiB higher.

| Cell | A2 vs A | A vs A2 | A′ vs A |
|---|---:|---:|---:|
| seq (Automatic), throughput to DA1 | −0.16% (8/10) | +0.16% (4/10) | −0.04% (6/10) |
| cursor (Automatic), throughput to DA1 | +0.55% (1/10) | −0.55% (8/10) | −0.02% (5/10) |
| ascii (Automatic), throughput to DA1 | −0.16% (6/10) | +0.16% (4/10) | −0.14% (6/10) |
| sgr (Automatic), throughput to DA1 | −0.10% (6/10) | +0.10% (4/10) | +0.03% (5/10) |
| unicode (Automatic), throughput to DA1 ◆ | +0.01% (5/10) | −0.01% (5/10) | −1.33% (10/10) |
| scroll_region (Automatic), throughput to DA1 | +0.37% (2/10) | −0.37% (7/10) | −0.41% (6/10) |
| url (Automatic), throughput to DA1 | −0.22% (5/10) | +0.22% (5/10) | −0.68% (7/10) |
| sgr (Direct2D), throughput to DA1 | −0.15% (7/10) | +0.15% (3/10) | +0.35% (3/10) |
| ascii (Direct2D), throughput to DA1 | +0.82% (3/10) | −0.81% (6/10) | +0.31% (2/10) |
| seq (Automatic), write-phase throughput | −0.20% (8/10) | +0.20% (3/10) | −0.07% (6/10) |
| cursor (Automatic), write-phase throughput | +0.55% (1/10) | −0.54% (8/10) | −0.03% (5/10) |
| ascii (Automatic), write-phase throughput | −0.17% (6/10) | +0.17% (4/10) | −0.16% (6/10) |
| sgr (Automatic), write-phase throughput | −0.07% (5/10) | +0.07% (4/10) | −0.06% (5/10) |
| unicode (Automatic), write-phase throughput ◆ | +0.01% (4/10) | −0.01% (5/10) | −1.36% (10/10) |
| scroll_region (Automatic), write-phase throughput | +0.40% (2/10) | −0.40% (7/10) | −0.28% (6/10) |
| url (Automatic), write-phase throughput | −0.53% (5/10) | +0.53% (4/10) | −0.56% (7/10) |
| sgr (Direct2D), write-phase throughput | −0.26% (7/10) | +0.26% (3/10) | +0.43% (3/10) |
| ascii (Direct2D), write-phase throughput | +0.84% (3/10) | −0.83% (7/10) | +0.32% (2/10) |
| settled one-tab private commit | −0.01 MiB | +0.01 MiB | +0.04 MiB |
| seq (Automatic), CPU per MiB | −0.40% (4/10) | +0.40% (5/10) | −0.40% (4/10) |
| cursor (Automatic), CPU per MiB | +0.58% (6/10) | −0.58% (5/10) | −0.95% (5/10) |
| ascii (Automatic), CPU per MiB | +1.32% (7/10) | −1.30% (3/10) | +3.91% (6/10) |
| sgr (Automatic), CPU per MiB ◆ | −0.29% (4/10) | +0.30% (5/10) | +0.89% (6/10) |
| unicode (Automatic), CPU per MiB | −2.24% (1/10) | **+2.29% (8/10) trip** | +0.00% (5/10) |
| scroll_region (Automatic), CPU per MiB | +2.46% (6/10) | −2.41% (3/10) | **+4.32% (10/10) trip** |
| url (Automatic), CPU per MiB | −7.50% (2/10) | **+8.11% (8/10) trip** | +0.00% (4/10) |
| sgr (Direct2D), CPU per MiB ◆ | +0.59% (6/10) | −0.58% (3/10) | −0.29% (3/10) |
| ascii (Direct2D), CPU per MiB | −3.85% (4/10) | +4.00% (7/10) | −0.57% (5/10) |
| startup, cold window shown ◆ | −0.84% (3/10) | +0.85% (6/10) | −2.07% (2/10) |
| startup, cold first captured output marker ◆ | −2.55% (2/10) | +2.62% (9/10) | −1.37% (2/10) |
| startup, warm window shown | −0.69% (4/10) | +0.70% (6/10) | +0.68% (7/10) |
| startup, warm first captured output marker | **+4.57% (8/10) trip** | −4.37% (3/10) | +2.97% (6/10) |
| seq (Automatic), final DA1 wait | +1.27% (6/10) | −1.26% (5/10) | −0.58% (5/10) |
| cursor (Automatic), final DA1 wait | −1.87% (2/10) | +1.91% (6/10) | −0.31% (5/10) |
| ascii (Automatic), final DA1 wait | +1.16% (6/10) | −1.15% (4/10) | −3.79% (2/10) |
| sgr (Automatic), final DA1 wait | −0.92% (5/10) | +0.93% (7/10) | +1.32% (7/10) |
| unicode (Automatic), final DA1 wait | +1.00% (5/10) | −0.99% (4/10) | −7.43% (2/10) |
| scroll_region (Automatic), final DA1 wait ◆ | +2.10% (7/10) | −2.05% (4/10) | −4.23% (2/10) |
| url (Automatic), final DA1 wait | −1.53% (4/10) | +1.56% (5/10) | −4.28% (4/10) |
| sgr (Direct2D), final DA1 wait | −5.47% (2/10) | **+5.79% (9/10) trip** | −1.96% (3/10) |
| ascii (Direct2D), final DA1 wait | +1.39% (7/10) | −1.38% (5/10) | −0.04% (5/10) |

## Rule v2 (prospective; applies from the next candidate)

- **First boot:** the same limits and trial counts as before (listed above).
- **Hard stop:** a throughput, write-phase or memory breach, or a failed prerequisite (completeness, in-process evidence, writer evidence), fails the candidate immediately.
- **Clean, complete first boot:** performance PASS.
- **Only CPU per MiB, startup or final DA1 wait cells flagged:** HOLD for exactly one fresh confirmation boot, with the same builds and settings and the Terminal order and slots reversed. Only within-boot ratios are used.
  - The same cell flagged again: FAIL.
  - A new flag on the confirmation, a void or missing confirmation, or an original flag whose equal-weight geometric mean of the two within-boot median ratios is still past its threshold: stays on HOLD (not released).
  - Cleared only by a clean confirmation with every original flag's combined ratio within its limit.
  - No third boot.
- All other quality, correctness, visual and publication requirements are unchanged. v2 will be disclosed in the release notes of the first release judged by it; earlier release notes are not edited.

`.140` was the first candidate judged under v2. The result was FAIL_REPRODUCED ([evidence](../rc140-gate/summary.md)).

## Counterfactual: earlier rejected candidates under v2

This is not a re-decision. All three candidates stay rejected, and nothing here implies a PASS. It applies v2's first-boot classification to each archived run, using the frozen `.139` scorer (rules 2–7) on that run's own trials and writer records (250 of 250 matched in each); the replay of the `.139` run reproduces its published verdict file byte for byte. The write-phase and final-DA1-wait rules were not part of the `.136` and `.137` gates, so those cells are computed after the fact from the archived records. No confirmation boot was ever run, and none is synthesized.

| Candidate (baseline) | Hard breaches (throughput, write phase, memory) | CPU, startup and DA1-wait flags | v2 first-boot outcome | Not evaluable |
|---|---|---|---|---|
| `.136` (`.135`) | none | cursor CPU per MiB +7.86% (10/10); seq final DA1 wait +2.47% (8/10); cursor final DA1 wait +2.22% (10/10); ascii final DA1 wait +3.30% (9/10); cold window shown +3.54% (8/10) | HOLD for one confirmation boot | The confirmation was never run, so v2 can neither clear nor fail it. The `.136` visual gate was never run either. |
| `.137` (`.135`) | unicode throughput −3.44% (10/10); scroll_region throughput −3.24% (10/10); unicode write phase −3.66% (10/10); scroll_region write phase −3.37% (10/10) | none | FAIL (hard stop) | The visual gate was never run (not needed for this outcome). |
| `.139` (`.138`) | unicode throughput −2.55% (10/10); unicode write phase −2.63% (10/10) | sgr CPU per MiB +4.06% (10/10); sgr (Direct2D) CPU per MiB +2.65% (8/10); scroll_region final DA1 wait +8.60% (9/10); cold window shown +3.42% (9/10); cold first captured output marker +4.85% (8/10) | FAIL (hard stop) | none |

The hard breaches in `.137` and `.139` are throughput and write-phase losses in 10 of 10 trials, outside the identical-build band above. `.136` had no hard breach; under v2 it would have needed a confirmation boot that does not exist, so it is not requalified.

## Evidence (SHA-256)

| Artifact | SHA-256 |
|---|---|
| `.138` released portable x64 ZIP (arms A and A2) | `96306143F48053897412653C8FFFD38C0CF1F607D1D1C8B9CEB6900E08E88531` |
| A′ portable x64 ZIP (`.138` with `OpenConsoleInproc.dll` retrained) | `D0C08C8E8723FA0091A30F4A3278AC682969EA93D9B9EF90B08B902A57ED9803` |
| Ghostty layout manifest (838 files) | `40A91D01A531768E06C259B24A24FB680C40C3FE0DF79F8BCD5D9BDE63C3A327` |
| Output writer (`vtwriter.exe`) | `67CDCB5B0A56B9D92CD3F47B61BF1719EC4412B23DF6539E76C30E79E0B22C65` |
| Terminal settings | `E9C286EAC7834B15EF45B8CFCE677998076C61B176F138BAAE5B5F2EC894A089` |
| Scorer (`shipgate139.py`, unchanged from the `.139` gate) | `C119D66C576C2989B50BADF2A9FE9A5ED5263D1E5038DF3A770F06450F9F15FE` |
| Readings fixed before launch (`readings.json`) | `25EA399FAF3E7A7EF8BA2800A7CF93930259F11E7CEFE99B0CAF3273D5985E8C` |
| Boot 1 (A′ vs A) raw trials (`trials.jsonl`) | `5AF897E6540726145C83079E059D848D0537D0ED5B0890736DE0F644CB49A3C8` |
| Boot 1 (A′ vs A) ship-gate verdict (`shipgate.json`) | `D7C30A8ED68080DD9DF7AAD162CDA248252BE4698E8FA50CD6785A9C65865367` |
| Boot 1 (A′ vs A) scored archive manifest (`sha256.txt`) | `8D13D7E07D9FE7FD6704763AD02DCC673599DFF60C32CAE557FF426439FC3164` |
| Boot 2 (A2 vs A) raw trials (`trials.jsonl`) | `ECFECC02891EFF28EBD094AAA957195271768FD0EE7A69FFAFF20882D2B88352` |
| Boot 2 (A2 vs A) ship-gate verdict (`shipgate.json`) | `54B042207D1DDD3C7FEA0471D5D1A6DFB5D71513888ECF30B3383E0B867D2AA3` |
| Boot 2 (A2 vs A) scored archive manifest (`sha256.txt`) | `9A4DE4510E2E4D006593BCD208740E397590342987B5BB4340A1B865FAB24E3A` |
| Boot 2 reverse-direction verdict (`shipgate-rev.json`) | `A7BA64C1925E5BC63A847CD27D5F47A9A39E3E23B71F887F75158B9BF5078D48` |
| Per-cell readings (`calreadings.json`) | `696601D33EB8CC15D26FF70B522F4A21FCBD6AF44B5624015E143D1209866A1E` |
| Counterfactual replay, `.136` (`shipgate.json` format) | `771C510B8FFCE638798111144F9DC88EC8E3EF1F17073F5C628B364C3320CF42` |
| Counterfactual replay, `.137` (`shipgate.json` format) | `D4BF97D64711DD8E472088177508CE91FA5F333F38DC4976800624791C89EF04` |
| Counterfactual replay, `.139` (`shipgate.json` format) | `5C1C2D7BEEA56E5CCE8040DCB83423387CD88C2D6B95106F4E3BE6838DEE2C4F` |
