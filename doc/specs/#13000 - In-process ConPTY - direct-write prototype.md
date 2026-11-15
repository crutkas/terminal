# In-process ConPTY: direct-write prototype (spec steps 2–3 feasibility)

Status: throwaway feasibility prototype. Not a product change.

## Why

The in-process milestone (M1) loaded conhost's server as `OpenConsoleInproc.dll` inside
WindowsTerminal.exe (`WT_INPROC_CONPTY=1`). It removed the OpenConsole process but gave **no speed gain**
(pkgperf3: throughput and combined CPU within ±4% in all six modes). Output was still parsed twice:
conhost parsed and VT-re-encoded it, and Terminal parsed it again. The cost simply moved into Terminal's CPU.

Gain ceiling, from the pkgperf3 OFF arm (median of 6 trials). OpenConsole's share is roughly the most
removing the second parse could save:

| Mode          | OpenConsole ms/MiB | Share of combined CPU |
|---------------|-------------------:|----------------------:|
| ascii         |  8.42 | 35.6% |
| seq           | 36.99 | 35.9% |
| sgr           | 17.27 | 33.7% |
| unicode       | 12.82 | 31.3% |
| cursor        | 30.94 | 35.7% |
| scroll_region | 28.87 | 36.4% |

The share is above 10% in every mode, so direct write is worth prototyping. The realistic gain is below
the ceiling, because condrv I/O, API dispatch and the console lock remain.

## Target design (spec steps 2–3)

```
client --condrv--> Server (IO loop, API dispatch) --IApiRoutines--> Terminal (one TextBuffer, one VT parser)
```

1. Move the Console API implementation out of Host into a Server library.
2. Have Windows Terminal implement `IApiRoutines` over its own `TextBuffer`/`StateMachine`. There is one
   buffer: WriteConsole, ReadConsoleOutput, GetConsoleScreenBufferInfo, cooked read and input-mode state all
   operate on Terminal's buffer.
3. ConPTY (out-of-proc) stays as a fallback for scenarios that need the conhost process.

## What this prototype does

It is a double opt-in on top of M1: `WT_INPROC_CONPTY=1` plus `WT_INPROC_DIRECT_WRITE=1`.

* `OpenConsoleInproc.dll` exports `InprocConptySetOutputSink(context, utf16, utf8)`, which must be called
  before `InprocConptyStart`.
* `WriteCharsVT` (VT-mode WriteConsole, used by ASCII and VT-sequence writers) sends the client's UTF-16 text
  straight to the sink. It translates LF to CRLF unless DISABLE_NEWLINE_AUTO_RETURN is set, and first flushes
  any pending VtIo writer bytes to keep ordering. It skips conhost's `StateMachine::ProcessString`, its
  `TextBuffer` and the VT re-encode.
* `VtIo::_flushNow` hands remaining writer output (legacy writes, mode/title sequences) to the UTF-8 sink
  instead of `WriteFile` on the pipe.
* The sink callbacks run on the conhost thread under the console lock. They only append to an ordered
  in-memory queue (`InprocOutputQueue.h`); a dedicated delivery thread raises `TerminalOutput`.
  * Output produced between `Prestart()` and `Start()` stays queued, the way it used to wait in the pipe.
    `TerminalPage` prestarts the connection before `ControlCore` subscribes to `TerminalOutput`. 0.0.4.91
    raised that output synchronously and to nobody, so the shell's first output (and conhost's and the
    client's DA1 queries) were lost. pkgperf4 saw this as an unpainted startup marker and no DA1 reply.
  * Terminal's replies (DA1, DSR, …) are written back from the output handler and need conhost's input
    thread, which needs the console lock. Raising off the conhost thread removes that lock-order cycle.
  * Producers get pipe-like backpressure above 512 KiB queued, but wait at most 50 ms per write, so a
    stuck consumer can't deadlock them. After that wait `Push` appends anyway, so queued memory is
    unbounded if the consumer stalls; fine for the prototype, but productizing needs a hard cap or
    real flow control.
  * `Close()` stops the queue, which drops undelivered output and joins the delivery thread.
  * `InprocOutputQueueTests.cpp` (standalone; build line in the file) covers pre-Start delivery, a DA1
    round-trip under the console lock, bounded backpressure, ordering and stop.
* Any failure to set up the sink falls back to ConPTY.

Terminal therefore parses each byte exactly once, and no pipe is crossed.

## Measured result (pkgperf5, 0.0.4.92)

These numbers come from a single guest VM run and are descriptive only. Each figure is a median of 6 reps.
Throughput is measured until the DA1 reply arrives, not until the final pixel. CPU is per-process
`GetProcessTimes`. OFF = normal ConPTY (WT + OpenConsole). ON = `WT_INPROC_CONPTY=1` + `WT_INPROC_DIRECT_WRITE=1`
(WT only).

| Mode          | MiB/s OFF → ON | Total CPU ms/MiB OFF → ON | Δ speed | Δ CPU |
|---------------|----------------|---------------------------|---------|-------|
| ascii         | 99.7 → 140.1   | 23.2 → 14.9               | +41%    | −36%  |
| seq           | 23.8 → 24.4    | 103.4 → 63.8              | +3%     | −38%  |
| sgr           | 52.9 → 61.2    | 51.1 → 32.8               | +16%    | −36%  |
| unicode       | 57.4 → 90.9    | 41.1 → 24.2               | +59%    | −41%  |
| cursor        | 29.4 → 33.3    | 87.5 → 52.8               | +13%    | −40%  |
| scroll_region | 31.3 → 33.0    | 81.4 → 49.4               | +6%     | −39%  |

* All 36 paired reps improved on both speed and CPU.
* The direct path engaged on every ON row: at least 0.495 UTF-16 units per payload byte.
* WT's own ms/MiB barely changes, so the saving is roughly OpenConsole's whole share, as the ceiling above
  predicted.
* Startup is a wash: shell-ready −3.4%, first-paint +3.3%, with mixed exact and upper-bound frames. No
  startup claim is made.

## Known gaps

These are intentional: the prototype exists to measure the throughput ceiling.

* conhost's buffer is **not** updated by direct writes, so these become stale or broken:
  `GetConsoleScreenBufferInfo` cursor/size, `ReadConsoleOutput*`, `ScrollConsoleScreenBuffer`, and
  cooked-read echo/line editing (cmd).
* VT modes that affect conhost's input encoding (DECCKM, keypad and similar, which vim's arrow keys need),
  alt-buffer awareness, and the RIS/W32IM/focus-event injections are lost.
* Mixing legacy (non-VT) `WriteCharsLegacy` output with direct writes misplaces text, because legacy output
  is still positioned against conhost's stale buffer.
* Nested corks can reorder writer bytes against direct text.
* Only one connection per process (the DLL's globals).

All of these disappear with the single-buffer design. That is exactly the refactor in spec steps 2–3.

## Private-interface caveat

The in-process server talks to the **console driver (condrv)** through IOCTLs and structures that are
**not a documented public Windows API**. They are available only because conhost/OpenConsole ships them.
That is acceptable for validation. A product would need Windows to commit to that contract, or to ship the
server from the OS (as OpenConsole does today).

## Rough productizing estimate

* Server/Host split (step 2): several engineer-months. The code is large, but most of the work is mechanical.
* Terminal `IApiRoutines` over `TextBuffer`, including cooked read, input modes, legacy attributes and
  screen-buffer APIs (step 3): several engineer-months more, plus compatibility testing (cmd, PowerShell,
  WSL, vim/less/tmux and legacy console apps).
* Fallback, multi-connection and lifetime work: weeks.

Approximately 2–3 engineer-quarters, with compatibility being the main risk.
