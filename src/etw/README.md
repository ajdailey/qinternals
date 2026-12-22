# etw

Real-time and system-logger ETW sessions this process starts, one consumer thread per session,
the TDH schema cache, the event payload reader, the fixed layouts of the classic kernel events TDH
has no schema for, the `Microsoft-Windows-Kernel-Network` decoder, the map-file rundown, and the
cleanup of sessions an ended instance left running. A core library over
[`native`](../native/README.md#etw-calls), which makes every ETW call, and
[`workers`](../workers/README.md), which owns the consumer threads. The counters session of the
Network tab and the Processes tab's Network column
([services](../services/README.md#network-counters)), the capture sessions
([capture](../capture/README.md)) and System's views in the module snapshot
([snapshot](../snapshot/README.md#module-snapshot)) use it.

## Public interface

| Header | Contents |
|---|---|
| `session_name.h` | `SessionName`, `ParseSessionName`, `SessionOwner` |
| `session.h` | `SessionSpec`, `Session`, `ThisProcessKey` |
| `session_backend.h` | `SessionBackend`, `TraceSession`, `StopSession`, `MakeSystemSessionBackend` |
| `session_lock.h` | `SessionLock`, `kStopLockBound` |
| `consumer.h` | `TraceSource`, `OpenRealTimeSource`, `Consumer`, `ConsumerEnded` |
| `clean_stale.h` | `CleanStale`, `SessionControl`, `StaleSessions` |
| `classic_events.h` | The FileIo, Registry, Process and RT_LostEvent event classes, their opcodes and classic flags; `ReadMapFile`, `ReadFileName` |
| `map_file_rundown.h` | `MappedView`, `RundownViews`, `RundownCounts`, `MapFileRundown`, `MakeMapFileRundownRun`, `RundownCollector`, `MapFileRundownSession`, `kMaxRundownReuse` |
| `schema_cache.h` | `SchemaCache`, `LayoutLookup` |
| `payload_reader.h` | `PayloadReader`, `FieldExtent` |
| `kernel_network.h` | `KernelNetworkSession`, `KernelNetworkDecoder`, `NetworkEvent` |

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
| `providers` | Each enabled at its level and keywords; with `stacks`, each event carries its stack; with `rundown_keywords`, the provider's state events are requested after the enable |
| `classic_flags` | `EnableFlags` of a system-logger session |
| `buffer_kib`, `minimum_buffers`, `maximum_buffers` | 1024, 64 and 1024 by default, provisional until the capture's event rates are measured; 0 is the system's choice |
| `flush_timer` | 1 s by default, whole seconds (the documented `FlushTimer` unit); 0 is the system's choice |
| `stacks` | `false` enables every provider without its stacks |

The Kernel-Network counters session keeps the system's buffer and flush settings.

## Consumer

`Consumer::Start` runs `TraceSource::Process` (`ProcessTrace` for `OpenRealTimeSource`) on a
`Workers::Dedicated` thread `qi-etw-<kind>`: `ProcessTrace` takes one real-time session per call.
`WaitEnded` waits, with a bound, for the thread's task to return, for an owner that reads what
the consumer delivered only once it has drained. A task `Workers` skips (its thread first ran past
shutdown step 2) also reads as ended: the task closure marks it when destroyed, run or not.

| Stop path | Closes the trace through |
|---|---|
| `Close`, the destructor | `TraceSource::Close` |
| Shutdown step 2 | A `std::stop_callback` on the thread's stop token |
| The session stops, or `ProcessTrace` fails | Nothing to close: `ConsumerEnded` runs once on the thread with the error |

The destructor does not wait for the thread; shutdown step 3 joins it. `RealTimeSource::Close`
takes the trace under its lock and calls `CloseTrace` outside it, so a `Close` from another thread
never waits on `ProcessTrace`. The session's owner stops the session at step 4 through its
[`SessionLock`](#session-lock).

## Session lock

`SessionLock` is held across an owner's session calls (start, update, stop), so one call runs at a
time and two starts never share a session name. It is never held across a wait for a consumer or
the capture's open-handle snapshot. `StopAll`, from shutdown step 4 (`StopAtShutdown`) and the
owner's destructor, waits `kStopLockBound` (1 s) for it and runs the owner's stop under it. Past the bound a worker is still inside a session call: `StopAll` stops the
owner's sessions by name instead and logs one WARN (`<owner>: a session call has not returned;
stop by name: <outcome>`). The step holds its owner weakly and does nothing once the owner is gone.
Lock order: this lock first; code under it takes only locks held for no call.

| Owner | Sessions | Stopped by name |
|---|---|---|
| `services::NetworkCounting` | The Kernel-Network counters session | `CounterSource::StopByName` |
| `capture::CaptureSessions` | `capture`, `kernel` | Both, by kind |
| The map-file rundown (`MakeMapFileRundownRun`) | `rundown` | `rundown` |

`SessionBackend` starts sessions (`TraceSession`: open, enable, losses, stop) and stops one by
name; `MakeSystemSessionBackend` is `Session` under this process's key, and tests use fakes.
`StopSession` stops a `TraceSession` and returns its final losses. A stop that fails while the
session runs is made again by name, with one WARN; the losses are then unknown, as they are for a
session something else stopped.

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
calls it in its start-up task, `qi.exe` in each command's.

## Schemas and payloads

`SchemaCache` keeps one `TdhGetEventInformation` answer per provider, event id, version and opcode
(classic kernel events share id 0), a failure included. Look up during the event's callback only.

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

Classic events share event id 0 and differ by opcode, so `SchemaCache` keys their layouts by
opcode too. TDH has no schema for the FileIo map events (opcodes 37-40, Observed on 26300), and
`classic_events.h` reads them by their fixed layout:

| Reader | Layout | Refused |
|---|---|---|
| `ReadMapFile` | `ViewBase`, `FileKey`, `MiscInfo`, `ViewSize` (pointer size each), `ByteOffset` (8, absent in the shorter form), `ProcessId` (4): 44 or 36 bytes with 8-byte pointers | Any other size |
| `ReadFileName` | `FileObject` (pointer size), then a UTF-16 name (the `FileIo_Name` class) up to its terminator, or to the payload's end without one | A payload that ends before the name |

A rundown's name events carry the file key where `FileIo_Name` names the file object.

## Map-file rundown

`MakeMapFileRundownRun` gives the run that lists the file views of every process, on a worker, over
a `SessionBackend`:

1. Starts system-logger session `QInternals-rundown-<pid>-<create time>` with `IMAGE_LOAD`,
   `VAMAP` and `FILE_IO_INIT` for the views, and `FILE_IO`, `DISK_FILE_IO` and `DISK_IO` for the
   file names. Without `FILE_IO` and `DISK_FILE_IO` no name event arrives (measured on 26300).
   Microsoft documents `DISK_FILE_IO` as needing `DISK_IO`, which changes nothing measured there.
   The start logs a `MapFileDCStart` (opcode 39) event per view.
2. Opens its consumer on `qi-etw-rundown` and waits, within 10 s, for the first event. A session
   stopped before `ProcessTrace` runs is assumed to deliver nothing (not measured). A consumer
   that ends first ends the run with its error.
3. Stops the session, which logs the file names (`FileRundown`, opcode 36; observed on 26300, where
   all of them come after the stop call and a longer session names no more views), and waits,
   within 10 s, for the consumer to drain it. A consumer that ends other than by that stop fails
   the run with its error, with no views.
4. `RundownCollector` names each view by the name event of its file key.

Unelevated the run fails with `ERROR_ACCESS_DENIED`; a stop ends it with `ERROR_CANCELLED`, a bound
with `ERROR_TIMEOUT`. The session's start and stop run under the rundown's `SessionLock`; both
waits run without it. Shutdown step 2 closes the trace through the consumer thread's stop token,
which cancels the run also while the consumer drains, and step 4 stops a session still running.

`RundownCounts` comes with the views: events by FileIo opcode and by other class, file keys without
a name, name payload sizes, events not decoded, `RT_LostEvent` events, the stop call's own losses,
and the times. A run is incomplete when any of these holds:

- the stop call reports lost events or buffers, or does not return its losses;
- an `RT_LostEvent` event arrived;
- a map or name event did not decode;
- no `FileRundown` event arrived.

An incomplete run returns the views it has, logs one WARN with its counts and is not kept for later
callers. Views without a name do not make a run incomplete: on 26300 a run that loses nothing names
57 % of all views and 3 of System's 40.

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

## Testing

| Test | Covers |
|---|---|
| `SessionNameTest` | A name reads back; every name `CleanStale` must leave alone is refused |
| `PayloadReaderTest` | Each sizing rule above and each failure, which every later field shares |
| `SchemaCacheTest` | One lookup per key; a failure kept |
| `KernelNetworkTest` | The eight events with their own ends; a layout or payload that moves a fixed field; other ids and providers, with no schema lookup; one lookup per key |
| `CleanStaleTest` | Over a fake list: only an ended owner's sessions stop, a reused PID included, system-logger names alike; failures reported |
| `ConsumerTest` | On `Workers` over a fake source: `Close` ends the thread without `ConsumerEnded`; a source that returns runs it once; `WaitEnded` returns once the task has, and at step 4 for a task skipped after step 2 (`Config::before_dedicated_task` holds the thread); the shutdown closes the source and leaves no `qi-` thread; a start after the shutdown began is refused |
| `ClassicEventsTest` | Each map event form for both pointer sizes, any other size refused; a name read to its terminator or, without one, to the payload's end, and a payload without a name refused |
| `SessionLockTest` | A free lock stops under it; a call held past the bound stops by name with one WARN; the step stops only while its owner exists |
| `RundownCollectorTest`, `RundownCountsTest`, `MapFileRundownTest` | Views named by their file key's name event, nameless views kept, every count; each loss alone incomplete; a caller during a run shares it, a later one starts another, a waiter's stop ends its wait; a complete result reused within the caller's period and discarded past it or the cap, an incomplete one not reused |
| `RundownRunTest` | Over a fake backend: the run names the views delivered and stops its session; losses from the stop, and views without a `FileRundown` event, returned with the views and one WARN; a failed stop made by name; a trace closed during the drain cancels the run; a consumer that fails before the first event ends the run at once with its error, and one that fails after it fails the run with no views kept |
| `EtwAdminTest` (`admin`, `qi_etw_admin_test`) | A session starts, lists, reports no loss and stops; a stop after a stop by name reads as not running; a Kernel-Network consumer receives this process's loopback traffic and `Close` ends its thread; `CleanStale` stops real-time and system-logger sessions planted for an ended process, and keeps a running process's and `QInternals-Boot`; the rundown lists System's named views (on 26300 `ntdll.dll` and `vertdll.dll` under `System32`, `ntdll.dll` under `SysWOW64`) and leaves no session, and a failure prints the Windows build, every count and System's views with their file keys (`test_support::RundownReport`); two callers share one rundown |

The `etw_payload` fuzz target, which runs `PayloadReader`, the classic readers and the capture
decoders, is described in [capture](../capture/README.md#fuzz-target).
