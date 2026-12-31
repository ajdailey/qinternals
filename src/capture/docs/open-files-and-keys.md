# Open files, open keys and the key rundown

What [`capture`](../README.md) reads at a start to name objects opened before it.

## Open files and keys

`MakeSystemOpenObjects` reads the handle table (`snapshot::HandleSnapshotter`) and names each object
once through `names::NameResolver`, keyed by kernel object address, so the merge names operations on
handles opened before the capture. A read that is cut short says why in `incomplete`. A standard
user's table withholds object addresses, so unelevated a read is empty.

| | `ReadFiles`: `OpenObjects` | `ReadKeys`: `OpenKeys` |
|---|---|---|
| When | Before the sessions | Once the providers are enabled and the merge runs |
| Name query | On the program's `qi-names` worker, 50 ms each: a handle with a synchronous read pending never answers. Those given up are counted and logged once a start | On the calling thread |
| Address | The listed handle's | That of QInternals' own duplicate |
| An address used again | The name can be that of a closed file, also in another folder or before the new file has a name ([rule](merge.md#joins)) | Not possible: see below |

`ReadKeys` keeps the duplicate each name was read from while it looks up its own handles in a second
handle table. A key with an open handle stays at its address, so each name and address belong
together at `OpenKeys::time`. A key that only a protected process or System has open, which refuse
`PROCESS_DUP_HANDLE`, has no name here and is counted in `OpenKeys::refused`; its control block can
name it ([merge.md](merge.md#names-from-control-blocks)). While the duplicates are open, a registry
hive with one of those keys cannot be unloaded. The read's own registry operations have no row.

## Key rundown

`detail::KeyRundown::Read` gives the names of the key control blocks in use, for the keys no handle
names. Windows lists them when a session with the `REGISTRY` flag stops, and the capture's own
kernel session stops at its end. `Start` therefore runs one `etw::RundownSession`
([etw](../../etw/README.md#rundown-session)) before `ReadKeys`, which adds at most 3.02 s to a
start. A failed run or any loss gives no name and one WARN; the capture goes on.
