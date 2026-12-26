# capture

The activity capture's sessions and decode: both capture sessions and their consumers, the
open-handle snapshot taken before them, one decoder per source into fixed-size `RawRecord`s, one
bounded single-producer queue per consumer, and the loss accounting. A core library over
[`etw`](../etw/README.md), [`snapshot`](../snapshot/README.md) and [`names`](../names/README.md).

## Public interface

| Header | Contents |
|---|---|
| `capture_sessions.h` | `CaptureSessions`, `CaptureState`, `CaptureBackend` (an `etw::SessionBackend` with the open objects and layouts), `MakeSystemCaptureBackend` |
| `capture_specs.h` | `CaptureOptions`, `ManifestSessionSpec`, `KernelSessionSpec`, the keywords and classic flags |
| `open_objects.h` | `OpenObjects`, `OpenObjectSource`, `MakeSystemOpenObjects` |
| `decoders.h` | `Decoder`, `ManifestDecoders`, `KernelDecoders`, the manifest provider GUIDs |
| `capture_sink.h` | `CaptureSink`, the consumer callback |
| `raw_record.h` | `RawRecord`, `Draft`, `Source`, `Operation`, `Part`, `record_flag` |
| `record_channel.h` | `RecordChannel`, `PartReader`, `ChannelLimits` |
| `spsc_queue.h`, `byte_ring.h` | `SpscQueue<T>`, `ByteRing` |
| `losses.h` | `LossCounts`, `LossTexts`, `LossWarnings` |

## Sessions

| Session | Consumer | Sources |
|---|---|---|
| `QInternals-capture-<pid>-<create time>`, real time | `qi-etw-manifest` | `Microsoft-Windows-Kernel-File` (keywords 0x10-0x800, file name rundown), `-Registry` (every keyword), both with stacks; `-Process` (process, thread, image); `-Network` (every keyword); verbose level |
| `QInternals-kernel-<pid>-<create time>`, system logger | `qi-etw-kernel` | `PROCESS`, `REGISTRY`, `VAMAP`, `DISK_FILE_IO`, `FILE_IO_INIT` |

`CaptureOptions` sets stacks (on by default), the buffers and the flush timer of both sessions,
and each channel's limits. The minifilter callback groups (the costly option) need an interface
the SDK does not define and are not enabled ([native](../native/docs/etw.md)).

`CaptureSessions::Start`, on a worker:

1. Under the session lock: enters `kStarting` with a new generation and drops the last capture's
   channels, open objects and losses.
2. Without the lock: the elevation probe (`ERROR_ACCESS_DENIED` without it) and the open-handle
   snapshot (up to 10 s). A `Stop`, the shutdown's stop or the destructor meanwhile returns at once
   and cancels the start, which then fails with `ERROR_CANCELLED` and starts no session, also when
   a later start has begun.
3. Under the lock, while the state and generation are still its own: both sessions, both consumers,
   then the manifest providers, so the first buffers have a reader. A failed step stops the sessions
   and closes the traces at once, and so does an exception that leaves `Start` (out of memory).

`Stop`:

1. Under the lock: stops both sessions (each consumer receives the last buffers, then
   `ProcessTrace` returns), keeps the losses the stop calls return and enters `kStopping`.
2. Without the lock: waits for both consumers under one deadline (`CaptureOptions::stop_bound`,
   5 s).
3. Under the lock: closes both traces, which ends a consumer still running past the deadline,
   reports the losses (the WARNs) and enters `kStopped`.

`Stop` returns true when both consumers had drained (`etw::Consumer::Drained`) before their traces
were closed: each channel then holds every record delivered and its `TrailingGap` is final. False
means a trace was closed first and its last buffers were discarded. A trace that failed also reads
as drained, so a caller must check `ended()` too: it holds a failure from before the stop began, and
nothing reports a later one. A `Stop` of a stopped capture
returns the last capture's result, so it stays false after a stop that timed out, and is false after
a failed start with a running consumer. Shutdown step 2 closes both traces, so a `Stop` waiting for
the consumers then, or after the shutdown of a running capture, returns false. Each consumer reports its end with
its capture's generation: an end after the stop began, or of an earlier capture, does not set
`ended()`. During step 2:

- `Start` fails at once with `ERROR_BUSY`; nothing queues.
- A second `Stop` runs no second sequence: it waits for the first and returns its result (false
  past the first one's deadline plus 1 s). `waiting_stops` counts such callers.
- `PollLosses` returns at once with the channels' counts and the losses the stop returned.

The session calls of `Start`, `Stop` and `PollLosses` run under an `etw::SessionLock`
([etw](../etw/README.md#session-lock)), never the snapshot or the consumer wait. Shutdown step 4 and
the destructor wait 1 s for it, then stop both sessions by name (`StopByName`) and log one WARN.
With the lock, they stop both sessions and close both traces at once, with no consumer wait and no
loss report; during a `Stop`'s step 2 they stop both sessions by name instead, and that `Stop`
closes its traces when its wait ends. Shutdown step 2 closes both traces through the consumer
threads' stop tokens before step 4 stops the sessions, so a capture running at quit loses its last
flush interval, and the losses that causes are not reported. The step holds the sessions weakly, so
a destroyed `CaptureSessions` frees its channels. A worker still inside `StartTraceW` when step 4
stops by name can create its session afterwards; the process then ends with that session running,
and the next start's `CleanStale` stops it. The destructor blocks up to 1 s: destroy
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

## Open-handle snapshot

`MakeSystemOpenObjects` reads the handle table (`snapshot::HandleSnapshotter`) and names each file
and key object once through `names::NameResolver` on the program's `qi-names` worker, keyed by
kernel object address, so the merge names operations on handles opened before the capture. A
standard user's table withholds object addresses: unelevated the table is empty with that reason
in `OpenObjects::incomplete`, as it is when a bound cuts it or the start's stop is requested.

## Records

Each decoder reads its fields by name through the event's TDH layout (`etw::PayloadReader`, every
read bounds-checked), except the FileIo map events, which have no schema and decode by
`etw::ReadMapFile`, and FileIo name events without a schema, which decode by `etw::ReadFileName`.
A missing layout, a missing required field or a cut payload fails the event (decode failed); an
event no later stage needs decodes to nothing. The record's time is the event's QPC time stamp;
its PID and thread are the header's unless the table says otherwise.

| Operation | Fields |
|---|---|
| `kFileCreate` | `irp`, `object` (file object), `key` (file key), `tid` (issuing thread), `info` (create options), `info2` (attributes), `value2` (share access); name: the path |
| `kFileRead`, `kFileWrite` | `irp`, `object`, `key`, `value` (byte offset), `size` |
| Other Kernel-File IRP operations | `irp`, `object`, `key`, `info` (information class); name: the directory pattern; detail: the delete, rename or link target |
| `kFileOperationEnd` | `irp`, `status`, `value` (extra information) |
| `kFileName`, `kFileNameDelete` | `key`, `object`; name |
| Kernel-Registry key and value operations | `status` (when the event has one), `object` (key object), `key` (base object), `info` (disposition, type or information class), `info2` (index), `size` (data size); name: relative or key name; detail: base or value name |
| `kRegKeyName`, `kKcbName` | `object` (key object or KCB); name |
| `kProcessStart` | `pid` (the new process), `info2` (parent PID); name: the image |
| `kProcessStop` | `pid`, `info2` (exit code) |
| `kThreadStart`, `kThreadStop` | `pid`, `value` (thread ID) |
| `kImageLoad` | `pid`, `key` (image base), `value` (size); name |
| Kernel-Network | `pid` (the payload's), `size`, `info` (source port high 16 bits, destination port low, host order); name: `saddr`, detail: `daddr` (4 or 16 bytes, `kIpv6`) |
| `kMapFile`, `kUnmapFile`, `kMapFileRundown` | `pid` (the payload's, the header's when 0), `object` (view base), `key` (file key), `value` (view size), `value2` (byte offset), `irp` (misc), `info` (opcode) |
| `kKernelFileName`, `kKernelFileNameDelete` | `object` (file object, or file key in a rundown); name |
| `kKernelFileCreate` | `irp`, `object`, `tid`, `info`, `info2`, `value2`; name: the open path |
| `kKernelFileOperation` | `irp`, `object`, `key`, `tid`, `info` (opcode) |
| `kKernelProcessStart`, `kKernelProcessRundown`, `kKernelProcessEnd` | `pid`, `info2` (parent PID), `key` (process key), `value` (exit status); name: the ANSI image name (`kAnsiName`); detail: the command line, cut at 1024 characters by the kernel |

A record's stack is the event's (`Part::kStack`), return addresses of `stack_frame_bytes` each,
innermost first; the session gives file and registry events one.

## Channels and losses

A `RecordChannel` is one consumer's records on their way to the merge: a `SpscQueue<RawRecord>`
beside a `ByteRing` of their parts. The consumer thread produces; the merge consumes through
`TryPop`, which frees a record's parts once its visit returns. Records leave in the order the
consumer decoded them. The consumer never waits: a record with no queue slot or no room for its
parts is counted Dropped, and the next record stored carries the run's count in `dropped_before`,
one marker per gap at its position; a run past `UINT32_MAX` saturates the marker while `dropped`
stays exact. `TrailingGap` holds a run no record ended.

| Reason | Counter | Marker |
|---|---|---|
| Queue or byte ring full | `dropped`, `gaps` | `dropped_before` on the next record stored |
| Decoder refused the event | `decode_failed`, first error kept | - |
| Parts past `max_record_bytes` | `oversized` | - |
| A decoder threw | `decoder_threw`, first text kept | - |
| The session lost events or buffers | `events_lost`, `buffers_lost` (`ControlTraceW` query, then the stop) | - |

`CaptureSessions::PollLosses` sums both channels and both sessions and logs one WARN per reason per
capture (`LossWarnings`), the first time its count is above 0. `Stop` reports once more after its
consumer wait, with the losses the stop calls returned, which include what was lost after the last
query; the shutdown's stop does not report. `PollLosses` returns those counts until the next start.
No line is logged per event.

## Bounds

| Bound | Value | Past it |
|---|---|---|
| Records per channel | 262,144 (32 MiB), provisional until the event rates are measured | Dropped, with a gap marker |
| Parts per channel | 32 MiB, provisional | Dropped, with a gap marker |
| Parts per record | 128 KiB | Counted oversized, not stored |
| Open-handle snapshot | 262,144 objects, 10 s | The rest unnamed; `incomplete` says why |
| Consumer wait at stop | 5 s for both consumers (`stop_bound`), without the session lock | The trace is closed, the trailing gap unknown; the thread is joined at shutdown |
| Session lock at shutdown step 4 | 1 s | Both sessions stopped by name, one WARN |
| Session buffers | 1 MiB, 64 to 1024 (64 MiB to 1 GiB of nonpaged pool per session), flush 1 s, provisional | The session counts lost events |

## Fuzz target

`fuzz/etw_payload` describes a source, a layout and a payload in its input
(`etw_payload_input.h`) and runs `etw::PayloadReader`, `etw::ReadMapFile`, `etw::ReadFileName`,
`etw::ReadImage`, the Kernel-Network counters decoder and the source's capture decoder over them.
The committed corpus holds the eight Kernel-Network data events; `FuzzCorpusTest` generates one seed
per classic event shape the kernel decoder reads, and one Image event, into
`fuzz-seeds/etw_payload` under the preset's build directory, so parallel x64 and ARM64 runs write apart; the gate's fuzz step adds each preset's
seeds to the corpus.

## Testing

| Test | Covers |
|---|---|
| `SpscQueueTest` | Full and empty; one producer and one consumer on `Workers` threads at capacities 1 to 65,536, order kept, the seed printed; below capacity the producer never meets a full queue |
| `RecordChannelTest` | A two-record queue: Dropped equals produced minus queued, one marker per gap with its count, the trailing gap, sequences; a full byte ring drops alike; parts across the ring's wrap; each loss reason apart |
| `LossWarningsTest` | One WARN per reason per capture whatever the counts do after |
| `ManifestDecodersTest`, `KernelDecoderTest` | Synthetic events for every operation each decoder reads, manifest and classic; cut payloads, missing fields and versions without a schema fail; other ids decode to nothing without a schema lookup |
| `CaptureSinkTest` | A record with its stack, a refusal counted, a throw counted and the next event decoded, another provider ignored |
| `CaptureSessionsTest` | Over a fake backend: the start order and threads; the stop order (sessions, then traces), the stop's own end not kept, `Stop` twice; during the open-handle snapshot a `Stop` returning at once and canceling the start, a second start keeping its capture, also when the first snapshot ends during the second's, a quit; a second start refused, unelevated, a failed second session, a consumer that ends (`kEnded` until `Stop`) |
| `CaptureStopTest` | Over the same backend: two consumers that outlive the stop sharing one deadline, and the later `Stop` still false, also after a failed start and when the shutdown closed the traces; during the consumer wait a `Start` refused at once, a second `Stop` sharing the first's sequence and either result, the destructor's stop by name at once; the losses taken from the stop, reported by the user's stop, kept until the next start, and not reported by the shutdown's; a session that fails to stop stopped by name |
| `FuzzCorpusTest` | The committed seeds to their Kernel-Network events; the classic seeds to their operations, the Image seed to its fields |
| `CaptureAdminTest` (`admin`, `qi_capture_admin_test`) | Both sessions deliver a file write in a temp directory, a value set under the test's HKCU key, a child process and loopback UDP, file and registry records with stacks; the open-handle snapshot names a file and a key opened before the start; no session after `Stop`, the destructor and the shutdown; a quit while a start holds the lock stops both sessions by name in a child process. Each ends with no `qi-` thread after the shutdown. The delivery test warms up without a capture (sockets, a child process, the snapshot, an ETW session with its consumer), printing the handles each part leaves by object type, then captures three times, the second a restart of the first's object. It prints the handles the first capture leaves by object type, whose cause is not known, and expects none from the second and third, and no consumer thread after each |
