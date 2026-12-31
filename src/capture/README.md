# capture

The activity capture: both capture sessions and their consumers, the open files read before them and
the open registry keys read once they run, one decoder per source into fixed-size `RawRecord`s, one
bounded single-producer queue per consumer, the merge of both queues into displayed rows, the store
that holds them, the files it is saved to and read from, and the loss accounting. The merge and the
store are in [docs/merge.md](docs/merge.md). A core library over [`etw`](../etw/README.md),
[`snapshot`](../snapshot/README.md) and [`names`](../names/README.md).

## Public interface

| Header | Contents |
|---|---|
| `capture.h` | `Capture`, `CapturePhase`, `CaptureView`, `CaptureEnvironment`: the whole capture |
| `event_store.h`, `event.h` | `EventStore`, `StoreView`, `EventRow`, `StoreLimits`; `StoredEvent`, `EventKind`, `event_flag` |
| `event_text.h` | `OperationName`, `ResultText`, `PathText`, `DetailFields`, `MarkerText`: one list of words for the window, `qi` and CSV files, not localized |
| `csv_exporter.h` | `CsvExporter`, `CsvFormat`: a store view as a CSV file ([CSV export](#csv-export)) |
| `qic_writer.h`, `qic_reader.h`, `capture_file.h` | `QicWriter`, `QicReader`; `LoadedCapture`, `CaptureFacts`, `PathNames`: a store view as a capture file and back ([Capture files](#capture-files)) |
| `merge_counters.h` | `MergeCounters`, `MergeBytes` |
| `capture_sessions.h` | `CaptureSessions`, `CaptureState`, `CaptureBackend` (an `etw::SessionBackend` with the open files, keys and layouts; the key rundown starts its session through it), `MakeSystemCaptureBackend` |
| `capture_specs.h` | `CaptureOptions`, `ManifestSessionSpec`, `KernelSessionSpec`, the keywords and classic flags |
| `open_objects.h`, `known_process.h` | `OpenObjects`, `OpenKeys`, `KnownProcess`, `RunningCommandLine`, `OpenObjectSource`, `MakeSystemOpenObjects` |
| `key_block_names.h` | `KeyBlockNames`: the names a key rundown gives |
| `decoders.h` | `Decoder`, `ManifestDecoders`, `KernelDecoders`, the manifest provider GUIDs |
| `capture_sink.h`, `header_processes.h` | `CaptureSink`, the consumer callback; `HeaderProcesses`, its count of the processes that log the events |
| `raw_record.h` | `RawRecord`, `Draft`, `Source`, `Operation`, `Part`, `record_flag` |
| `record_channel.h` | `RecordChannel`, `PartReader`, `ChannelLimits` |
| `spsc_queue.h`, `byte_ring.h`, `unset_buffer.h` | `SpscQueue<T>`, `ByteRing`, `UnsetBuffer<T>` |
| `string_pool.h`, `append_table.h`, `hash_index.h`, `event_chunk.h`, `event_segment.h`, `stack_index.h` | The store's parts |
| `losses.h` | `LossCounts`, `LossTexts`, `LossWarnings` |

## Capture

`Capture` owns `CaptureSessions` and two `Dedicated` threads. `Start` and `Stop` block: call them
from a worker.

| Thread | Work | Ends |
|---|---|---|
| `qi-capture-merge` | Runs `detail::MergePump` turns, publishes a `CaptureView` every 100 ms; waits 25 ms when a turn leaves nothing to do | `Stop`, once everything is stored or its bound passed; shutdown step 2; the destructor |
| `qi-capture-flush` | `CaptureSessions::TryFlush` every 250 ms, `TryPollLosses` every fourth time | `Stop`; shutdown step 2; the destructor |

- `Stop` ends the flush, stops the sessions and waits for both consumers, then has the merge take
  what the channels hold, store the whole window and add the trailing gaps. `stop_bound` (10 s)
  covers all of it: the sessions get it less 2.5 s, and the merge stops storing 500 ms (at most a
  tenth of the bound) before its end, so that its thread ends in time. It returns true when every
  record delivered is stored; otherwise `CaptureView::reason` says what is missing, unless it has
  the reason the capture ended before the stop.
- `CaptureView::losses` has the losses polled while running, then those the stop returned.
- `Start` waits up to 1 s for the last run's threads to end, then fails with `ERROR_INVALID_STATE`.
- `Start` takes the [key rundown](#key-rundown) and reads the open registry keys after both threads
  run, so that the merge empties the
  channels meanwhile, and without a lock. The merge stores no row until 2 s after the read, at most
  6 s when no newer manifest record comes, and then polls the losses itself, or until a stop has
  drained ([docs/merge.md](docs/merge.md#names-of-the-open-keys)). A stop during the read ends it
  between two names and fails the start with `ERROR_CANCELLED`.
- `Stop` during a start cancels the start. A second `Stop` waits for the first and has its result.
- `TryFlush` and `TryPollLosses` take the session lock only when no call holds it, and skip that turn
  otherwise, so they never queue before a stop. A stop, `PollLosses` or shutdown step 4 can wait for
  one flush of both sessions in progress. A flush that fails logs one WARN per capture.
- A merge that throws (out of memory) logs an ERROR, stops the sessions and leaves `kFailed`. One
  that throws before `Start` returns ends the read of the open keys, fails that start with
  `ERROR_OUTOFMEMORY` (`ERROR_INTERNAL_ERROR` for another exception) and leaves `kStopped`.
- `Clear` puts an empty store in place at the merge's next turn and advances the generation;
  `CaptureView::clearing` is set until then. Names, processes and `dropped` stay; rows of events
  before the call are left out. A `Clear` after the merge's last turn takes effect when its thread
  ends. A stop whose merge does not end in time does a pending `Clear` itself, and a `Clear` of a
  stopped capture is done at once.
- The store that a start or a `Clear` replaces is freed on the I/O pool (`capture release`), outside
  the capture's lock. A `CaptureView` or `StoreView` holds its store too: the last holder frees up
  to the store's limit, so release an old one on a worker.
- The channels and the open objects are freed when the merge's thread ends, or when a start fails.
  Their losses stay in the sessions and the view.
- `CaptureView::retained` has the store's bytes, `merge_bytes` the capture's others ("Bounds").

| `CapturePhase` | When |
|---|---|
| `kStopped` | Before a start, after a stop, a failed start or the shutdown |
| `kStarting`, `kRunning`, `kStopping` | During `Start`; after it; during `Stop` |
| `kEnded` | A session ended by itself. `Stop` leaves it |
| `kFailed` | The merge failed. `Stop` or `Start` leaves it |

One `MergePump` turn takes at most 8,192 records from each channel, takes the command lines read
since the last turn and stores at most 32,768 records, so the merge looks at the queues, the orders
and the clock between short pieces of work. While a channel is not empty, a turn stores nothing newer than the
last record taken from it.

A command line the kernel cut is read from its process, which can hold the read up. The merge
therefore asks `CommandLineReads` for it, an I/O task reads one after the other, each with 250 ms,
and a record that leaves the window before its answer keeps the cut one. A stop waits at most 500 ms
for the reads still out.

`CaptureView` is immutable. `view()` and `phase()` do not wait for either thread.

| Lock | Guards | Held across |
|---|---|---|
| `Capture::Shared::mutex` | The next view, the orders to the merge, the thread marks | No session call, store call or wait |
| `etw::SessionLock` | The session calls | One flush of both sessions, besides the calls below |

No thread takes one of the two while it holds the other. The store has no lock.

## Sessions

| Session | Consumer | Sources |
|---|---|---|
| `QInternals-capture-<pid>-<create time>`, real time | `qi-etw-manifest` | `Microsoft-Windows-Kernel-File` (keywords 0x10-0x800, file name rundown), `-Registry` (every keyword), both with the stacks of the events that make a row; `-Process` (process, thread, image); `-Network` (every keyword); verbose level |
| `QInternals-kernel-<pid>-<create time>`, system logger | `qi-etw-kernel` | `PROCESS`, `IMAGE_LOAD`, `REGISTRY`, `VAMAP`, `DISK_FILE_IO`, `FILE_IO_INIT`; with the costly option the minifilter callbacks |
| `QInternals-keys-<pid>-<create time>`, system logger, at each start only | `qi-etw-keys` | `REGISTRY`: the names of the key control blocks in use, which Windows lists at the session's stop ([key rundown](#key-rundown)) |

`CaptureOptions` sets stacks (on by default), the buffers and the flush timer of both sessions, and
each channel's limits. `DISK_FILE_IO` gives the file key names (opcodes 32 and 35). Microsoft
documents it as needing `DISK_IO`; measured on 26300, the names come without it, and no row reads
the disk events, so `DISK_IO` stays off. `IMAGE_LOAD` gives the images loaded before the start and
each load and unload after it. They make no row: `Microsoft-Windows-Kernel-Process` reports them
too, but only from the start of its provider.

`CaptureOptions::filter_operations`, the costly option, is off by default. It enables the minifilter
callbacks ([native](../native/docs/etw.md)), whose events gave volume query and set and device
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
([etw](../etw/README.md#session-lock)), never the open files, the open keys, the key rundown or the consumer wait.
Shutdown step 4 and the destructor wait up to 1 s for it, then stop both sessions by name
(`StopByName`) and log one WARN. Step 4's second is shared with the process's other sessions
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

## Open files and keys

`MakeSystemOpenObjects` reads the handle table (`snapshot::HandleSnapshotter`) and names each object
once through `names::NameResolver`, keyed by kernel object address, so the merge names operations on
handles opened before the capture. A standard user's table withholds object addresses: unelevated a
read is empty with that reason in `incomplete`, as it is when a bound cuts it or the start's stop is
requested.

| | `ReadFiles`: `OpenObjects` | `ReadKeys`: `OpenKeys` |
|---|---|---|
| When | Before the sessions | Once the providers are enabled and the merge runs |
| Name query | On the program's `qi-names` worker, 50 ms each: a handle with a synchronous read pending never answers. Those given up are counted (`given_up`, `CaptureView::open_names_given_up`) and logged once a start, with the handles left unnamed without a query (`not_queried`) | On the calling thread |
| Address | The listed handle's | That of QInternals' own duplicate |
| An address used again | The name can be that of a closed file, also in another folder or before the new file has a name ([rule](docs/merge.md#joins)) | Not possible: see below |

The system's backend adds the running processes with their images (`OpenObjects::processes`).

`ReadKeys` keeps the duplicate each name was read from, takes the time (`OpenKeys::time`), reads the
handle table again and looks up its own handles there (`detail::ObjectsOf`), then closes them. A key
with an open handle stays at its address, so each name and address belong together at that time,
whatever became of the listed handle. A key is named through the first of its handles, in any
process, that can be duplicated. One that only a protected process or System has open, which refuse
`PROCESS_DUP_HANDLE`, has no name here; `OpenKeys::refused` counts such keys, without those
closed during the read. Their control blocks can name them ([merge.md](docs/merge.md#names-from-control-blocks)). While the
duplicates are open, a registry hive with one of those keys cannot be unloaded.

The read's own registry operations have no row. A process that closes its last handle to a key
during the read has no row for that close.

## Key rundown

`detail::KeyRundown::Read` gives the names of the key control blocks in use, for the keys no handle
names. Windows lists them when a session with the `REGISTRY` flag stops, and the capture's own
kernel session stops at its end. `Start` runs it before `ReadKeys`:

1. `etw::RundownSession` ([etw](../etw/README.md#rundown-session)) starts the session, with 32 to
   128 buffers of 256 KiB, waits up to 1 s for its consumer's thread to call `ProcessTrace`, then up
   to 20 ms for an event, and stops it.
2. The events with opcodes 24 and 25 give block, time and name, on the consumer's thread.
3. A failed run, a loss (events, buffers, an `RT_LostEvent` event or one that does not decode) or a
   stop without its losses gives no name and one WARN. The capture goes on.

Measured on 26300: 4,747 to 5,219 names in five runs, and a start about 0.35 s longer at a light
load. The waits add at most 3.02 s, without names then: 1 s for the thread, 20 ms, and 2 s for the
consumer to drain.

## CSV export

`CsvExporter::Write` writes a `StoreView`, taken when the export starts, on a worker: the capture
goes on, and the view keeps the chunks it reads while the ring releases them. The file is UTF-8
without a byte order mark, with CRLF lines and each field through `AppendCsvField`
([common](../common/include/qi/common/csv.h)). `csv_exporter.h` lists the columns; their words are
fixed data, as `event_text.h`'s are.

- Every row's local time uses the one UTC offset the header states, so a change to or from daylight
  saving time during a capture does not repeat or skip an hour.
- NT paths and key names go through `CsvFormat::path_text`, `paths::PathMap::ToDisplay` in the
  programs. It is called once in a segment of the store for a path of the Path column, and again after
  the cache of paths was full, but for each row for a path in Detail. So after a drive letter
  changes during an export, a row can have the old letter in Path and the new one in Detail.
- `CsvRows` builds the text of a frame, a path and a process once for a segment, and a row from
  them.
- The rows go to a `native::ReplacingFile` in the target's folder, which replaces the target last. A
  target that cannot be replaced stays, and the file takes a free name beside it (`CsvFile::path`,
  [native](../native/README.md#files-and-folders)). When another program holds the finished file for
  5 s, or no name beside the target can be had, it keeps its temporary name (`CsvFile::held`).
  `Write` takes the file from its caller, or makes it at a path for this user, administrators and SYSTEM alone
  (`native::Readers::kUserAndAdministrators`). A stop request, looked at every 1,024 rows,
  before each MiB and before each try of a move, or a failed write leaves the target as it was and
  deletes the new file.
- For a loaded capture, `Write` keeps space free on the volume (`CsvSpaceLimits`, `csv_space.h`): 1 GiB,
  or 5% of a volume under 20 GiB. A file of up to 256 MiB is limited by the disk alone. A recording is
  written without these limits: its rows are in memory alone, and a refusal would lose them. The size has no limit of its own, since a full store with stacks can give a CSV
  file of many GiB. Both refusals are `ERROR_FILE_TOO_LARGE` with the sizes:
  - before the first byte, when half the estimated size does not fit. `EstimatedCsvBytes` builds the
    lines of at most 1,024 rows spread over the view, or 64 MiB of lines;
  - before each part, from the space free then (`native::ReplacingFile::Space`).

## Capture files

`QicWriter::Write` saves a `StoreView` as a `.qic` file, `QicReader::Load` reads one into a new
`StoreView` ([docs/qic-format.md](docs/qic-format.md)). `CsvExporter` and a view work on a loaded
capture as on a recorded one, and its CSV has the same bytes.

- The writer runs on a worker over a view taken when the save starts, as an export does, and puts the
  file in place in the same way (`QicFile::path`, `held`). It walks the rows once. A segment's tables
  hold what the rows of the view name, not what released rows named.
- The writer asks `PathNameSource` for the PC's path names at the start, and again for a device path
  that no drive covers, other than a network path (`\Device\Mup`, `\Device\LanmanRedirector`).
- The reader treats a file as hostile: it checks each offset, length, count, number and enumeration
  before use, allocates nothing by an unchecked length, and gives rows that name only what their
  segment has. It opens the file with `Sharing::kRead`.
- `HashIndex` mixes a random number of the process into each hash, so a file cannot choose keys that
  share a slot and make an export of it slow.
- `CaptureFacts::ended` tells a capture that ended by itself from one that was stopped, as
  `CaptureView::ended` does for a recording.
- Both look at their stop before each section, 1 MiB of content at most.

## Records

Each decoder reads its fields by name through the event's layout (`etw::PayloadReader`, every read
bounds-checked), built in for the kernel events ([etw](../etw/README.md#classic-kernel-events)) and
TDH's for the others, except the FileIo map events, which have no schema and decode by
`etw::ReadMapFile`, FileIo name events without a schema, which decode by `etw::ReadFileName`, and
Image events, which decode by `etw::ReadImage`.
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
| `kRegKeyName`, `kKcbName`, `kKcbNameDelete` | `object` (key object or KCB); name |
| `kKcbOperation` | `object` (KCB), `info` (the classic opcode of a key operation) |
| `kProcessStart` | `pid` (the new process), `info2` (parent PID), `value` (create time); name: the image |
| `kProcessStop` | `pid`, `info2` (exit code) |
| `kThreadStart`, `kThreadStop` | `pid`, `value` (thread ID) |
| `kImageLoad`, `kImageUnload` | `pid`, `key` (image base), `value` (size); name |
| Kernel-Network | `pid` (the payload's), `size`, `info` (source port high 16 bits, destination port low, host order); name: `saddr`, detail: `daddr` (4 or 16 bytes, `kIpv6`) |
| `kMapFile`, `kUnmapFile`, `kMapFileRundown` | `pid` (the payload's, the header's when 0), `object` (view base), `key` (file key), `value` (view size), `value2` (byte offset), `irp` (misc), `info` (opcode) |
| `kKernelFileName`, `kKernelFileNameDelete` | `object` (file object, or file key in a rundown); name |
| `kUserStack` | `pid`, `tid`; stack: the user part of the stack of the record with its match id |
| `kKernelFileCreate` | `irp`, `object`, `tid`, `info`, `info2`, `value2`; name: the open path |
| `kKernelFileOperation` | `irp`, `object`, `key`, `tid`, `info` (opcode) |
| `kFilterOperation` | `irp`, `object`, `key`, `tid`, `info` (IRP major function), `value` (the callback's address); the volume and device control functions only |
| `kKernelProcessStart`, `kKernelProcessRundown`, `kKernelProcessEnd` | `pid`, `info2` (parent PID), `key` (process key), `value` (exit status); name: the ANSI image name (`kAnsiName`); detail: the command line, cut by the kernel at 512 characters (measured on 20348) or 1024 (26100 and 26300; 19045 not measured) |
| `kKernelImageRundown`, `kKernelImageLoad`, `kKernelImageUnload` | An image loaded when the session started, a later load, an unload: `pid`, `key` (image base), `value` (size); name: the NT path. Other Image events decode to nothing |

A record's stack is the event's (`Part::kStack`), return addresses of 8 bytes each, innermost first.
Two rules keep the stacks that no row uses out of the manifest channel, where they would cut the
time its parts hold by a third:

- The session asks for the stacks of the events that make a row only (`MakesRow`, `FileStackEvents`,
  `RegistryStackEvents`). When Windows refuses that filter, the capture runs without it, with one
  WARN.
- `CaptureSink` drops the stack of a completion, name or path.

Windows can capture a stack in two parts, each in an event of its own ([native
etw.md](../native/docs/etw.md#stacks)). Both records then have `record_flag::kStackMatch` and the
8-byte match id in front of the addresses. The user part is a `kUserStack` record, which the merge
joins to the other ([docs/merge.md](docs/merge.md#stacks-in-two-parts)).

## Channels and losses

A `RecordChannel` is one consumer's records on their way to the merge: a `SpscQueue<RawRecord>`
beside a `ByteRing` of their parts. The consumer thread produces; the merge consumes through
`TryPop`, which frees a record's parts once its visit returns. Records leave in the order the
consumer decoded them. The consumer never waits: a record with no queue slot or no room for its
parts is counted Dropped, and the next record stored carries the run's count in `dropped_before`,
one marker per gap at its position; a run past `UINT32_MAX` saturates the marker while `dropped`
stays exact. `TrailingGap` holds a run no record ended.

Both buffers are allocated whole at the start and written first by the records that reach them, so a
page takes physical memory only then: an idle capture's channels stay small, and a busy one's fill
as its records pass, up to their whole size.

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

Windows sets the process and thread in an event's header; a provider writes those in its data.
`HeaderProcesses` compares them for the manifest session and drops nothing: a kernel provider can log
one process's event in another's context. `Stop` logs the counts at INFO, for each kind of event the
number logged by the process it names, by System or at idle, and by another. A process start names its
parent, a file operation its thread; registry events and names carry no process and are not counted.

## Bounds

| Bound | Value | Past it |
|---|---|---|
| Records, kernel channel | 1,048,576 (128 MiB): 4.5 s at 230,000 a second, provisional | Dropped, with a gap marker |
| Parts, kernel channel | 32 MiB: 24 s at 230,000 a second and 6 bytes a record, provisional | Dropped, with a gap marker |
| Records, manifest channel | 262,144 (32 MiB): 2.6 s at 100,000 a second, provisional | Dropped, with a gap marker |
| Parts, manifest channel | 64 MiB: 4.0 s at 100,000 a second and 165 bytes a record, provisional | Dropped, with a gap marker |
| Parts per record | 128 KiB | Counted oversized, not stored |
| Key rundown at a start | 1 s for its consumer's thread to run, 2 s for it to drain | No names from it, one WARN |
| Open files, and open keys | 262,144 objects, 256 MiB of names and 10 s for each of the two; 50 ms a file name query, one query an object, and 20 objects given up a process | The rest unnamed; `incomplete` says why, or `given_up` counts the queries and `not_queried` the handles after them |
| Consumer wait at stop | 7.5 s for both consumers (`stop_bound` less the merge's 2.5 s), without the session lock | The trace is closed, the trailing gap unknown; the thread is joined at shutdown |
| Reorder window | 2 s, at a start until up to 6 s after the read of the open keys; 1,048,576 records, 256 MiB of parts and joined texts | By time: placed late and counted (`late`). By size: the oldest stored early and counted (`early`) |
| Key opens and closes that leave the window before the open keys are read | 1,048,576 (16 MiB) | No open key is named |
| Name tables (file objects, file keys, key objects) | 524,288 names and 64 MiB of text each | The one unused longest goes, counted (`names_evicted`) |
| Registry operations to pair | 1,048,576 of both sessions | All that is known of the control blocks of key objects goes, counted (`names_evicted`) |
| Key objects with a control block | 524,288 | The same |
| Key control blocks | 262,144 names, 64 MiB of text | The name is refused, counted (`names_evicted`) |
| File renames | 16,384, 8 MiB of names; one object follows at most the last 256 of its file | The oldest goes, counted (`names_evicted`): objects opened before it keep the old name |
| Renames without a completion | 256, one a file key | The oldest goes, counted (`names_evicted`): its file keeps the old name |
| Threads in a filter pass | 4,096 | The one silent longest goes, counted (`filter_threads_evicted`): its operation in progress can have a second row |
| Command lines waiting to be read | 4,096; 250 ms a read, and a process whose read was given up not again for 60 s | Not read: the record keeps the cut text, marked `kCutCommandLine` and `kCutDetail` |
| Process instances | 65,536, 64 MiB of images and command lines | The one ended first goes, then the oldest, counted (`processes_evicted`) |
| Loaded modules, all processes | 262,144, 64 MiB of paths | The load is not kept, counted (`modules_refused`): its frames have no module |
| Event store | `StoreLimits::bytes`; by default an eighth of the physical memory, at most 1 GiB; at least 8 MiB | The oldest chunk is released, its rows counted `discarded` |
| Frames in a segment of the store | 1,048,576; its frame index at most 48 MiB | A new segment, whose index starts with room for as many frames while that takes at most a sixteenth of the store's bytes |
| Index of a segment's stack parts | A thirty-second of the store's bytes: 32 MiB at 1 GiB | It takes no more parts: a new one's frames are looked up one by one, a known one's still as a whole. The index counts toward the store's bytes and can end a segment earlier, so the store can hold fewer rows |
| Frames per stored stack, and per part of one | 256 | Cut |
| The two parts of a stack | The reorder window | The row keeps the kernel part, marked `kHalfStack` and counted (`half_stacks`); the user part is dropped, counted (`lone_stacks`) |
| Stored string | 65,535 characters | Cut |
| Texts a CSV export keeps of a segment | 32 MiB each of frames, paths and processes, 33 MiB of their indexes; 1 MiB a text | The cache is cleared and its texts are built again; a longer text is not kept |
| Tables of the segment being saved | About 30 bytes for each string, process, module and frame its rows name, computed: 30 MiB for the 1,048,576 frames of a full segment | Freed with the segment |
| A section of a capture file | 1 MiB uncompressed; three buffers of it while saving, two while loading | The writer starts another; the reader refuses the file |
| A capture file being loaded | `QicLimits`: 2 GiB of content, 2 GiB in memory as `StoreBytes` counts, 65,536 sections | `ERROR_FILE_TOO_LARGE`; for the sections `ERROR_FILE_CORRUPT` |
| Consumers attaching at a stop | 250 ms after each `ProcessTrace` call (`attach_bound`) | The session is stopped; a consumer that fails reads as not drained |
| Capture stop | `stop_bound` (10 s) for the consumers, the merge and its thread's end; a shutdown during it ends it at once | `Stop` returns false with the reason |
| Capture start after a stop | 1 s for the last run's threads | `Start` fails with `ERROR_INVALID_STATE` |
| Session lock at shutdown step 4 | 1 s, shared with the process's other sessions | Both sessions stopped by name, one WARN |
| Session buffers | 1 MiB, 64 to 1024 (64 MiB to 1 GiB of nonpaged pool per session), flush 1 s, provisional | The session counts lost events |

A manifest record's 165 bytes are computed from 26300's figures: a mean stack of 28 frames (226
bytes) for an operation, none for a completion, and one user part of a stack in 15 records. The
kernel channel's 6 bytes count the names, which few of its records have. Records and parts fill at
the same time only where the mean is higher: 256 bytes and 32.

The memory outside the store is bounded by about 1.5 GiB as counted, and the names of the open files
and keys, computed from the bounds above. `MergeBytes` counts entries and texts, not the heap's own
cost of each: a name's control block, string object and heap header, tens of MiB for each full name
table. `CaptureView::merge_bytes` has what is in use:

| `MergeBytes` | At most |
|---|---|
| `window` | 524 MiB: 204 MiB of slots, 256 MiB of parts, 64 MiB of indexes |
| `names` | 620 MiB: about 104 MiB a table, 10 MiB of renames; 102 MiB of control blocks, 108 MiB of key objects, 88 MiB of operations to pair; for the first seconds also 262,144 names of open keys |
| `processes` | 160 MiB, modules included |
| `filter_passes` | 1 MiB |
| `channels` | 256 MiB: 160 MiB kernel, 96 MiB manifest, allocated at the start, freed with the merge |
| `open_objects` | 262,144 names, freed with the merge |

Two parts of `names` come on top of its 620 MiB:

- About 640 bytes for each thread, operation and session with a registry event in the window. The
  bound of the operations is the only one: 640 MiB if each had a thread or operation of its own.
- 144 bytes for each open and close of a key in the window, at most 144 MiB. `MergeBytes` leaves
  them out.

A name that several entries share counts once for each. The window's slots, 1,024 to a block, are
freed as blocks empty, but for 32 blocks (6 MiB), while records stay held; its indexes shrink with
their entries.

## Fuzz targets

`fuzz/etw_payload` describes a source, a layout and a payload in its input
(`etw_payload_input.h`) and runs `etw::PayloadReader`, `etw::ReadMapFile`, `etw::ReadFileName`,
`etw::ReadImage`, the Kernel-Network and Kernel-Disk counters decoders and the source's capture
decoder over them. The committed corpus holds the eight Kernel-Network data events and the two
Kernel-Disk transfers; `FuzzCorpusTest` generates one seed
per classic event shape the kernel decoder reads into
`fuzz-seeds/etw_payload` under the preset's build directory, so parallel x64 and ARM64 runs write apart; the gate's fuzz step adds each preset's
seeds to the corpus.

`fuzz/qic_load` loads its input with `QicReader`, as it is and with the hashes corrected
(`Resealed`), so that a changed byte also reaches the checks behind the hashes, and writes what loads
as CSV with the names in the file. It checks that each row names only what its segment has and that
each line starts with a time from 1601 on. Three
changes in four are to the content of one section of a good file (`WithChangedSection`), the rest to
the file's bytes. The committed corpus holds a file with one row of each kind and what the fuzzer
found; `QicFuzzTest` replays it and generates compressed files, one of several segments and an empty
one into `fuzz-seeds/qic_load`.

## Testing

| Test | Covers |
|---|---|
| `SpscQueueTest` | Full and empty; one producer and one consumer on `Workers` threads at capacities 1 to 65,536, order kept, the seed printed; below capacity the producer never meets a full queue |
| `RecordChannelTest` | A two-record queue: Dropped equals produced minus queued, one marker per gap with its count, the trailing gap, sequences; a full byte ring drops alike; parts across the ring's wrap; each loss reason apart; an idle channel takes no physical memory beyond AddressSanitizer's shadow (skipped where the allocator writes to new memory) |
| `LossWarningsTest`, `LossCountsTest` | One WARN per reason per capture whatever the counts do after; the losses without a gap marker |
| `ManifestDecodersTest`, `KernelDecoderTest` | Synthetic events for every operation each decoder reads, manifest and classic; cut payloads, missing fields and versions without a schema fail; other ids decode to nothing without a schema lookup; of the Image events the start rundown, the loads and the unloads are read |
| `KernelLayoutsTest` | Each kernel event with a built-in layout decodes for both pointer sizes without a lookup |
| `HeaderProcessesTest` | Each kind of event compared by the process or thread its data names; an event that names none is not counted |
| `CaptureSinkTest` | A record with its stack, none for a record that makes no row, and the match id of a stack in two parts for both; a refusal counted, a throw counted and the next event decoded, another provider ignored; an event logged by another process than it names is kept and counted |
| `CaptureSessionsTest` | Over a fake backend: the start order and threads; the stop order (sessions, then traces), the stop's own end not kept, `Stop` twice; during the read of the open files a `Stop` returning at once and canceling the start, a second start keeping its capture, also when the first snapshot ends during the second's, a quit; a second start refused, unelevated, a failed second session, a consumer that ends (`kEnded` until `Stop`); one WARN for a kernel layout asked of Windows |
| `CaptureStopTest` | Over the same backend: a stop right after the start, and one during its session calls, that waits for the consumers to attach, one past the attach bound, and one whose consumer ended; two consumers that outlive the stop sharing one deadline, and the later `Stop` still false, also after a failed start and when the shutdown closed the traces; during the consumer wait a `Start` refused at once, a second `Stop` sharing the first's sequence and either result, the destructor's stop by name at once; the losses taken from the stop, reported by the user's stop, kept until the next start, and not reported by the shutdown's; a session that fails to stop stopped by name; a consumer that fails during the drain reads as not drained, its error kept until the next start |
| `CaptureStoreTest` | `Capture` over the same backend: a `Clear` during the merge's last turn, and one before and after a stop that the merge outlives; a replaced store freed on the I/O pool, not by the merge, `Clear` or `Start`; `merge_bytes` running and stopped; released channels freed with their losses kept; a stop that ends in its bound beside a merge that does not end, and beside one that runs out of time, in the queue or in the window's last rows, which tells the rows left out |
| `CaptureTest` | `Capture` over the same backend: both threads per start and none after a stop, the destructor and the shutdown; a start right after a stop; the sessions' losses in the view; the flushes; the costly option on, or unavailable after one probe; a stop during the snapshot, during a full queue (the queue's rows and the trailing gap), past its bound and beside another stop; a session that ends by itself; a merge that throws; `Clear` running and stopped |
| `MergeOrderTest`, `MergeFilesTest`, `MergeRegistryTest`, `MergeProcessTest`, `MergeImagesTest`, `MergeNetworkTest` | The merge over synthetic records ([docs/merge.md](docs/merge.md)): each join in both arrival orders, a reused IRP, file key, file object, key object and PID, equal times, late and early records, gaps, no join across a gap; partial registry paths marked; interleaved threads' filter passes; the images of the start's rundown in stacks and process names; an image load or unload both sessions report, or the kernel's alone; a listed image for rows before its record, and for the new process of a reused PID |
| `CaptureOpenKeysTest` | The open keys read after the providers are enabled; a stop during the read, a `Clear` during it, a merge and a read that fail; a key named in its row once the window passed and at a stop, and not after a loss, an ended session, a stop that did not drain or without a newer record; a close and an open that come 3 s late with the read's own events, or after the bound; both bounds of the wait under a full queue, and with the losses not readable; events dropped just before a stop; rows stored while a stop drains; the log line; the read's own operations without a row |
| `MergeContainersTest` | A process whose key by a host's name has a control block below `\REGISTRY\WC`, and those it started, as either session or the start's list tells: its keys have no name after their open, also in rows still held; keys below a certain name keep it, keys below one of its own have none whoever opens them; a copy asked for by its name, another process's key, the next process of its PID; a name read from the key; an evicted process, running or not; the count of marked processes |
| `MergeKeyBlocksTest`, `KeyBlocksTest` | Names from control blocks: rows before the operation that tells; one open or two agreeing operations; an open by a whole name, two candidates, two blocks; loops on one key and on two, and beside a change of the key; a reused object and a reused block; an open that comes late; a whole name kept, and counted when its block has another, but for a container's and one from before missing records of the manifest session; the last quarter of the window; a gap in each channel and records missing without a marker; the rundown with and without missing records; the bound of objects |
| `FrontListTest`, `KeyBlocksRetainedTest` | The list whose front goes as records leave the window, without moving the rest; the uses of one key address counted in the merge's memory until they pass |
| `OperationPairsTest`, `KeyEvidenceTest`, `BlockNamesTest` | The reach of a pair on both sides, two candidates either way, other threads and operations; a loop on one key, the edge of two, an event out of reach, more events than operations, the most events looked at; answers that share events; what is enough and what conflicts; a block's names over time, the rundown against events, a restart, the bounds |
| `KeyRundownTest` | The rundown over the fake backend: its names and its calls; each loss and a failure give none; a key named in the capture's rows; a loss without a marker, and the next key's block after it; the log's counts; a stop and a shutdown during it |
| `MergeOpenKeysTest` | The names of the open keys: none stored before they are settled; the read's name over an earlier open's, a whole one from the read's time on; a key closed or opened before the read; an open and a close after it winning, also when stored before the names came; no name before a gap ends, with a gap after the read, with records missing, from a read before the provider ran, from a failed read, or for a late record; the read's own records without a row |
| `OwnHandlesTest` | A name goes to the object of its own handle, not of the listed one; handles without a row or an address; the keys without a name that are still open |
| `MergeStacksTest` | A user part next to its operation, inside and past the window, before a late operation, across a gap, of a completion, and of two operations of one thread; one without its operation is counted and makes no row |
| `MergeCommandLineTest` | Command lines of the lengths each build cuts at, cut, whole and of a process that is gone; one read from its own process only; a terminator and half a surrogate pair at the cut |
| `CommandLineReadsTest`, `ReadBoundsTest` | Answers in the order asked, a read that throws, the most waiting, a wait that ends; the bounds of a read of the open files or keys |
| `MergeNamesTest`, `FileRenamesTest`, `UnconfirmedRenamesTest` | A rename seen through the file's other handles and not through a hard link's; a rename without its path or its completion; the name delete that a rename logs, also under another spelling; a name learned since the start over or beside the snapshot's; a reused and a deleted file key |
| `MergePumpTest` | What a turn takes and stores at most; no late row while one channel is behind; the open keys' names due once the window passed and a newer record came, and not before a trailing gap's marker came; a command line whose read does not return holding no row up |
| `MergeStackModulesTest` | The same addresses again after a module was loaded, unloaded or replaced there, in another process, after a reused PID, and as a half and a whole stack: each row has the modules of its process and time |
| `MergeMemoryTest`, `SlotPoolTest`, `LruSlotsTest` | A burst's slots given back while records stay held; what each `MergeBytes` part counts; the text bounds |
| `HashIndexTest`, `NameTableTest`, `ProcessTrackerTest`, `ModuleListTest` | The merge's tables, their bounds and counters; keys chosen for one slot of an index spread |
| `EventStoreTest`, `StringPoolTest` | A ring that wraps many times within its limit while a view keeps a released chunk; strings reclaimed; `RetainedBytes` against its formula; a segment that ends at its frames, and the next one's index; readers beside the appender |
| `StackIndexTest` | Parts told apart by their addresses, modules and length, also those with one hash; the bound; addresses chosen for one slot of an index without a seed spread |
| `EventTextTest` | A name for each kind, results, partial and missing paths, cut command lines, fields no source reports |
| `CsvExporterTest` | The bytes of a file over a fixture with a comma, a quote, a line break, non-ASCII text, a gap marker, a partial path and a missing result; more rows than a chunk and a segment; an export while the ring releases its rows; a target that cannot be replaced; a canceled and a failed export, and one refused for want of space before the first byte or at a part, leave the target as it was and no other file; without limits the space not asked |
| `CsvSpaceTest` | The estimate near the size of 50,000 rows, few rows read when each is megabytes, the end at a stop; the refusals at their limits |
| `CsvRowsTest`, `TextCacheTest` | Each line against one built field by field with nothing kept (`csv_reference.h`), byte for byte: every operation, names with commas, quotes, line breaks, formulas and non-ASCII text, times and durations, across segments; a lone surrogate, an embedded NUL; paths past the cache's bound; what the cache keeps and clears |
| `QicWriterTest` | A save loaded again: each field of every kind of row over several segments, half stacks, gap markers and texts, and the CSV byte for byte; a full store whose rows the ring releases during the save; content larger than a section; the names a file has; a save canceled at each step, two of one target, and one the format does not hold; how the recording ended, a capture without rows, control characters in a reason; the reads of the names for network paths |
| `QicReaderTest` | A file cut at every byte, with every byte changed, and with each field outside its limit under hashes that fit; sections missing, twice and out of order; a decompression bomb, damaged compression; the limits, with the room to grow a table; a stop |
| `QicFormatTest` | The kinds, flags and limits in [docs/qic-format.md](docs/qic-format.md) against the code |
| `QicFuzzTest` | The `qic_load` corpus and seeds; the committed file against the writer; a changed section in a file that fits |
| `FuzzCorpusTest` | The committed seeds to their Kernel-Network events; the classic seeds to their operations, the Image seed also to its fields |
| `CaptureAdminTest` (`admin`, `qi_capture_admin_test`) | Both sessions deliver a file write in a temp directory, a value set under the test's HKCU key, a child process and loopback UDP, file and registry records with stacks; the open files and keys have a file and a key opened before the start; no session after `Stop`, the destructor and the shutdown; a quit while a start holds the lock stops both sessions by name in a child process. 4 starts each stopped at once drain whole. Each ends with no `qi-` thread after the shutdown. The delivery test warms up without a capture (sockets, a child process, the snapshot, an ETW session with its consumer), printing the handles each part leaves by object type, then captures three times, the second a restart of the first's object. It prints the handles the first capture leaves by object type, whose cause is not known, and expects none from the second and third, and no consumer thread after each |
| `CaptureRowsAdminTest` (`admin`, `qi_capture_admin_test`) | The whole capture: a file write, a value set, a create, a child process with a 3,000-character command line and a UDP send are rows with path, result, process and stack, the write's with a frame in `ntdll.dll`, loaded long before, and with kernel and user frames, the file and key opened before the start; the write's time between two performance counter reads around it; the costly option starts or reports unavailable; no session or `qi-` thread after a stop, the destructor and the shutdown |
| `KeyNamesAdminTest` (`admin`, `qi_capture_admin_test`) | A key open before the start that the start's read leaves out has its control block's name; the rundown gives names and its session is gone once `Start` returns. It prints the start's time |

`qi_capture_bench [records per second] [seconds]` (`test/bench/`), built and not run by the tests,
merges and stores synthetic records with `MergePump`: as fast as one thread can, then at the rate
given (323,000 a second for 20 s by default) from two producer threads. The operations have 16,384
different 28-frame stacks, two in 17 of them in two parts, over 4,200 loaded modules. It prints the
records per second, the merge's share of a core and its longest turn in wall and processor time,
each channel's deepest queue, what was dropped, and the bytes of the store and the merge.
