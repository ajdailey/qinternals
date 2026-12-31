# Sessions

`CaptureSessions` of [`capture`](../README.md): both ETW sessions, their start, stop and states.

| Session | Consumer | Sources |
|---|---|---|
| `QInternals-capture-<pid>-<create time>`, real time | `qi-etw-manifest` | `Microsoft-Windows-Kernel-File` (keywords 0x10-0x800, file name rundown), `-Registry` (every keyword), both with the stacks of the events that make a row; `-Process` (process, thread, image); `-Network` (every keyword); verbose level |
| `QInternals-kernel-<pid>-<create time>`, system logger | `qi-etw-kernel` | `PROCESS`, `IMAGE_LOAD`, `REGISTRY`, `VAMAP`, `DISK_FILE_IO`, `FILE_IO_INIT`; with the costly option the minifilter callbacks |
| `QInternals-keys-<pid>-<create time>`, system logger, at each start only | `qi-etw-keys` | `REGISTRY`: the names of the key control blocks in use, which Windows lists at the session's stop ([key rundown](open-files-and-keys.md#key-rundown)) |

`CaptureOptions` sets stacks (on by default), the buffers and the flush timer of both sessions, and
each channel's limits. `capture_specs.h` has the reason for each classic flag. `IMAGE_LOAD` records
make no row: `Microsoft-Windows-Kernel-Process` reports images too, but only from the start of its
provider.

`CaptureOptions::filter_operations`, the costly option, is off by default. It enables the minifilter
callbacks ([native](../../native/docs/etw.md)), whose events give volume query and set and device
control operations and raise the kernel session's rate about twelvefold. The first start that asks
for it probes the call. A failure starts the capture without it, logs one WARN, and
`filter_rows().unavailable` (`CaptureView::filter`) has the reason.

`CaptureSessions::Start`, on a worker:

1. Under the session lock: enters `kStarting` with a new generation.
2. Without the lock: the elevation probe (`ERROR_ELEVATION_REQUIRED` without it) and the open files
   (up to 10 s). A `Stop`, the shutdown's stop or the destructor meanwhile returns at once and
   cancels the start, which then fails with `ERROR_CANCELLED` and starts no session.
3. Under the lock, while the state and generation are still its own: both sessions, both consumers,
   then the manifest providers, so the first buffers have a reader. A failed step stops the sessions
   and closes the traces at once.

`Stop`:

1. Under the lock: a capture still reading the open files is canceled, a stop in progress joined,
   and a running one goes through the steps below.
2. Without the lock: waits until each consumer has attached (`CaptureOptions::attach_bound`). A
   session stopped while `ProcessTrace` still attaches to it fails that call, and its buffered
   events are lost. Shutdown step 4 and the destructor do not wait.
3. Under the lock: stops both sessions, keeps the losses the stop calls return and enters
   `kStopping`.
4. Without the lock: waits for both consumers under one deadline (`CaptureOptions::stop_bound`).
5. Under the lock: closes both traces, which ends a consumer still running past the deadline,
   reports the losses (the WARNs) and enters `kStopped`.

`Stop` returns true when both consumers had drained (`etw::Consumer::Drained`) before their traces
were closed: each channel then holds every record delivered and its `TrailingGap` is final.

- False means a trace was closed first and the events still queued were dropped, or a trace failed:
  `drain_error()` holds that error. A shutdown closes both traces, so a `Stop` waiting then returns
  false.
- A session that another program stopped reads as drained, and `ended()` holds its end.

During step 4 `Start` fails at once with `ERROR_BUSY`, and a second `Stop` waits for the first and
returns its result.

The session calls of `Start`, `Stop` and `PollLosses` run under an `etw::SessionLock`
([etw](../../etw/README.md#session-lock)), never the open files, the open keys, the key rundown or
the consumer wait.

- Shutdown step 2 closes both traces through the consumer threads' stop tokens before step 4 stops
  the sessions, so a capture running at quit loses its last flush interval, and the losses that
  causes are not reported.
- Shutdown step 4 and the destructor wait up to 1 s for the lock, then stop both sessions by name
  and log one WARN. With the lock, they stop both sessions and close both traces at once, with no
  consumer wait and no loss report.
- A worker still inside `StartTraceW` when shutdown step 4 stops by name can create its session
  afterwards; the next start's `CleanStale` stops it.
  stops it.
- The destructor blocks up to 1 s: destroy `CaptureSessions` on a worker or after the shutdown.

| State | When |
|---|---|
| `kStopped` | Before a start, after `Stop`, after a failed start |
| `kStarting` | During `Start` |
| `kRunning` | `Start` returned success |
| `kEnded` | A consumer ended while starting or running; `ended()` holds its error. Only `Stop` leaves it |
| `kStopping` | `Stop` waits for the consumers |

A consumer's end moves the state on its own thread, by compare-and-swap from `kStarting` or
`kRunning`, so the state never reads running after it.
