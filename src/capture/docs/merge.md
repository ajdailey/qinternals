# Merge and event store

`detail::Merger` joins both channels' records into rows by query performance counter time, on
`qi-capture-merge`. `EventStore` holds the rows.

## Order

`ReorderWindow` holds each record until it is 2 s old, since a real-time session can deliver an
event more than 1 s after its time. Records leave in the order time, kernel session first, then the
order their channel delivered, whichever channel arrived first.

- A record older than one already taken is late: it is placed at once, after rows of a later time,
  with `event_flag::kLate`, and sets no name. Past the window's record or byte bound the oldest
  record leaves early.
- `dropped_before` and a trailing gap become a `kDropped` row at their place.
- Events and buffers a session itself lost have no place in time. They stay counters, and no join
  sees a gap there: after a lost close and a lost create, rows have the earlier object's name.

## Joins

| Join | Key | Rule |
|---|---|---|
| Operation and completion | IRP, by the next completion before the IRP's next use and before a gap in its channel | The row has the operation's time, the completion's status and the duration between. Without one inside the window the row is stored `kUnpaired`, with no status |
| Rename, link and delete path | IRP and file object, either order, not across a gap | Sets the kind and the new path |
| File path | File object, else file key | Open files at the start, creates, renames, `FileCreate` and `FileRundown` names. An object keeps the name it was opened by, updated by later renames of that name |
| Registry path | Key object, also of the base key | [Open keys](#names-of-the-open-keys), opens and creates (joined to their base key), key name records, [control blocks](#names-from-control-blocks). A value's name follows the key's path. Without the key's name the path is the end of one, `kPartialPath`. A process [in a container](#keys-opened-in-a-container) gives no name |
| Process | PID and time | An instance per start. A record goes to the instance that ran at its time, so a reused PID never takes the earlier process's name |
| Command line | PID, both sessions' start records in either order | The kernel record's. Windows cuts it at 512 or 1,024 characters by build, so a long one is read from the process. When that fails, the cut text stays, marked `kCutCommandLine` and `kCutDetail` |
| User part of a stack | Match id, in either order | The addresses of the user part, behind the kernel part's ([below](#stacks-in-two-parts)) |
| Stack module | Address, in the modules loaded at the row's time | The images and drivers of the start's rundown, whatever the time of its record, then each load and unload. Kernel addresses use the drivers |

A name ends with its object: a file object at its close or a failed create, a file key at its name's
delete, a key object at its close or a failed open. A name learned before a gap stays in use, and
its rows carry `kNameBeforeGap`: the gap can hold the event that ended it. An ended process takes no
record after a gap.

A row can show another path of its file: two hard links share a file key, which has the newest name
alone; a file object opened before the start can have an earlier file's name when its address was
used again; a handle opened by a short name does not follow a rename; and a rename of a directory
does not change the names of the files open below it.

A partial path stays with its key object and marks every row joined to it, until a record names that
object whole. `event_text.h` shows it behind "(not captured)".

The kernel session's start rundown lists the images each process and the kernel had loaded. It goes
on after the first events, so an image of a process in the start's list names the frames of rows
with earlier times too. The kernel session's image records make no row.

## Names of the open keys

`detail::OpenKeyNames` gives out the names of the keys opened before the capture. Each key had its
name and address at one time, `OpenKeys::time`, so it had them from its last open or close before
that time on. No row is stored until every record up to that time can have arrived: 2 s after the
read, 6 s at most. Rows before a key's last open or close show no whole path.

No open key is named when a record from before the read can be missing (a gap, a loss without a
marker, a session that ended) or the read failed. One INFO line tells how many keys are named, or
why none is. A key renamed after its open and the read keeps the old name, whole, and so do the keys
below it.

## Names from control blocks

Some keys no handle names (those of protected processes) and no open names whole (those opened below
one of them). `detail::KeyBlocks` names them by their key control block, the kernel's object for one
key, which the kernel session's registry events carry with its name:

- `BlockNames` has each block's name from its create event, or from the [start's
  rundown](open-files-and-keys.md#key-rundown), to its delete.
- `OperationPairs` pairs a manifest record with the kernel events of the same thread and operation
  within 50 us (`kReachMicroseconds`), and gives a block only when every candidate agrees.
- `KeyEvidence` decides a key object's block from its paired operations, from one open or close to
  the next. A key with two blocks has no name and is counted.

The block's name replaces a missing or partial one. A whole name stays, unless the block's is below
`\REGISTRY\WC` or records of the manifest session were missing since the name was given. A key's
rows stay partial until its own block is certain, also when it is opened below a key without a name.

Names and evidence that missing records make uncertain are dropped:

| Missing | Effect |
|---|---|
| Records of the kernel session | Every block's name goes |
| Records of the manifest session | Every key's evidence goes |
| Records lost without a marker | Both |
| The rundown, or an event of it | One WARN; keys of blocks from before the capture stay unnamed |

A wrong name stays possible, whole: a key takes another one's when its operations have no kernel
event near and the other key's have one but no record. A key renamed since its block was created has
its old name, and so do the keys opened below it. One INFO line at the merge's end has the counts.

## Keys opened in a container

In a process-isolated Windows container a key opened as `\REGISTRY\MACHINE\...` can be the
container's copy, below `\REGISTRY\WC`, and the open's record has the name asked for. When the key's
control block then has a name below `\REGISTRY\WC`, `detail::ContainerProcesses` marks the process
that opened it, with every process it started. A key that a marked process opened by a whole name
has that name in the open's own row only; later rows have its control block's, or a partial path.

Rows can still have the host's name, whole: the open's own row, rows stored before the first
operation that shows the container, and those of a container's process that opens no such key and
does not descend from one that does.

## Sources

| Rows | Source | Not captured |
|---|---|---|
| File operations | Kernel-File | Desired access, data of a query or set |
| File maps and unmaps | System logger, `VAMAP` | Result, duration, stack |
| Volume query and set, device control | System logger, minifilter callbacks (costly option); one row for each operation, however many filters report it | Result, duration, class, control code |
| Registry operations | Kernel-Registry | Desired access, value data; duration |
| Process, thread, image | Kernel-Process | Result, duration, counters at exit |
| Network | Kernel-Network | Result, duration |

The system logger's other records name things and make no row: file key names and the command lines
of starts and of processes running at the start, with the images they had loaded. `event_text.h`
gives "(not captured)" for a field no source reports.

## Stacks in two parts

A file operation's stack can come in two records with one match id ([native
etw.md](../../native/docs/etw.md#stacks)). The window puts the user part's addresses behind the
kernel part's, whichever record comes first; a user part makes no row. An operation whose window
passes first keeps its kernel part, with `kHalfStack`, and is counted (`half_stacks`), as is a user
part without a stored operation (`lone_stacks`).

## Row fields

`StoredEvent` is 72 bytes. `path` is an NT path or key name; `status` is valid with `kHasStatus`.

| Kind | `value` | `value2` | `size` | `info`, `info2` | `detail` |
|---|---|---|---|---|---|
| `kFileCreate` | Open result | Share access | - | Disposition and options, attributes | - |
| `kFileRead`, `kFileWrite` | Offset | Bytes transferred | Length | - | - |
| Rename, link | Completion information | - | - | Class | New path |
| Directory | Completion information | - | - | Class | Pattern |
| Other file operations | Completion information | - | - | Class or control code | - |
| `kFileMap`, `kFileUnmap` | View size | Offset | - | - | - |
| Registry | - | - | Data size | Disposition, type or class; index | - |
| `kProcessCreate`, `kProcessStart` | The new PID in the parent's row | - | - | -, parent PID | Command line |
| `kProcessExit` | - | - | - | -, exit status | - |
| `kThreadCreate`, `kThreadExit` | Thread ID | - | - | - | - |
| `kImageLoad`, `kImageUnload` | Size | Base | - | - | - |
| Network | - | - | Bytes | Ports | - |
| `kDropped` | Records dropped | - | - | Channel | - |

## Store

`EventStore` is a ring by bytes. The merge appends; any thread reads through `View`, and neither
waits for the other.

| Part | Contents |
|---|---|
| `EventChunk`, 1 MiB | Rows, and their stacks as frame indexes. Append-only, with a published length |
| `EventSegment` | What the rows of up to 32 consecutive chunks name: strings, processes, modules, frames, each once |
| `StoreView` | The chunks of the ring at one moment and the end of the rows then |

- Past the limit the oldest chunk is released, and its segment with the segment's last chunk.
- A `StoreView` keeps its chunks and segments alive past their release. `RetainedBytes` counts the
  ring only: a caller must not hold a view longer than it reads.
- `Stored` and `Discarded` count events, not markers. Rows are numbered from the store's start and
  keep their numbers.
