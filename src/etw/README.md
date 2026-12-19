# etw

Real-time ETW sessions this process starts, one consumer thread per session, the TDH schema cache,
the event payload reader, the `Microsoft-Windows-Kernel-Network` decoder, and the cleanup of
sessions an ended instance left running. A core library over
[`native`](../native/README.md#etw-calls), which makes every ETW call, and
[`workers`](../workers/README.md), which owns the consumer threads. The counters session of the
Network tab and the Processes tab's Network column ([services](../services/README.md#network-counters))
uses it.

## Public interface

| Header | Contents |
|---|---|
| `session_name.h` | `SessionName`, `ParseSessionName`, `SessionOwner` |
| `session.h` | `SessionSpec`, `Session`, `ThisProcessKey` |
| `consumer.h` | `TraceSource`, `OpenRealTimeSource`, `Consumer`, `ConsumerEnded` |
| `clean_stale.h` | `CleanStale`, `SessionControl`, `StaleSessions` |
| `schema_cache.h` | `SchemaCache`, `LayoutLookup` |
| `payload_reader.h` | `PayloadReader`, `FieldExtent` |
| `kernel_network.h` | `KernelNetworkSession`, `KernelNetworkDecoder`, `NetworkEvent` |

## Sessions

A session is named `QInternals-<kind>-<pid>-<create time>`: its kind in lower-case ASCII letters,
then the owner's `ProcessKey` in decimal. `Session::Start` starts it in real time with the buffer
sizes and counts the system chooses; a session of that name left by an earlier start in this
process is stopped and the start made once more. `EnableProviders` comes after the consumer opens,
so the first buffers have a reader. The `Session` stops the session when destroyed or by `Stop`.

## Consumer

`Consumer::Start` runs `TraceSource::Process` (`ProcessTrace` for `OpenRealTimeSource`) on a
`Workers::Dedicated` thread `qi-etw-<kind>`: `ProcessTrace` takes one real-time session per call.

| Stop path | Closes the trace through |
|---|---|
| `Close`, the destructor | `TraceSource::Close` |
| Shutdown step 2 | A `std::stop_callback` on the thread's stop token |
| The session stops, or `ProcessTrace` fails | Nothing to close: `ConsumerEnded` runs once on the thread with the error |

Nothing waits for the thread; shutdown step 3 joins it. `RealTimeSource::Close` takes the trace
under its lock and calls `CloseTrace` outside it, so a `Close` from another thread never waits on
`ProcessTrace`. The session's owner stops the session at step 4: `NetworkCounting` registers
`Phase::kStopSessions`. A worker still inside a session call 1 s into that step leaves the
session to be stopped by its name.

## Stale sessions

A process that ends without its shutdown leaves its real-time sessions running. `CleanStale` lists
the sessions (`QueryAllTracesW`) and stops each one `ParseSessionName` reads whose owner no longer
exists: no process has that PID, the process with it was created at another time, or it has an exit
time (another handle keeps an exited process open). A running second instance keeps its sessions,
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
| `CleanStaleTest` | Over a fake list: only an ended owner's sessions stop, a reused PID included; failures reported |
| `ConsumerTest` | On `Workers` over a fake source: `Close` ends the thread without `ConsumerEnded`; a source that returns runs it once; the shutdown closes the source and leaves no `qi-` thread; a start after the shutdown began is refused |
| `FuzzCorpusTest` | Each `etw_payload` seed, one per data event, through the harness to its decoded event |
| `EtwAdminTest` (`admin`, `qi_etw_admin_test`) | A session starts, lists, reports no loss and stops; a Kernel-Network consumer receives this process's loopback traffic and `Close` ends its thread; `CleanStale` stops a session planted for an ended process and keeps a running process's |

The `etw_payload` fuzz target (`fuzz/etw_payload`) describes a layout and a payload in its input
(`etw_payload_input.h`) and runs `PayloadReader` and the decoder over them.
