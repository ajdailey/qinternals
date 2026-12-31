# Sessions

`CaptureSessions` of [`capture`](../README.md): both ETW sessions, their start, stop and states.

| Session | Consumer | Sources |
|---|---|---|
| `QInternals-capture-<pid>-<create time>`, real time | `qi-etw-manifest` | `Microsoft-Windows-Kernel-File` (keywords 0x10-0x800, file name rundown), `-Registry` (every keyword), both with the stacks of the events that make a row; `-Process` (process, thread, image); `-Network` (every keyword); verbose level |
| `QInternals-kernel-<pid>-<create time>`, system logger | `qi-etw-kernel` | `PROCESS`, `IMAGE_LOAD`, `REGISTRY`, `VAMAP`, `DISK_FILE_IO`, `FILE_IO_INIT`; with the costly option the minifilter callbacks |
| `QInternals-keys-<pid>-<create time>`, system logger, at each start only | `qi-etw-keys` | `REGISTRY`: the names of the key control blocks in use, which Windows lists at the session's stop ([key rundown](open-files-and-keys.md#key-rundown)) |

`CaptureOptions` sets stacks (on by default), the buffers and the flush timer of both sessions, and
each channel's limits. `DISK_FILE_IO` gives the file key names (opcodes 32 and 35). Microsoft
documents it as needing `DISK_IO`; measured on 26300, the names come without it, and no row reads
the disk events, so `DISK_IO` stays off. `IMAGE_LOAD` gives the images loaded before the start and
each load and unload after it. They make no row: `Microsoft-Windows-Kernel-Process` reports them
too, but only from the start of its provider.

`CaptureOptions::filter_operations`, the costly option, is off by default. It enables the minifilter
callbacks ([native](../../native/docs/etw.md)), whose events gave volume query and set and device
control operations and raised the kernel session's mean rate about twelvefold on 26300. The first
start that asks for it probes the call. A failure starts the capture without it, logs one WARN, and
`filter_rows().unavailable` (`CaptureView::filter`) reads "unavailable on this Windows build" with the
error, without another probe by that object.

`CaptureSessions::Start`, on a worker:

1. Under the session lock: enters `kStarting` with a new generation and drops the last capture's
   channels, open objects and losses.
2. Without the lock: the elevation probe (`ERROR_ELEVATION_REQUIRED` without it) and the open files
   (up to 10 s). A `Stop`, the shutdown's stop or the destructor meanwhile returns at once
   and cancels the start, which then fails with `ERROR_CANCELLED` and starts no session, also when
   a later start has begun.
3. Under the lock, while the state and generation are still its own: both sessions, both consumers,
   then the manifest providers, so the first buffers have a reader. A failed step stops the sessions
   and closes the traces at once, and so does an exception that leaves `Start` (out of memory).

`Stop`:

1. Under the lock: looks at the state. A capture still reading the open files is canceled, and
   a stop in progress joined. A running one, also one whose start held the lock until now, goes
   through the steps below.
2. Without the lock: waits until each consumer has had its first event, has ended, or called
   `ProcessTrace` 250 ms ago (`CaptureOptions::attach_bound`), at most half the stop bound. A session
   stopped while `ProcessTrace` still attaches to it fails that call with `ERROR_INVALID_PARAMETER`,
   and its buffered events are lost: measured on 26300 with no delay after the start, not from 5 ms
   on. Shutdown step 4 and the destructor do not wait. A consumer that fails so all the same reads as
   not drained.
3. Under the lock: stops both sessions (each consumer receives the last buffers, then
   `ProcessTrace` returns), keeps the losses the stop calls return and enters `kStopping`.
4. Without the lock: waits for both consumers under one deadline (`CaptureOptions::stop_bound`,
   10 s, from the call; `Capture` passes its own less 2.5 s).
5. Under the lock: closes both traces, which ends a consumer still running past the deadline,
   reports the losses (the WARNs) and enters `kStopped`.

`Stop` returns true when both consumers had drained (`etw::Consumer::Drained`) before their traces
were closed: each channel then holds every record delivered and its `TrailingGap` is final. False
means a trace was closed first and the events still queued were dropped, or a trace failed before or
during the drain: `drain_error()` holds that error. A session that another program stopped reads as
drained, and `ended()` holds its end. A `Stop` of a stopped capture
returns the last capture's result, so it stays false after a stop that timed out, and is false after
a failed start with a running consumer. Shutdown step 2 closes both traces, so a `Stop` waiting for
the consumers then, or after the shutdown of a running capture, returns false. Each consumer reports its end with
its capture's generation: an end after the stop began, or of an earlier capture, does not set
`ended()`. During step 4:

- `Start` fails at once with `ERROR_BUSY`; nothing queues.
- A second `Stop` runs no second sequence: it waits for the first and returns its result (false
  past the first one's deadline plus 1 s). `waiting_stops` counts such callers.
- `PollLosses` returns at once with the channels' counts and the losses the stop returned.

`ReleaseRecords` lets go of both channels and the open objects and keeps what the channels lost for
`PollLosses`. `Capture` calls it when nothing reads them any more.

The session calls of `Start`, `Stop` and `PollLosses` run under an `etw::SessionLock`
([etw](../../etw/README.md#session-lock)), never the open files, the open keys, the key rundown or
the consumer wait. Shutdown step 4 and the destructor wait up to 1 s for it, then stop both sessions
by name (`StopByName`) and log one WARN. Step 4's second is shared with the process's other sessions
(counters, rundown). With the lock, they stop both sessions and close both traces at once, with no
consumer wait and no loss report; during a `Stop`'s step 4 they stop both sessions by name instead,
and that `Stop` closes its traces when its wait ends. Shutdown step 2 closes both traces through the
consumer threads' stop tokens before step 4 stops the sessions, so a capture running at quit loses
its last flush interval, and the losses that causes are not reported. The step holds the sessions
weakly, so a destroyed `CaptureSessions` frees its channels. A worker still inside `StartTraceW`
when step 4 stops by name can create its session afterwards; the process then ends with that session
running, and the next start's `CleanStale` stops it. The destructor blocks up to 1 s: destroy
`CaptureSessions` on a worker or after the shutdown.

`capture_sessions.cpp` holds the start, `capture_stop.cpp` the stop sequence, a consumer's end and
the losses, over the state in `capture_shared.h`.

| State | When |
|---|---|
| `kStopped` | Before a start, after `Stop`, after a failed start |
| `kStarting` | During `Start` |
| `kRunning` | `Start` returned success |
| `kEnded` | A consumer ended while starting or running; `ended()` holds its error. Only `Stop` leaves it |
| `kStopping` | `Stop` waits for the consumers |

A consumer's end moves the state on its own thread, by compare-and-swap from `kStarting` or
`kRunning`, so the state never reads running after it. `Start` fails when it finds the state
moved.
