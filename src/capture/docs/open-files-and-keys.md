# Open files, open keys and the key rundown

What [`capture`](../README.md) reads at a start to name objects opened before it.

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
| An address used again | The name can be that of a closed file, also in another folder or before the new file has a name ([rule](merge.md#joins)) | Not possible: see below |

The system's backend adds the running processes with their images (`OpenObjects::processes`).

`ReadKeys` keeps the duplicate each name was read from, takes the time (`OpenKeys::time`), reads the
handle table again and looks up its own handles there (`detail::ObjectsOf`), then closes them. A key
with an open handle stays at its address, so each name and address belong together at that time,
whatever became of the listed handle. A key is named through the first of its handles, in any
process, that can be duplicated. One that only a protected process or System has open, which refuse
`PROCESS_DUP_HANDLE`, has no name here; `OpenKeys::refused` counts such keys, without those
closed during the read. Their control blocks can name them
([merge.md](merge.md#names-from-control-blocks)). While the duplicates are open, a registry hive
with one of those keys cannot be unloaded.

The read's own registry operations have no row. A process that closes its last handle to a key
during the read has no row for that close.

## Key rundown

`detail::KeyRundown::Read` gives the names of the key control blocks in use, for the keys no handle
names. Windows lists them when a session with the `REGISTRY` flag stops, and the capture's own
kernel session stops at its end. `Start` runs it before `ReadKeys`:

1. `etw::RundownSession` ([etw](../../etw/README.md#rundown-session)) starts the session, with 32 to
   128 buffers of 256 KiB, waits up to 1 s for its consumer's thread to call `ProcessTrace`, then up
   to 20 ms for an event, and stops it.
2. The events with opcodes 24 and 25 give block, time and name, on the consumer's thread.
3. A failed run, a loss (events, buffers, an `RT_LostEvent` event or one that does not decode) or a
   stop without its losses gives no name and one WARN. The capture goes on.

Measured on 26300: 4,747 to 5,219 names in five runs, and a start about 0.35 s longer at a light
load. The waits add at most 3.02 s, without names then: 1 s for the thread, 20 ms, and 2 s for the
consumer to drain.
