# InprocConptyProto: feasibility prototype for GH#14000 (in-process ConPTY)

This is a throwaway prototype, not a product change. It is not part of `OpenConsole.slnx`.

It answers two questions:

1. Can a Terminal-side process be the console server for a client, with no conhost/OpenConsole process?
2. How much CPU and throughput does that save compared with the shipping ConPTY path?

> **Non-public API.** The in-process path uses the console driver (condrv) IOCTL protocol (`\Device\ConDrv\Server`,
> `IOCTL_CONDRV_READ_IO`/`COMPLETE_IO`/`READ_INPUT`/`WRITE_OUTPUT`, the `CONSOLE_MSG_*` structures). This is the same
> protocol that open-source conhost/OpenConsole implements, but it is **not a documented public Windows API**. The
> client attach uses `PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE`, which is public, but here it carries a hand-packed HPCON
> (`ConptyPackPseudoConsole` from this repo) whose `\Reference` handle points at our own server.

## What it does

| Path     | Data flow |
|----------|-----------|
| `conpty` | Shipping path. The client writes through condrv to OpenConsole.exe. OpenConsole parses the output into its own buffer, re-renders it as VT, and sends it over a pipe. The harness reads the pipe and calls `Terminal::Write`, the same thing `ConptyConnection` and `ControlCore` do. |
| `inproc` | The harness opens `\Device\ConDrv\Server` itself, creates a `\Reference`, and packs it into an HPCON. It launches the client with `PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE` and runs a minimal condrv I/O loop on a thread. `WriteFile`/`WriteConsole` payloads go straight into `Terminal::Write`. There is no conhost process, no second VT parse, and no pipe. |

The sink is the real `Microsoft::Terminal::Core::Terminal` (VT parser, adapter, and TextBuffer) from `TerminalCore`,
attached to a `DummyRenderer`. Rendering is excluded from both paths, so the numbers isolate the I/O and parsing pipeline.

## Build and run

From the repo root, with `packages\` holding CppWinRT 2.0.250303.1 and WIL 1.0.250325.1:

```
msbuild src\tools\InprocConptyProto\InprocConptyProto.vcxproj /p:Configuration=Release /p:Platform=x64 /p:SolutionDir=<repo>\ /nodeReuse:false
copy OpenConsole.exe bin\x64\Release\InprocConptyProto\
InprocConptyProto bench <conpty|inproc> <terminal|null> <ascii|sgr> <MiB> [file|wcw]
InprocConptyProto probe <command line>
```

On this machine `mdmerge` isn't on PATH. Passing `/p:MdMergePath=<8.3 short path to Windows Kits\10\bin\10.0.26100.0\x64>\` fixes it.

`bench` launches the harness itself as the client (`write` mode). The client writes deterministic payloads equivalent to
`tools\bench\tbench.cs` `ascii`/`sgr`, in 64 KiB `WriteFile` (or `WriteConsoleW`) calls. The harness then prints one
JSON line with wall time, MiB/s, harness ("terminal") CPU, conhost CPU, and a hash of the final buffer text.

## Results

Measured 2026-11-11 on a 16-vCPU AMD EPYC 7763 host. The build was Release x64, with OpenConsole.exe taken from `wt3-portable`.
I ran 3 repetitions while the machine was otherwise idle; the tables show medians. CPU comes from `GetProcessTimes`, which has
about 15.6 ms granularity. "Total CPU" is the harness (Terminal side) plus conhost, and excludes the writer.

### Terminal sink (Terminal's VT parser + TextBuffer, no rendering)

| Workload | Path | MiB/s (wall) | Terminal-side CPU ms/MiB | conhost CPU ms/MiB | **Total CPU ms/MiB** |
|---|---|---:|---:|---:|---:|
| ascii 64 MiB, WriteFile | conpty | 84 | 5.8 | 10.5 | **16.4** |
| ascii 64 MiB, WriteFile | inproc | **135 (+61%)** | 5.9 | 0 | **5.9 (−64%)** |
| ascii 64 MiB, WriteConsoleW | conpty | 69 | 6.8 | 10.3 | **17.1** |
| ascii 64 MiB, WriteConsoleW | inproc | **106 (+54%)** | 7.1 | 0 | **7.1 (−59%)** |
| sgr 32 MiB, WriteFile | conpty | 32 (35 over the data window) | 23.4 | 22.5 | **45.9** |
| sgr 32 MiB, WriteFile | inproc | 33 (43 over the data window, +23%) | 23.0 | 0 | **23.0 (−50%)** |

The final buffer-text hash is **identical** between the two paths for every run (ascii `5fe5394d720278d9`, sgr
`79d031372e5e2a77`). The in-process path produces the same screen.

In the sgr inproc case, wall MiB/s is bounded by the single parse thread and by the writer process: the writer spends about
200 ms building the payload before its first write, and that time is included in the wall figure. The "data window"
figure is the time from the first byte to the last byte received.

### Null sink (transport cost only: the Terminal side discards the bytes)

| Workload | conpty | inproc |
|---|---|---|
| ascii 64 MiB | 89 MiB/s, 10.5 ms/MiB (all in conhost) | **430 MiB/s, 0.5 ms/MiB** |
| sgr 32 MiB | 35 MiB/s, 23.9 ms/MiB | **131 MiB/s (writer-bound), ~1 ms/MiB** |

### What this means

* Removing conhost removes **its whole parse-and-re-emit cost**: 10.5 ms/MiB for ascii and 22.5 ms/MiB for sgr. The cost of
  servicing condrv in-process is close to zero (about 0.5 ms/MiB). On this machine conhost was **50–64% of total CPU**, which is
  more than the ~36–37% measured in the VM baseline. The VM figure also includes rendering and the rest of Terminal, so it
  is a better estimate of the share in the real app.
* Throughput rises 1.5–1.6× for plain text, where the conhost hop was the bottleneck. For SGR-heavy output it rises only
  about 1.2×, because Terminal's own parse then becomes the bottleneck. In-process, Terminal's parser is now the single
  limiting stage. ConPTY no longer caps it.
* The Terminal-side CPU is the same on both paths. Feeding it straight from condrv costs nothing extra compared with reading the pipe.

## Console API coverage probe (`probe`)

| Client | Result | APIs it used |
|---|---|---|
| `cmd /c dir`, `cmd /c ver` | ✅ correct output in Terminal's buffer | GetConsoleCP/Mode/LangId/Title, GetConsoleScreenBufferInfo, SetConsoleMode, WriteConsole |
| `powershell.exe` 5.1 (`Write-Host -ForegroundColor`) | ❌ fails with "Incorrect function … setting character attributes" | **SetConsoleTextAttribute** (missing), **GetCurrentConsoleFont** (missing), plus ~120 Get* calls |
| benchmark writer (WriteFile/WriteConsoleW) | ✅ | raw-write / WriteConsole |

The prototype implements only:
- connect and disconnect
- create and close object
- raw write (and raw read, which returns EOF)
- WriteConsole
- Get/SetConsoleMode, Get/SetConsoleCP, GetConsoleLangId, GetNumberOfInputEvents
- GetConsoleScreenBufferInfo (fake values), GetConsoleCursorInfo, GetLargestConsoleWindowSize
- GetConsoleWindow (returns NULL)
- Get/SetConsoleTitle, GetConsoleProcessList, GetConsoleDisplayMode

**Missing, roughly in the order real apps will hit them:**

1. **Input.** ReadConsole (cooked line input with echo, history, aliases, popups), ReadConsoleInput/PeekConsoleInput, and
   WriteConsoleInput. Also the Terminal key-events → INPUT_RECORD path and Ctrl+C/Ctrl+Break (GenerateConsoleCtrlEvent).
   CtrlRoutine injection needs a process handle per client, which a server can only get through the undocumented
   condrv/`ConsoleControl` path that conhost uses. Without input, any interactive shell fails.
2. **Legacy screen-buffer APIs.** SetConsoleTextAttribute, SetConsoleCursorPosition, FillConsoleOutput*,
   ScrollConsoleScreenBuffer, Read/WriteConsoleOutput(String|Attribute|Character), Set/GetConsoleScreenBufferInfo(Ex),
   SetConsoleWindowInfo, and SetConsoleScreenBufferSize. All of them need a Win32-console-semantics view over Terminal's
   TextBuffer: a viewport, legacy attributes, and the color table. PowerShell 5.1, many CLIs, and TUI libraries depend on these.
3. **Alternate screen buffers.** CreateConsoleScreenBuffer and SetConsoleActiveScreenBuffer; the prototype aliases them to the main buffer.
4. **Processed-output semantics** for non-VT clients. Disabling VT processing, ENABLE_WRAP_AT_EOL_OUTPUT, and
   DISABLE_NEWLINE_AUTO_RETURN are not honored; everything goes through Terminal's VT parser as-is. Code pages other than
   UTF-8 for `WriteFile`/WriteConsoleA, and DBCS, are not supported.
5. **Lifecycle.** Multiple clients, attach and detach, process groups for Ctrl events, the "last client exits" close
   semantics, handle inheritance into grandchildren, and `\Reference` handoff are missing. So are the defterm handoff
   (`IConsoleHandoff`/`ITerminalHandoff`) and resize (the window size reported to clients).
6. Aliases, history, fonts, mode flags such as QuickEdit/InsertMode, and console title notifications back to the tab.

## Feasibility and productization estimate

**Feasible: yes.** A Terminal-side process can serve condrv directly. A client launched with a normal
`PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE` attaches to it transparently, and output lands in Terminal's buffer byte-identical to
the ConPTY path, with 50–64% less CPU for the pipeline and 1.2–1.6× throughput.

**Productizing it means doing spec steps 2–3 of `#13000 - In-process ConPTY`**, not growing this prototype. conhost's
`src/host` already implements every missing API above against `SCREEN_INFORMATION`/`TextBuffer`. The work is to make that
code drive Terminal's buffer, which needs:

| Work item | Rough size (1 experienced dev) |
|---|---|
| Move the Console API implementation (`ApiRoutines`, `_stream`, cooked read, input buffer, `getset`) out of host-global state (`ServiceLocator`/`CONSOLE_INFORMATION`) into a per-session object | 4–8 weeks |
| Make `src/server` (IoSorter/ApiSorter/ApiDispatchers/DeviceComm) a library hosted by Terminal, one condrv server per tab, with locking against Terminal's ticket lock | 2–3 weeks |
| Map the legacy screen-buffer APIs (attributes, viewport, color table, alt buffers) onto `Terminal`'s TextBuffer and Viewport; resize and scrollback semantics | 3–5 weeks |
| Input: Terminal key/mouse events → INPUT_RECORD queue, cooked read, Ctrl+C/Break and process groups, focus events | 3–4 weeks |
| Lifecycle: multi-client, close semantics, defterm handoff (`ITerminalHandoff`), elevation, crash isolation (a misbehaving client or a server bug now takes down the whole Terminal process instead of one conhost) | 2–4 weeks |
| Compatibility: run the ConPTY/host test suites against the new host, plus PowerShell/cmd/WSL/vim/tmux/ssh validation | 3–4 weeks |

**Total: roughly 4–6 engineer-months** to reach parity with today's ConPTY. Most of that is the step 2 refactor of `src/host`.
The quick win of skipping conhost for output-only fast paths isn't viable alone, because a session must support every API
from its first call.

**Risks:**
- Condrv is an undocumented, non-public kernel interface. It is stable in practice, but Windows owns it.
- Losing the process boundary: a hang or crash in console-API handling becomes a Terminal crash, and today's ConPTY isolation of hostile clients goes away.
- Inbox ConPTY (`CreatePseudoConsole`) users won't benefit, because only the Terminal app gets the speedup.

## Caveats

- Rendering is excluded on both paths (DummyRenderer). In the real app, rendering and UI-thread work dilute the relative gain.
  The VM baseline puts ConPTY at ~36–37% of total CPU, which is a reasonable upper bound for the end-to-end saving.
- The harness runs the condrv loop and Terminal::Write on the same thread. A product would likely keep a separate I/O thread.
- Single client and single tab only. This prototype is not secure or robust (no access checks, fixed object IDs) and must not ship.
