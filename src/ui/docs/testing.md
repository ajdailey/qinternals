# Testing

The GUI test fixture of [`ui`](../README.md), its checks and what each test guards.

The executables and their lanes are in [the README](../README.md#testing).

`GuiTest` builds an `App` over the real shell services in a temporary portable folder with a fake
launcher, the real process service over mock processes (`MockSystem`, with one disk and one hardware
adapter, whose ambient timer a test starts when it needs one), the real network service
(`CountingNetwork`, which counts the calls a hidden tab must not make and, after
`RecordArrangements`, keeps each arrangement's rows), the real counters services over scripted
sources that start no session (`CountingCounters`, `CountingDiskCounters`: elevated as
`set_elevated` says, one event per session, the starts and each list's `Count` calls counted), and
an `Enricher` over fake files (`FakeFiles`), so no test asks a certificate server. It runs `ProbeUi`
on an I/O worker and opens the window from a dispatched task, both as `RunProgram` does, and pumps
until the controls have their accessible names and the window holds icons of its DPI's side.

Every `GuiTest` test runs under `ModalStackingCheck`: a `WH_CALLWNDPROCRET` hook on the UI thread
records, inside the show, a top-level window shown while a modal is visible and not owned by an
innermost one, and at the end a visible disabled window with no visible, enabled window it owns.

## Stall check

Every `GuiTest` test fails on a UI task over 100 ms, so window creation and every switch task are
timed; the failure names each stalled task with its spans. Each test records its longest UI task's
counted time as the XML property `longest_ui_task_ms`. With `QI_GUI_WATCHDOG=1` the fixture also
runs a `DispatchWatchdog`, and the failure prints the UI thread's stack captured during the stall.

In the gate's traced GUI lane, GPU waits do not count against the limit. With
`QI_GUI_STALLS=<file>`, which that lane sets, a test that plants no stall appends each stall to the
file (`stall_file.h`) instead of failing on it. The gate's `gui-stalls` step
(`scripts/gui_stalls.py`) then subtracts the UI thread's GPU waits outside the stall's left-out
spans and fails a stall still over 100 ms:

| Subtracted | When |
|---|---|
| The whole wait | Its blocking stack is a GPU allocation, a flush of queued GPU work, or a lock of the graphics kernel |
| The part of a lock or surface wait up to its release | The thread that ended it was itself in a GPU wait ("chained"), is another process's thread releasing from graphics work ("system graphics"), or a DPC of the graphics kernel released it ("GPU completion") |

Any other wait counts, and so does one the test process itself held up. With events dropped from the
trace, only the first row applies. The frames of each form and the rules that follow a releasing
thread are in the doc comment of `scripts/gui_stalls_chain.py`. A failing stall prints its longest
wait's releasing threads and why the wait was not subtracted.

## GDI and USER counts

A count test calls `SettleGdi` (`gdi_settle.h`) before its guard and before the reading it asserts:
it pumps until, for 5 s, the GDI count has not changed, nothing has painted and no button has
received a message, at most three times. A stable count alone is not enough: uxtheme caches the DCs
and bitmaps of buffered paints, and a timer clears that cache later. `QI_GUI_SETTLE_HOLD_MS=<ms>`
sets the hold for a diagnostic run, and every settle then prints its text.

Hold the counts in a `CountsGuard`. `ExpectFlat` requires the GDI count back at its baseline, and
the USER count too, but for the GUI threads:

- +1 for each pool thread (`qi-cpu-`, `qi-io-`) that became a GUI thread since the guard, which it
  does at its first `PostMessageW`. A dedicated or terminable `qi-` thread is not excused: one
  started per switch would otherwise hide a USER leak.
- -1 for each GUI thread of the system that ended.

A count failure names the threads of each kind. In the traced GUI lane a count that moved also goes
to the stall file, and `gui-stalls` lists each object whose ownership by the test process changed.

## Pixel checks

Pixel checks read `CapturedWindow`: the pending paints run, then `BitBlt` copies the window DC, so
the check reads what `WM_NCPAINT` and `WM_PAINT` drew. Do not use `PrintWindow` with
`PW_RENDERFULLCONTENT`: it returned a black bitmap in the test process (measured on build 26300).

## Tests

A test class is named for the page, dialog or mechanism it covers. The tab tests run over the real
handle, module and endpoint services, and `SignaturesTest` over fake files. `ItemTextTest` and
`HeaderTextTest` are in `qi_ui_test`, the default lane. `IconSwapsTest` is disabled: run it by name
to print the GDI and USER counts after each of ten icon swaps.
