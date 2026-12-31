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
then the owner's `ProcessKey` in decimal. `Session::Start` starts it from its `SessionSpec`; a
session of that name left by an earlier start in this process is stopped and the start made once
more. `EnableProviders` comes after the consumer opens, so the first buffers have a reader. The
`Session` stops the session when destroyed or by `Stop`, which returns the losses the stop call
reports.

| `SessionSpec` field | Effect |
|---|---|
| `mode` | `kRealTime` for manifest providers; `kSystemLogger` (`EVENT_TRACE_SYSTEM_LOGGER_MODE`) for the classic kernel events, one of the eight SystemTraceProvider slots |
| `providers` | Each enabled at its level and keywords; with `stacks`, each event carries its stack, or those of the ids in `stack_events` only; with `rundown_keywords`, the provider's state events are requested after the enable |
| `classic_flags` | `EnableFlags` of a system-logger session |
| `buffer_kib`, `minimum_buffers`, `maximum_buffers` | 1024, 64 and 1024 by default, provisional until the capture's event rates are measured; 0 is the system's choice |
| `flush_timer` | 1 s by default, whole seconds (the documented `FlushTimer` unit); 0 is the system's choice |
| `stacks` | `false` enables every provider without its stacks |

`Session::Flush` has ETW deliver the partly filled buffers now (`EVENT_TRACE_CONTROL_FLUSH`).
`Session::EnableFilterEvents` adds the minifilter callback events to a running system-logger session
([native](../native/docs/etw.md)).

The Kernel-Network and Kernel-Disk counters sessions keep the system's buffer and flush settings.

## Consumer

`Consumer::Start` runs `TraceSource::Process` (`ProcessTrace` for `OpenRealTimeSource`) on a
`Workers::Dedicated` thread `qi-etw-<kind>`: `ProcessTrace` takes one real-time session per call.
An optional `calling` runs on that thread right before `Process`, for an owner whose stop must leave
`ProcessTrace` time to attach (`capture`).
`WaitEnded` waits, with a bound, for the thread's task to return, for an owner that reads what
the consumer delivered only once it has drained. A task `Workers` skips (its thread first ran past
shutdown step 2) also reads as ended: the task closure marks it when destroyed, run or not.
`Drained` is true once `Process` returned by itself, and false when a close came first, which
drops the events still queued, or the task was skipped. `Failure` holds the error of a `Process` that
ended by itself other than by its session's stop.

| Stop path | Closes the trace through |
|---|---|
| `Close`, the destructor | `TraceSource::Close` |
| Shutdown step 2 | A `std::stop_callback` on the thread's stop token |
| The session stops, or `ProcessTrace` fails | Nothing to close: `ConsumerEnded` runs once on the thread with the error |

The destructor does not wait for the thread; shutdown step 3 joins it. `RealTimeSource::Close`
takes the trace under its lock and calls `CloseTrace` outside it, so a `Close` from another thread
never waits on `ProcessTrace`. `ProcessTrace` still delivers every event queued before the close, so
`Close` first closes a `ClosableSink` in front of the owner's sink: those events are dropped
undecoded and counted nowhere, and only a call already in the sink finishes. A consumer that drained
has none left. The session's owner stops the session at step 4 through its
[`SessionLock`](#session-lock).

## Session lock

`SessionLock` is held across an owner's session calls (start, update, stop), so one call runs at a
time and two starts never share a session name. It is never held across a wait for a consumer or the
capture's reads of open files and keys. Shutdown step 4 (`StopAtShutdown`) and the owner's
destructor (`StopAll`) wait `kStopLockBound` (1 s) for it and run the owner's stop under it; step 4
waits 1 s for all its locks together. Past the bound a worker is still inside a session call: the
stop ends the owner's sessions by name instead and logs one WARN (`<owner>: a session call has not
returned; stop by name: <outcome>`). The step holds its owner weakly and does nothing once the owner
is gone. Lock order: this lock first; code under it takes only locks held for no call. `TryLock`
takes it only when no call holds it, for a periodic call that can skip a turn (the capture's flush).

| Owner | Sessions | Stopped by name |
|---|---|---|
| `services::Counting<Kind>`, one per kind | The Kernel-Network or the Kernel-Disk counters session | `CounterSource::StopByName` |
| `capture::CaptureSessions` | `capture`, `kernel` | Both, by kind |
| `RundownSession`, one per kind: the map-file rundown and the capture's key rundown | `rundown`, `keys` | That one |

`SessionBackend` starts sessions (`TraceSession`: open, enable, flush, losses, stop) and stops one by
name; `MakeSystemSessionBackend` is `Session` under this process's key, and tests use fakes.
`StopSession` stops a `TraceSession` and returns its final losses. A stop that fails while the
session runs is made again by name through the session itself (`TraceSession::StopByName`), with one
WARN; the losses are then unknown, as they are for a session something else stopped. The session
releases its handle then: ETW may give the id to another session (assumed), which a second stop by
handle would stop.

## Stale sessions

A process that ends without its shutdown leaves its sessions running, real-time and system-logger
alike. `CleanStale` lists the sessions (`QueryAllTracesW`, which lists both) and stops each one
`ParseSessionName` reads whose owner no longer exists: no process has that PID, the process with
it was created at another time, or it has an exit time (another handle keeps an exited process
open). A running second instance keeps its sessions,
and a process that cannot be opened counts as running. Other names stay: `QInternals-Boot`, the
native tests' `QInternals-Test-...` sessions, other programs' sessions.

`CleanStale(LogSink&)` logs each stopped session at INFO and each failure at WARN. Unelevated it
lists nothing, since a standard user can neither start such a session nor stop one. `qinternals.exe`
calls it in its start-up task, `qi.exe` in each command's except `capture --load`.

## Schemas and payloads

`SchemaCache` keeps one layout per provider, event id and version, for classic events (id 0) per
opcode too: `ClassicLayout`'s, else the answer of `TdhGetEventInformation`, a failure included. Look
up during the event's callback only. An event that brings its own schema (TraceLogging) has a key
apart from the manifest's event of the same id.

| Call | For an event | Limit |
|---|---|---|
| `Find` | Whose id, or classic opcode, the caller reads | None: the caller's ids times their versions |
| `FindOther` | Of any other id | 1,024 keys, failures included. Past them one in 64 events with a new key is looked up, and a manifest's layout kept; the others fail with `ERROR_NOT_ENOUGH_QUOTA` |

A program can write events under another provider's GUID. Do not call `Find` for an id only the event
names: its keys would have no limit.

`PayloadReader` locates each top-level field by walking the layout in order, every read
bounds-checked:

| Field | Size |
|---|---|
| Integer, float, Boolean, GUID, `FILETIME`, `SYSTEMTIME` | The in-type's |
| Pointer, `SIZE_T` | The event's pointer size (4 for a 32-bit logger) |
| Binary, string with a length | Its fixed length, or the integer of the earlier field it names |
| NUL-terminated string | Up to and including the terminator |
| Counted string or binary, hex dump | A 16-bit (hex dump: 32-bit) byte count, then the bytes |
| SID, WBEM SID | 8 bytes plus 4 per sub-authority (WBEM: after two pointers) |
| Array | The element count, fixed or from an earlier field, times each element |

A struct or an in-type outside the table is `ERROR_NOT_SUPPORTED`; a field past the payload, a
string without a terminator, or a length or count from a later or non-integer field is
`ERROR_INVALID_DATA`. A failed field fails every field after it.

## Classic kernel events

Classic events share event id 0 and differ by opcode.

`TdhGetEventInformation` reads a classic event's schema from WMI. The first query of each class and
version took 190 to 260 ms on a quiet 26300 and 0.3 to 3.0 s under load, on the consumer thread, so
`ClassicLayout` has the layouts of the events the capture's kernel decoder reads:

| Class | Version | Opcodes |
|---|---|---|
| FileIo names | 2 | 0, 32, 35, 36 |
| FileIo create and operations | 3 | 64 to 75, 77 |
| FileIo filter callback | 3 | 96 |
| Registry key operations | 2 | 10 to 21, 27 to 29 |
| Registry key control blocks | 2 | 22 to 25 |
| Process | 4 | 1, 2, 3 |

Each has the fields and types of TDH's answer on 26300, FileIo 77 on 26100. FileIo 0 and Registry 24
arrived on neither: they have the layout of the other events of their documented class and are not
compared. `ClassicLayoutsAdminTest` compares each layout whose event arrives. To
add a version, take the layout that test prints for it. A version without a built-in layout is asked
of TDH, once per key; `CaptureSessions` logs a WARN before that call.

TDH has no schema for the FileIo map events (opcodes 37-40, observed on 26300).
`classic_events.h` reads the map, name and Image events by their fixed layouts:

| Reader | Layout | Refused |
|---|---|---|
| `ReadMapFile` | `ViewBase`, `FileKey`, `MiscInfo`, `ViewSize` (pointer size each), `ByteOffset` (8, absent in the shorter form), `ProcessId` (4): 44 or 36 bytes with 8-byte pointers | Any other size |
| `ReadFileName` | `FileObject` (pointer size), then a UTF-16 name (the `FileIo_Name` class) up to its terminator, or to the payload's end without one | A payload that ends before the name |
| `ReadImage` | `ImageBase`, `ImageSize` (pointer size each), `ProcessId`, `ImageCheckSum`, `TimeDateStamp` (4 each), signature level and type with padding (4), `DefaultBase` (pointer size), four reserved fields (4 each), then a UTF-16 name as above (the `Image_Load` class): the name starts at byte 56, or 44 with 4-byte pointers | A payload that ends before the name |

A rundown's name events carry the file key where `FileIo_Name` names the file object.

## Rundown session

`RundownSession` is one named session that runs only for the events Windows logs as a session starts
and stops. `Run`, on a worker, hands every event to the caller on the consumer's thread:

1. Starts the session and its consumer, and waits up to `call_bound` (1 s) for the consumer's thread
   to call `ProcessTrace`: a session stopped before that has attached delivers nothing.
2. Waits up to `attach_bound` from then for the first event. With `needs_event` a run without one
   fails; without, it goes on: a quiet system may have none.
3. Stops the session and waits up to `drain_bound` for the consumer. The result has the stop call's
   losses, or none when the stop did not return them.

A stop request, the shutdown, a consumer that ends by itself, a passed bound or an exception from
the caller's function fails the run, and the session is stopped on every path. A failed run can
return while the function still runs, so the function owns what it writes to.

## Map-file rundown

`MakeMapFileRundownRun` gives the run that lists the file views of every process, on a worker, over
a `RundownSession`:

1. Starts system-logger session `QInternals-rundown-<pid>-<create time>` with `VAMAP` for the
   views, `IMAGE_LOAD` for the image events, and `FILE_IO`, `FILE_IO_INIT`, `DISK_FILE_IO` and
   `DISK_IO` for the name events. Measured on 26300: without `FILE_IO` and `DISK_FILE_IO` no name
   event arrives, and in the capture's kernel session fewer live maps had a name without
   `FILE_IO_INIT`. Microsoft documents `DISK_FILE_IO` as needing `DISK_IO`, which changes nothing
   measured there. The start logs a `MapFileDCStart` (opcode 39) event per view and an Image start
   event (opcode 3), with the file's path, per loaded image.
2. Opens its consumer on `qi-etw-rundown`, waits for its thread as above and then, within 10 s, for the
   first event. A consumer that ends first ends the run with its error.
3. Stops the session, which logs a `MapFileDCEnd` (opcode 40) event per view still mapped, then the
   file names (`FileRundown`, opcode 36; observed on 26300, where all of them come after the stop
   call and a longer session names no more views), and waits, within 10 s, for the consumer to drain
   it. A consumer that ends other than by that stop fails the run with its error, with no views.
4. `RundownCollector` names each view that has an end event of its process, base and key, by its
   file key:
   - from the image event of any view with that key and its own end event: the event with that view's
     process, base and size. System has no image events, so another process's `ntdll.dll` names
     System's. The image's name stands over a name event that differs (case aside), which is counted:
     a file with two hard links has two names;
   - from the key's name event when no image names it.

   A view stays unnamed, and is counted:
   - without an end event: Windows can give the key of an unmapped view to another file before the
     name events come (assumed);
   - when two images give its key different names (case aside).

   A name can still be another file's, when Windows frees and reuses a key before the view's map start
   or after its end event. A name event's name alone can also be a former path: measured on 26300,
   file keys had an image name and a different name event, most of them two files, the image's name
   being the one the loading process has. A caller that acts on the file must compare its identity
   first.

   Key 0 names nothing. A `FileRundown` name whose key no view has is counted and not kept; `Name`
   and `FileCreate` events (0, 32) are kept, since they can precede their view. A `FileDelete` (35)
   ends the name it gives, unless a later event has replaced it: a rename logs one for the old name,
   then a `FileCreate` for the new.

The run keeps each distinct path once, for at most 1,048,576 views and 64 MiB of paths (26300 has
some 100,000 views); an event past either counts as not decoded, which makes the run incomplete. The
views of every process are needed to name those of one, but a run for one process returns only its own.

Unelevated the run fails with `ERROR_ACCESS_DENIED`; a stop ends it with `ERROR_CANCELLED`, a bound
with `ERROR_TIMEOUT`. The session's start and stop run under the rundown's `SessionLock`; both
waits run without it. Shutdown step 2 closes the trace through the consumer thread's stop token,
which cancels the run also while the consumer drains, and step 4 stops a session still running.

`RundownCounts` comes with the views: events by FileIo opcode and by other class, image start events,
views named each way, views without an end event, file keys with two image names, with an image and a
name event that differ (the first 8 with both names), or with no name, name payload sizes, events
not decoded, `RT_LostEvent` events, the stop call's own losses, and the times. A run
is incomplete when any of these holds:

- the stop call reports lost events or buffers, or does not return its losses;
- an `RT_LostEvent` event arrived;
- a map start or end, name or image start event did not decode;
- no `MapFileDCStart` event, or no image start event, arrived.

An incomplete run returns the views it has, logs one WARN with its counts and is not kept for later
callers. Views without a name do not make a run incomplete, nor do few `FileRundown` events. Measured
in runs that lost nothing:

| Build | `FileRundown` events | Views with a name event's name |
|---|---|---|
| 26300 | About 102,800 | 57 % of all views, 3 of System's 40 |
| 26100 (hosted runner) | 220 to 860 | 2 to 8 % of all views, none of System's 3 |
| 20348 (hosted runner) | 390 to 1,330 | 3 % of all views, none of System's 4 |

`MapFileRundown` runs one rundown at a time: a caller arriving while one runs waits for it and
gets its result. `Views(stop, reuse)` returns the last complete result while it is younger than
`reuse`, capped at `kMaxRundownReuse` (60 s); a result past the cap is discarded at the next call,
and a failed run is not kept. The Modules tab's Auto-refresh passes its interval and the lower pane its
process list update interval, so each runs the rundown at most once per interval.

## Kernel-Network

`KernelNetworkSession` enables `Microsoft-Windows-Kernel-Network`
`{7DD42A49-5329-4832-8DFD-43D979153A88}` at the verbose level with keywords 0x30
(`KERNEL_NETWORK_KEYWORD_IPV4` and `_IPV6`). `KernelNetworkDecoder` decodes its eight data events
and ignores every other id (connects, disconnects, retransmits, 18 for data copied on behalf of the
user):

| Event | Protocol, direction | Addresses |
|---|---|---|
| 10, 11 | TCP send, receive | IPv4 |
| 26, 27 | TCP send, receive | IPv6 |
| 42, 43 | UDP send, receive | IPv4 |
| 58, 59 | UDP send, receive | IPv6 |

Each starts with `PID` (4 bytes), `size` (4), `daddr` and `saddr` (4 or 16 each) and `dport` and
`sport` (2 each, network order); version 0 is observed. Every payload goes through `PayloadReader`
with its TDH layout, and a layout that places those six fields anywhere else is an error with the
field and both offsets, never a guess. The process's own end, observed on loopback and on a LAN:

| Event | Own end | Other end |
|---|---|---|
| TCP send and receive, UDP send | `saddr`, `sport` | `daddr`, `dport` |
| UDP receive | `daddr`, `dport` | `saddr`, `sport` |

Every byte sent and received over loopback shows under the PID that sent or received it, TCP and UDP
over IPv4 and IPv6. A TCP receive inside a transfer can carry 0 bytes, and a receive that times out
with no data logs no event. Both observed.

## Kernel-Disk

`KernelDiskSession` enables `Microsoft-Windows-Kernel-Disk`
`{C7BDE69A-E1E0-4177-B6EF-283AD1525271}` at the verbose level with every keyword.
`DecodeKernelDisk` reads its two transfer events, 10 (read) and 11 (write), and ignores every other
id (14, a flush, moves no bytes). The process is the event header's PID: the payload names none.

TDH names neither the events nor their task on 26300, so the decoder goes by event id and reads
version 0 at fixed offsets: `DiskNumber` (4 bytes), `IrpFlags` (4), `TransferSize` (4, at offset 8).
The version and the payload's length are checked before the read. A transfer event of another
version, or too short, is an error, never a guess; the counters service counts it as lost
([Counters](../services/docs/counters.md)). Microsoft documents the
fields for the classic `DiskIo_TypeGroup1` event only; the three offsets are observed on 26300 and
not verified on other builds or on ARM64.

## Testing

| Test | Covers |
|---|---|
| `SessionNameTest` | A name reads back; every name `CleanStale` must leave alone is refused |
| `StackFilterTest` | A provider whose stack filter is refused is enabled without it and the refusal returned; a failure without the filter stands |
| `PayloadReaderTest` | Each sizing rule above and each failure, which every later field shares |
| `SchemaCacheTest` | One lookup per key; a failure kept; no lookup for a built-in key, one for another version of it; an event with its own schema apart; past the limit of the events no caller reads, those it reads and the built-in ones answered, and one of 64 others looked up |
| `ClassicLayoutsTest` | Every built-in key has a layout, no other version, opcode, event id or provider does; field offsets for both pointer sizes |
| `ClassicLayoutsAdminTest` (`admin`, `qi_etw_admin_test`) | Each built-in layout whose event a live kernel session delivers equals TDH's. The test's own file create, key create and child process must arrive in a built-in version, so each class has one compared; a failure for another version carries its TDH layout. Other kinds that did not arrive, or have no built-in layout, are printed. `scripts\native-lane.ps1` runs it too |
| `KernelNetworkTest` | The eight events with their own ends; a layout or payload that moves a fixed field; other ids and providers, with no schema lookup; one lookup per key |
| `KernelDiskTest` | A read and a write by id with the header's PID, for both pointer sizes; a payload too short and another version refused; other ids and providers left out |
| `CleanStaleTest` | Over a fake list: only an ended owner's sessions stop, a reused PID included, system-logger names alike; failures reported |
| `ConsumerTest` | On `Workers` over a fake source: `Close` ends the thread without `ConsumerEnded`; a source that returns runs it once; a close with events queued hands the sink none of them, and an end without a close all; `calling` runs before `Process`; `Failure` holds an error other than the session's stop; `Drained` only for an end before any close; `WaitEnded` returns once the task has, and at step 4 for a task skipped after step 2 (`Config::before_dedicated_task` holds the thread); the shutdown closes the source and leaves no `qi-` thread; a start after the shutdown began is refused |
| `ClassicEventsTest` | Each map event form for both pointer sizes, any other size refused; a name read to its terminator or, without one, to the payload's end, and a payload without a name refused; an Image event for both pointer sizes, every cut before the name refused |
| `SessionLockTest` | A free lock stops under it; a call held past the bound stops by name with one WARN; two steps share one bound; the step stops only while its owner exists |
| `RundownCollectorTest`, `RundownCountsTest`, `MapFileRundownTest` | Views named only with an end event of their process, base and key, by an image event or their file key's name event, nameless views kept, every count; without a name event, a System view named by another process's image event, an image without its own view or of another size naming nothing; a key with two image names left unnamed and counted; an image's name kept over a name event that differs, which is counted, the first 8 of them listed, and printed without user names; a deleted name dropped, a renamed file's new one kept; key 0 never named; a `FileRundown` name before its view not kept, a `Name` or `FileCreate` one kept; other Image opcodes left out; each loss alone incomplete, as no map event or no image start event is; a caller during a run shares it, a later one starts another, a waiter's stop ends its wait; a complete result reused within the caller's period and discarded past it or the cap, an incomplete one not reused; the views of one process named by the others'; the bound of the paths |
| `RundownSessionTest` | Over a fake backend: every event and the stop's losses; a run without an event, with and without the need of one; a drain past its bound; a consumer's thread that runs late, or not by its bound, a stop request or the shutdown; a trace that does not attach; a stop request, a failed start, an exception from the caller |
| `RundownRunTest` | Over a fake backend: the run names the views delivered and stops its session; a view named by its image event with no `FileRundown` event is a complete run; losses from the stop, and views without an image start event, returned with the views and one WARN, as a run without a map event is; a failed stop made by name; a trace closed during the drain cancels the run; a consumer that fails before the first event ends the run at once with its error, and one that fails after it fails the run with no views kept; an exception after the start stops the session |
| `EtwAdminTest` (`admin`, `qi_etw_admin_test`) | A session starts, lists, reports no loss and stops; a stop after a stop by name reads as not running; a Kernel-Network consumer receives this process's loopback traffic and `Close` ends its thread; a close after the session's stop drops what is queued; `CleanStale` stops real-time and system-logger sessions planted for an ended process, and keeps a running process's and `QInternals-Boot`; the rundown lists System's named views (`System32\ntdll.dll` on every build; on 26300 also `vertdll.dll` under `System32` and `ntdll.dll` under `SysWOW64`), leaves no session, and prints the Windows build, every count, the keys with two names and System's views with their file keys, without user names (`test_support::RundownReport`); two callers share one rundown |

The `etw_payload` fuzz target, which runs `PayloadReader`, the classic readers and the capture
decoders, is described in [capture](../capture/docs/testing.md#fuzz-targets).
