# etw

Real-time and system-logger ETW sessions this process starts, one consumer thread per session,
the event schema cache, the built-in layouts of the classic kernel events, the event payload reader,
the `Microsoft-Windows-Kernel-Network` and `Microsoft-Windows-Kernel-Disk` decoders, the map-file
rundown, and the cleanup of sessions an ended instance left running. A core library over
[`native`](../native/docs/etw.md#etw-calls), which makes every ETW call, and
[`workers`](../workers/README.md), which owns the consumer threads. The counters sessions of the
Network tab and the Processes tab's Network and Disk columns
([services](../services/docs/counters.md)), the capture sessions ([capture](../capture/README.md))
and System's views in the module snapshot ([snapshot](../snapshot/README.md#module-snapshot)) use
it.

## Public interface

| Header | Contents |
|---|---|
| `session_name.h` | `SessionName`, `ParseSessionName`, `SessionOwner` |
| `session.h` | `SessionSpec`, `Session`, `ThisProcessKey` |
| `session_backend.h` | `SessionBackend`, `TraceSession`, `StopSession`, `MakeSystemSessionBackend` |
| `session_lock.h` | `SessionLock`, `kStopLockBound` |
| `consumer.h` | `TraceSource`, `OpenRealTimeSource`, `Consumer`, `ConsumerEnded` |
| `clean_stale.h` | `CleanStale`, `SessionControl`, `StaleSessions` |
| `classic_events.h` | The FileIo, Registry, Process, Image and RT_LostEvent event classes, their opcodes and classic flags; `ReadMapFile`, `ReadFileName`, `ReadImage` |
| `rundown_session.h` | `RundownSession` |
| `map_file_rundown.h` | `MappedView`, `RundownViews`, `RundownCounts`, `MapFileRundown`, `MakeMapFileRundownRun`, `RundownCollector`, `MapFileRundownSession`, `kMaxRundownReuse` |
| `classic_layouts.h` | `ClassicLayout`, `ClassicLayoutKeys` |
| `schema_cache.h` | `SchemaCache`, `LayoutLookup` |
| `payload_reader.h` | `PayloadReader`, `FieldExtent` |
| `kernel_network.h` | `KernelNetworkSession`, `KernelNetworkDecoder`, `NetworkEvent` |
| `kernel_disk.h` | `KernelDiskSession`, `DecodeKernelDisk`, `DiskEvent` |

## Sessions

A session is named `QInternals-<kind>-<pid>-<create time>`: its kind in lower-case ASCII letters,
then the owner's `ProcessKey` in decimal. `Session::Start` starts it from its `SessionSpec`. Call
`EnableProviders` once the consumer is open, so the first buffers have a reader. The `Session` stops
the session when destroyed or by `Stop`, which returns the losses.

| `SessionSpec` field | Effect |
|---|---|
| `mode` | `kRealTime` for manifest providers; `kSystemLogger` (`EVENT_TRACE_SYSTEM_LOGGER_MODE`) for the classic kernel events, one of the eight SystemTraceProvider slots |
| `providers` | Each enabled at its level and keywords; with `stacks`, each event carries its stack, or those of the ids in `stack_events` only; with `rundown_keywords`, the provider's state events are requested after the enable |
| `classic_flags` | `EnableFlags` of a system-logger session |
| `buffer_kib`, `minimum_buffers`, `maximum_buffers` | 1024, 64 and 1024 by default, provisional until the capture's event rates are measured; 0 is the system's choice |
| `flush_timer` | 1 s by default, whole seconds (the documented `FlushTimer` unit); 0 is the system's choice |
| `stacks` | `false` enables every provider without its stacks |

`Session::EnableFilterEvents` adds the minifilter callback events to a running system-logger session
([native](../native/docs/etw.md)). The Kernel-Network and Kernel-Disk counters sessions keep the
system's buffer and flush settings.

## Consumer

`Consumer::Start` runs `TraceSource::Process` (`ProcessTrace` for `OpenRealTimeSource`) on a
`Workers::Dedicated` thread `qi-etw-<kind>`, one per session. `WaitEnded` waits, with a bound, for
an owner that reads what the consumer delivered only once it has drained. `Drained` is false when a
close came first, which drops the events still queued. `Failure` holds the error of a `Process` that
ended by itself other than by its session's stop.

| Stop path | Closes the trace through |
|---|---|
| `Close`, the destructor | `TraceSource::Close` |
| Shutdown step 2 | A `std::stop_callback` on the thread's stop token |
| The session stops, or `ProcessTrace` fails | Nothing to close: `ConsumerEnded` runs once on the thread with the error |

The destructor does not wait for the thread; shutdown step 3 joins it. A `Close` never waits on
`ProcessTrace`, and after it the owner's sink gets no further event: those still queued are dropped
and counted nowhere, and only a call already in the sink finishes. The session's owner stops the
session at step 4 through its [`SessionLock`](#session-lock).

## Session lock

`SessionLock` is held across an owner's session calls (start, update, stop), so one call runs at a
time and two starts never share a session name. It is never held across a wait for a consumer or the
capture's reads of open files and keys. Lock order: this lock first; code under it takes only locks
held for no call.

Shutdown step 4 (`StopAtShutdown`) and the owner's destructor (`StopAll`) wait `kStopLockBound` (1
s) for it and stop the owner's sessions under it; step 4 waits 1 s for all its locks together. Past
the bound a worker is still inside a session call: the stop ends the sessions by name instead and
logs one WARN. A periodic call that can skip a turn (the capture's flush) uses `TryLock`.

| Owner | Sessions | Stopped by name |
|---|---|---|
| `services::Counting<Kind>`, one per kind | The Kernel-Network or the Kernel-Disk counters session | `CounterSource::StopByName` |
| `capture::CaptureSessions` | `capture`, `kernel` | Both, by kind |
| `RundownSession`, one per kind: the map-file rundown and the capture's key rundown | `rundown`, `keys` | That one |

Owners start and stop sessions through `SessionBackend`; tests use fakes. `StopSession` makes a stop
that fails while the session runs again by name, with one WARN. The losses are then unknown, as they
are for a session something else stopped.

## Stale sessions

A process that ends without its shutdown leaves its sessions running. `CleanStale` stops each
session `ParseSessionName` reads whose owner no longer exists: no process has that PID, the process
with it was created at another time, or it has an exit time. A running second instance keeps its
sessions, and a process that cannot be opened counts as running. Other names stay, `QInternals-Boot`
too. Unelevated it lists nothing. `qinternals.exe` calls it in its start-up task, `qi.exe` in each
command's except `capture --load`.

## Schemas and payloads

`SchemaCache` keeps one layout per provider, event id and version, for classic events (id 0) per
opcode too: `ClassicLayout`'s, else the answer of `TdhGetEventInformation`, a failure included. Look
up during the event's callback only.

| Call | For an event | Limit |
|---|---|---|
| `Find` | Whose id, or classic opcode, the caller reads | None: the caller's ids times their versions |
| `FindOther` | Of any other id | 1,024 keys, failures included. Past them one in 64 events with a new key is looked up, and a manifest's layout kept; the others fail with `ERROR_NOT_ENOUGH_QUOTA` |

A program can write events under another provider's GUID. Do not call `Find` for an id only the event
names: its keys would have no limit.

`PayloadReader` locates each top-level field by walking the layout in order, every read
bounds-checked. A struct or an in-type it does not size is `ERROR_NOT_SUPPORTED`; a field past the
payload, a string without a terminator, or a length or count from a later or non-integer field is
`ERROR_INVALID_DATA`. A failed field fails every field after it.

## Classic kernel events

Classic events share event id 0 and differ by opcode.

`TdhGetEventInformation` reads a classic event's schema from WMI. The first query of each class and
version can take seconds on the consumer thread, so `ClassicLayout` has the layouts of the events
the capture's kernel decoder reads:

| Class | Version | Opcodes |
|---|---|---|
| FileIo names | 2 | 0, 32, 35, 36 |
| FileIo create and operations | 3 | 64 to 75, 77 |
| FileIo filter callback | 3 | 96 |
| Registry key operations | 2 | 10 to 21, 27 to 29 |
| Registry key control blocks | 2 | 22 to 25 |
| Process | 4 | 1, 2, 3 |

FileIo 0 and Registry 24 arrived on no test build, so their layouts are not compared.
`ClassicLayoutsAdminTest` compares each layout whose event arrives. To add a version, take the
layout that test prints for it. A version without a built-in layout is asked of TDH, once per key;
`CaptureSessions` logs a WARN before that call.

TDH has no schema for the FileIo map events (opcodes 37-40). `ReadMapFile`, `ReadFileName` and
`ReadImage` (`classic_events.h`) read the map, name and Image events by their fixed layouts, for
both pointer sizes, and refuse a payload that does not fit.

## Rundown session

`RundownSession` is one named session that runs only for the events Windows logs as a session starts
and stops. `Run`, on a worker, hands every event to the caller on the consumer's thread. It stops
the session only once the consumer has called `ProcessTrace` and the first event has come or its
bound has passed: a session stopped before the consumer has attached delivers nothing. With
`needs_event` a run without an event fails.

A stop request, the shutdown, a consumer that ends by itself, a passed bound or an exception from
the caller's function fails the run, and the session is stopped on every path. A failed run can
return while the function still runs, so the function owns what it writes to.

## Map-file rundown

`MakeMapFileRundownRun` gives the run that lists the file views of every process, on a worker, over
a `RundownSession` of kind `rundown`. Windows logs each view and loaded image as the session starts,
and each view still mapped and the file names as it stops. Without the `FILE_IO` and `DISK_FILE_IO`
flags no name event arrives, and without `FILE_IO_INIT` fewer views have a name.

`RundownCollector` names a view by its file key: from an image event, else from the key's name
event. System has no image events, so another process's `ntdll.dll` names System's. A view unmapped
before the stop, or whose key two images name differently, stays unnamed and is counted. A name can
be another file's, when Windows frees and reuses a key, or a former path of the file. A caller that
acts on the file must compare its identity first.

A run keeps at most 1,048,576 views and 64 MiB of paths; past either it is incomplete. The views of
every process are needed to name those of one, but a run for one process returns only its own.

Unelevated the run fails with `ERROR_ACCESS_DENIED`; a stop, or the shutdown, ends it with
`ERROR_CANCELLED`, a wait past its 10 s bound with `ERROR_TIMEOUT`. The session's start and stop run
under the rundown's `SessionLock`, the waits without it. Shutdown step 4 stops a session still
running.

`RundownCounts` comes with the views. A run is incomplete when events were lost, or can have been,
when a map, name or image event did not decode, or when no map start or no image start event
arrived. An incomplete run returns the views it has, logs one WARN with its counts and is not kept
for later callers. Views without a name do not make a run incomplete, nor do few `FileRundown`
events, whose number differs widely by build.

`MapFileRundown` runs one rundown at a time: a caller arriving while one runs waits for it and gets
its result. `Views(stop, reuse)` returns the last complete result while it is younger than `reuse`,
capped at `kMaxRundownReuse` (60 s). The Modules tab's Auto-refresh passes its interval and the
lower pane its process list update interval, so each runs the rundown at most once per interval.

## Kernel-Network

`KernelNetworkSession` enables `Microsoft-Windows-Kernel-Network` for IPv4 and IPv6.
`KernelNetworkDecoder` decodes its TCP and UDP send and receive events and ignores every other id. A
layout that places a field it reads anywhere else is an error, never a guess.

The process's own end is `saddr` and `sport`, but in a UDP receive, whose own end is `daddr` and
`dport`. Loopback traffic shows under the PID that sent or received it.

## Kernel-Disk

`KernelDiskSession` enables `Microsoft-Windows-Kernel-Disk`. `DecodeKernelDisk` reads its transfer
events, 10 (read) and 11 (write), and ignores every other id. The process is the event header's PID:
the payload names none.

The decoder reads version 0 at fixed offsets. A transfer event of another version, or too short, is
an error, never a guess; the counters service counts it as lost
([Counters](../services/docs/counters.md)). The offsets are observed on 26300 and not verified on
other builds or on ARM64.

## Testing

| Tests | Guard |
|---|---|
| `SessionNameTest`, `CleanStaleTest` | Names read back; only an ended owner's sessions stop |
| `PayloadReaderTest`, `SchemaCacheTest`, `ClassicLayoutsTest`, `ClassicEventsTest`, `StackFilterTest` | Field sizes and failures, one lookup per key and the limit of the others, the built-in layouts for both pointer sizes |
| `KernelNetworkTest`, `KernelDiskTest` | The data events, and a layout or payload that moves a fixed field refused |
| `ConsumerTest`, `SessionLockTest` | Each way a consumer ends, at the shutdown too; a stop by name past the lock's bound |
| `RundownCollectorTest`, `RundownCountsTest`, `MapFileRundownTest`, `RundownSessionTest`, `RundownRunTest` | Over a fake backend: the naming rules, what makes a run incomplete, a shared and a reused result, each failure and stop of a run |
| `ClassicLayoutsAdminTest` (`admin`, `qi_etw_admin_test`) | Each built-in layout whose event a live kernel session delivers equals TDH's; it prints TDH's layout for another version. `scripts\native-lane.ps1` runs it too |
| `EtwAdminTest` (`admin`, `qi_etw_admin_test`) | Live sessions, a Kernel-Network consumer, `CleanStale` over planted sessions, and the rundown, whose counts and System views it prints for the running build |

The `etw_payload` fuzz target, which runs `PayloadReader`, the classic readers and the capture
decoders, is described in [capture](../capture/docs/testing.md#fuzz-targets).
