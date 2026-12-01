# Windows Terminal .133: startup and memory at 1, 2 and 3 tabs

Direct measurements, November 30, 2026. **Ghostty showed its window first in every startup comparison.** Against retail Windows Terminal, `.133` showed a cold window 19.1 ms sooner. With another window already open, `.133` showed the window 40.6 ms sooner than retail. The first-output column is the first *captured* frame showing the test child's marker. That is an upper bound, not the actual first visible output, so these medians do not establish which build displayed output first (see below). The earlier [throughput result](https://github.com/crutkas/WinUI3_Terminal/blob/e6911115be1984e399c0d41abb6c062c11249e78/doc/performance/rc133-a5/summary.md) measures sustained output, not startup.

**Memory:** `.133` used the most private commit at one tab, added the least per extra tab, and used less than Ghostty by three tabs. Stock used less private commit than `.133` at every tested tab count. The largest identifiable *difference* at one tab is in private regions of the terminal process whose allocator the snapshot cannot identify. It is not evidence that WinUI or WARP allocated those bytes.

## Startup: window shown vs. first captured output marker

Milliseconds from launch; lower is better. Each cell gives the median and the middle 50% of 24 trials. The three builds ran in balanced blocks in the same Windows 11 24H2 (26100.1742) GPU-less Hyper-V guest, with an identical output-producing child and a 120-column, 30-row terminal. Results include the actual launch paths: `.133` via its installed MSIX alias, retail via portable `wt.exe`, Ghostty via its executable. `.133`'s diagnostic startup marks were enabled. These are not measurements of the UI frameworks in isolation.

| Build | Cold: window shown | Cold: first captured marker | Warm: window shown | Warm: first captured marker |
|---|---:|---:|---:|---:|
| WinUI 3 Terminal `.133` | 322.2 (316.6–330.2) | 464.2 (451.0–475.5) | 124.3 (120.7–131.8) | 244.0 (237.2–260.8) |
| Stock Terminal `1.25.3131.0` | 341.3 (317.7–355.0) | 450.1 (428.5–458.2) | 164.9 (154.7–181.3) | 279.4 (268.8–289.8) |
| Ghostty `1.4.0-win.1` | 68.7 (65.0–70.3) | 167.7 (160.2–176.7) | 68.5 (66.3–70.0) | 171.6 (166.2–179.2) |

Cold means *no existing terminal process*, after a warm-up, not a reboot or an empty disk cache. Warm means *open a second window with the first still running*. Both Terminals reused the original PID in all 24 warm trials; Ghostty started a new process in all 24.

The window timestamp is the uncloak event if present, otherwise the show event or a visibility poll. The first-captured-marker column is the first captured frame showing the test child's blue marker, no earlier than the window-shown time. It is not the actual first visible output. In 123 of 144 launches the marker was already present in the first captured frame (cold / warm: `.133` 13/24 and 24/24; stock 22/24 and 20/24; Ghostty 23/24 and 21/24), so those values are upper bounds, and `.133` warm has no bracketed observation at all. An earlier version of this report counted those early captures as exact, published an exact-only subset and said the ordering was unchanged. That classification was wrong, and the subset and ordering claim are withdrawn. All 144 launches produced visible markers. The meter retained an early capture error on the Terminal rows but subsequently obtained frames. The stock guest window took foreground once cold and once warm. This was descriptive, not a statistical qualification test.

## Settled memory: identical tabs in one window

MiB; four independent sweeps per build, separate from the timed startup trials. At each step the harness waited eight seconds and verified one window, the same terminal PID, and exactly one idle `techo.exe` per tab. All 36 snapshots passed. The first three numeric columns count the terminal and **all** its console hosts, not the test shells. The rightmost columns include the shells as well; there were no other descendants.

| Build | Tabs | Private commit | Private working set | Summed working set | Full tree private commit | Full tree summed working set |
|---|---:|---:|---:|---:|---:|---:|
| `.133` | 1 | 30.17 | 20.98 | 82.83 | 30.60 | 85.63 |
| `.133` | 2 | 35.21 | 24.44 | 96.98 | 36.08 | 102.58 |
| `.133` | 3 | 40.49 | 27.99 | 106.49 | 41.79 | 114.90 |
| Stock | 1 | 18.77 | 13.92 | 81.82 | 19.19 | 84.62 |
| Stock | 2 | 25.77 | 18.72 | 100.90 | 26.63 | 106.51 |
| Stock | 3 | 32.77 | 23.43 | 119.26 | 34.06 | 127.66 |
| Ghostty | 1 | 18.04 | 12.35 | 52.03 | 18.46 | 54.83 |
| Ghostty | 2 | 33.09 | 21.51 | 82.18 | 33.95 | 87.78 |
| Ghostty | 3 | 44.10 | 28.34 | 103.47 | 45.38 | 111.87 |

Private commit is the process's backing-store charge, not necessarily resident RAM. Private working set counts resident private pages. Summed working set includes shareable pages and can count the same page in multiple processes: at three tabs `.133` beat Ghostty on private commit, **not** on summed working set. None of these figures includes systemwide DWM/kernel/driver memory.

**Cost of adding a tab.** Median of the four *within-sweep* deltas, not the difference between separately rounded medians. Terminal + console hosts, MiB.

| Build | Private commit, 1→2 | Private commit, 2→3 | Private working set, 1→2 | Private working set, 2→3 |
|---|---:|---:|---:|---:|
| `.133` | 5.06 | 5.28 | 3.48 | 3.55 |
| Stock | 6.97 | 7.02 | 4.79 | 4.72 |
| Ghostty | 15.07 | 11.03 | 9.19 | 6.91 |

## Where the private commit goes

Address-space evidence, MiB. Columns before **Console hosts** describe the terminal process itself. The region walk classified committed pages by allocation type and mapped file, not by allocation call stack. **Not classified** is measured private address space with no recognized owner; **Counter residual** is the difference between the OS private-commit counter and the region-walk estimate. The two are separate. Columns are independently calculated medians, so do not sum exactly.

| Build | Tabs | Not classified | Recognized heaps | Stacks + thread/process metadata | Images + mapped files | Counter residual | Console hosts |
|---|---:|---:|---:|---:|---:|---:|---:|
| `.133` | 1 | 18.20 | 6.73 | 1.11 | 2.10 | 2.06 | 0 |
| `.133` | 2 | 22.00 | 7.47 | 1.50 | 2.13 | 2.14 | 0 |
| `.133` | 3 | 26.52 | 7.73 | 1.90 | 2.15 | 2.20 | 0 |
| Stock | 1 | 6.49 | 5.41 | 0.82 | 1.97 | 2.00 | 2.12 |
| Stock | 2 | 10.73 | 5.71 | 1.07 | 1.97 | 2.04 | 4.26 |
| Stock | 3 | 15.26 | 5.79 | 1.31 | 1.97 | 2.07 | 6.38 |
| Ghostty | 1 | 6.06 | 4.89 | 2.10 | 1.62 | 1.25 | 2.12 |
| Ghostty | 2 | 16.25 | 6.59 | 2.87 | 1.68 | 1.42 | 4.24 |
| Ghostty | 3 | 24.15 | 6.86 | 3.60 | 1.68 | 1.47 | 6.36 |

At one tab `.133` used 11.40 MiB more private commit than stock. Its main process had about **11.71 MiB more unclassified private regions** than stock's main process. Those are different comparisons: stock also paid for an `OpenConsole.exe` child; `.133` used in-process ConPTY and had no separate console host at any tab count. Stock and Ghostty each had one `OpenConsole.exe` per tab.

**WinUI, WARP and XBF:** at one tab `.133` had 5.59 MiB of shareable resident pages in `Microsoft.UI.Xaml.dll`, 1.78 MiB in `d3d10warp.dll`, and about 0.008 MiB in mapped `App.xbf`. At three tabs those were 5.72, 1.79 and 0.008 MiB. Those are mapped pages, **not** heap allocations by those components. The snapshot does not assign the anonymous regions or even recognized heaps to a WinUI object, WARP surface, XBF object, Terminal text buffer, or other caller. There is no allocation-stack trace in this export. The first profiling target is the **one-tab anonymous private-memory gap**; in startup, target **time to the first visible output**, not just time to show an empty window.

### Build identity and evidence

| Artifact | SHA-256 |
|---|---|
| `.133` released x64 MSIX | `F792E09D5D79075BC71A49B821B01FC4E0C5011BB386AFF982E2F026E8333F99` |
| `.133` installed `WindowsTerminal.exe` | `214B3D3F530EF63B3C9F7B7AA2FA568F1423EDBEEAA846E87173D0A2C978EB6B` |
| Stock `1.25.3131.0` portable ZIP | `273D6F1502ECA1B5BD95C43F5D4D7EC72CC503DF340102F8659717E5BEAD3437` |
| Stock `WindowsTerminal.exe` | `337C583DB0B4B53C726A851933E3D3DF86C09E0D4812D14D68AD703E81293FC9` |
| Ghostty executable; 838/838 layout files matched before and after | `4FED5CB9831C0BB179272E9E9464BDC2BDB9C0A10CDD656C9DF7FEFA95499ACA` |
| Raw startup rows (`all.jsonl`) | `AEDBA960081AF1E93046921B4B05969B3E378F7F0B5EF9E001AC34791D9B0886` |
| Tab memory (`tabmem.jsonl`) | `EBFBDF59CBFF746C149A9CB65BFBDCC87B5E9931A71584E8FC3044F4C50E391C` |
| Tab/window verification (`tabsweep.jsonl`) | `D136C8130C508F999835BA6089B116196169B009C2C740993AFCEB9D907E9B40` |

Guest timings and snapshots came from `wt3stk-133`; the historical internal label `wt117` maps to the verified installed `0.0.4.133` package, not the `.117` prototype. The export matched the guest manifest. The VM stopped at 00:55 Pacific with its original checkpoints intact. This run measures latency and memory; it does not change the separate [Ghostty throughput result or historical stock estimate](https://github.com/crutkas/WinUI3_Terminal/blob/e6911115be1984e399c0d41abb6c062c11249e78/doc/performance/IMPROVEMENTS.md).
