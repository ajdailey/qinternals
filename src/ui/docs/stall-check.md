# Stall check

Every `GuiTest` test fails on a stall, so window creation and every switch task are timed; the
failure names each stalled task with its spans. Each test records its longest UI task's counted time as the XML
property `longest_ui_task_ms`. With `QI_GUI_WATCHDOG=1` the fixture also runs a `DispatchWatchdog`,
and the failure prints the UI thread's stack captured during the stall.

In the gate's traced GUI lane, GPU waits do not count against the limit. With
`QI_GUI_STALLS=<file>`, which that lane sets, a test that plants no stall appends each stall to the
file (`stall_file.h`) instead of failing on it. The gate's `gui-stalls` step
(`scripts/gui_stalls.py`) then subtracts the UI thread's off-CPU time in GPU waits outside the
stall's left-out spans, fails a stall still over 100 ms, and prints each stall's GPU wait time by
form. A wait counts as one when its blocking stack holds the first frame
inside the second, whatever it blocks on:

| Form | Blocking frame | Under | Seen in |
|---|---|---|---|
| allocation fence wait | `VIDMM_GLOBAL::WaitForFences` | `DxgkCddCreateAllocation` | A window open: the DWM redirection bitmap's allocation |
| flush | `VidSchFlushDevice` | `DxgkCddSyncGPUAccess` | A theme switch: comctl32's scroll-bar fade `BitBlt` under `SetWindowTheme`, a GDI copy waiting for queued GPU work |
| GDI sync lock | `DxgkpCddSyncGPUAccess` | `DxgkCddSyncGPUAccess` | A window open: the list's buffered paint, a GDI copy waiting for a lock of the graphics kernel |

A lock wait (`ExpWaitForResource`, `EngAcquireSemaphore*`, `EnterCrit*`, `ExfAcquirePushLock*`)
or a surface wait (`CStagingPool::GetGdiSurface`, or a frame of the forms above) in none of these
forms counts in part by the thread that ended it (`scripts/gui_stalls_chain.py`): the readier of
the `ReadyThread` row readying the UI thread between the wait's start and its switch-in, both
included. The row's stack is the releasing stack. Any other wait counts against the limit. Only the
wait up to the release counts; the time from the release to the switch-in stays in the remainder.
A readier's own wait counts only when it ends at or before the release.

| Form | Subtracted part | Seen in |
|---|---|---|
| chained `<form>` | The overlap of the readier's waits in one of the forms above | A process watch: conhost's GDI copy in `CStagingPool::GetGdiSurface` |
| system graphics | The rest, when the readier is another process's thread releasing from graphics work | A window open: the GDI semaphore under `GreLockVisRgn` in `SetWindowPos`, released by DWM's composition thread |
| GPU completion (DPC) | The wait, when a DPC releases it from the graphics kernel or a display miniport | Not yet in a gate trace |

Graphics work is decided by the innermost releasing frame that is either:

- a graphics frame: any frame in `dxgkrnl`, `dxgmms*`, `cdd`, `dwm.exe`, `dwmcore`, `udwm`,
  `dwmredir`, `dwmghost` or `dwminit` (not `dwmapi`), or a `win32k*` function whose name, or the
  part after a `::`, starts `Gre`, `Eng`, `Dxgk`, `NtGdi`, `Sprite`, `Compositor` or `Redirect`
  (the GDI and DirectX path, so a GDI semaphore release under a USER call is graphics work);
- a USER frame, which decides against: a `win32k*` function matching `NtUser*`, `xxx*`, `zzz*` or
  `RawInputThread`, so a USER lock release from a message queue or input call is not graphics work.

A DPC's row names the interrupted thread. A row with `InDPC` set, or with `KiRetireDpcList`,
`KiExecuteAllDpcs` or `KiInterruptDispatch*` on its stack, is a DPC, classified only by the frames
above the dispatcher frame: a frame in `dxgkrnl`, `dxgmms1`, `dxgmms2`, `cdd` or a display
miniport is a GPU completion. Any other DPC, and one with no dispatcher frame on its stack
(`DPC, stack not separable`), counts against the limit.

The rest of the wait counts against the limit when:

- the wait has no `ReadyThread` row, or several;
- it overlaps a wait of another process's readier, before the release, that is blocked on the
  test process: that overlap counts, and only the rest is classified. The readier's wait is
  blocked when it has no `ReadyThread` row or several, when a thread of the test process readied
  it, or when a thread the chain did not follow readied it and that thread's own waits (any kind)
  are blocked in turn or lie past three readiers in all. A wait a DPC readied is not blocked;
- the readier is a thread of the test process, or releases outside graphics work, and was in no
  lock wait;
- with events dropped (`--dropped` above 0) or `--dropped` absent, for every wait: only the forms
  on the UI thread's own stack count.

A readier that was off CPU in a lock wait has the rest inside its longest such wait classified by
that wait's readier, at most three readiers in all. A readier of the test process on such a hop ends
the chain (a cycle). A failing stall prints its longest wait's readiers and why the wait was not
subtracted. A stall that passes only through these parts keeps its trace and dump.

Each test in that lane first sleeps 30 ms on the UI thread (the clock mark), which places its
steady-clock times in trace time.
