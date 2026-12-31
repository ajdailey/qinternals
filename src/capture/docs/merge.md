# Merge and event store

`detail::Merger` joins both channels' records into rows by query performance counter time, on
`qi-capture-merge`. `EventStore` holds the rows.

## Order

`ReorderWindow` holds each record until it is 2 s old, since a real-time session can deliver an
event more than 1 s after its time. Records leave in the order time, kernel session first, then the
order their channel delivered, whichever channel arrived first.

- A record older than one already taken is late: it is placed at once, after rows of a later time,
  with `event_flag::kLate`, and sets no name.
- Past the window's record or byte bound the oldest record leaves early.
- `dropped_before` and a trailing gap become a `kDropped` row at their place: `value` is the count,
  `info` the `Channel`.
- Events and buffers a session itself lost have no place in time. They stay counters, and no join
  sees a gap there: after a lost close and a lost create, rows have the earlier object's name.

## Joins

| Join | Key | Rule |
|---|---|---|
| Operation and completion | IRP, by the next completion before the IRP's next use and before a gap in its channel | The row has the operation's time, the completion's status and the duration between. Without one inside the window the row is stored `kUnpaired`, with no status |
| Rename, link and delete path | IRP and file object, either order, not across a gap | Sets the kind and the new path |
| File path | File object, else file key | Open files at the start, creates, renames, `FileCreate` and `FileRundown` names. An object keeps the name it was opened by, brought up to date with later renames of that name through any object of the file |
| Registry path | Key object, also of the base key | [Open keys](#names-of-the-open-keys), opens and creates (joined to their base key), key name records, [control blocks](#names-from-control-blocks). A value's name follows the key's path. Without the key's name the path is the end of one, `kPartialPath`. A process [in a container](#keys-opened-in-a-container) gives no name |
| Process | PID and time | An instance per start. A record goes to the instance that ran at its time, so a reused PID never takes the earlier process's name |
| Command line | PID, both sessions' start records in either order | The kernel record's. Windows cuts it at 512 or 1,024 characters by build, so a long one is read from the process and kept when it continues the record's text and the process is the same one. Otherwise the record's text stays, and at a length that can be a cut one the process's rows carry `kCutCommandLine` and the rows with it in their detail `kCutDetail` |
| User part of a stack | Match id, in either order | The addresses of the user part, behind the kernel part's ([below](#stacks-in-two-parts)) |
| Stack module | Address, in the modules loaded at the row's time | The images and drivers of the start's rundown, whatever the time of its record, then each load and unload. Kernel addresses use the drivers |

A name ends with its object: a file object at its close, or at a create that failed or has no path,
a file key at its name's delete, a key object at its close or a failed open. A rename logs the old
name's delete inside the operation, which ends nothing. A name learned before a gap stays in use,
and its rows carry `kNameBeforeGap`: the gap can hold the event that ended it. An ended process
takes no record after a gap.

A row's path can be another one than the file's or key's in these cases:

- Two hard links share a file key, which has the newest name alone. A map row has only the key, so
  it can show the other link's name.
- A file object opened before the start whose object another file used again before the sessions
  started can show the earlier file's path. A name its file key learned after the start replaces it
  when the file names differ.
- A handle opened by a file's short name does not follow a rename, and a rename of a directory does
  not change the names of the files open below it.

A rename whose completion was lost is applied when the key's next name is its target, and dropped
when that is another name.

A partial path stays with the key object it was opened as, and marks every row joined to it, until a
record names that object whole. `event_text.h` shows it behind "(not captured)".

The kernel session's start rundown lists the images each process and the kernel had loaded, with
their NT paths. It goes on after the first events, so an image of a process in the start's list
applies when its record arrives and names the frames of rows with earlier times too. The images of
any other process apply at their time. A process known by file name only takes the path of its own
image.

The kernel session's loads and unloads make no row. They cover the time before the manifest
providers started; a load that the manifest session reported first adds nothing.

## Names of the open keys

`detail::OpenKeyNames` gives out the names of the keys opened before the capture. Each key had its
name and address at one time, `OpenKeys::time`, while the registry provider ran, so it had them from
its last open or close before that time on.

1. No row is stored until 2 s after the read, when a manifest record 2 s newer than the read has
   arrived and the merge has polled the losses. Without them by 6 s after the read, or 2 s into a
   stop's drain, the wait ends and no key is named.
2. The held records then give each key's last open or close up to the read. The key takes its name
   once that record is stored, or at once without one. Rows before it show no whole path.
3. The read's name replaces a partial one an earlier open gave, and from the read's time on a whole
   one that differs. An open or a close after the read has its usual effect.

No open key is named when:

- The manifest channel has a gap after the read, up to when the names are given out.
- The read failed.
- No registry record is as old as the read: the provider may have started after it.
- A record was lost without a marker, or a session ended by itself before the names were settled.

One INFO line tells how many keys are named, or why none is. A key renamed after its open and the
read keeps the old name, whole, and so do the keys below it.

## Names from control blocks

Some keys no handle names (those of protected processes) and no open names whole (those opened below
one of them). `detail::KeyBlocks` names them by their key control block, the kernel's object for one
key, which the kernel session's registry events carry with its name. Its records of blocks and
operations go to `KeyBlocks` as they arrive and are not held.

1. **Block names** (`BlockNames`). A block has the name of its create event from then to its delete.
   One from before the capture has its name from the rundown that Windows gives when a registry
   session stops: `KeyRundown` starts and stops one at the capture's start, before the open keys are
   read. A block that an event names before the rundown takes nothing from it.
2. **Pairs** (`OperationPairs`). A manifest record and a kernel event can be one operation when both
   have the same thread and operation and lie within 50 us (`kReachMicroseconds`). The record takes
   the block when all kernel events in its reach have that block, and all records in reach of those
   are on its key object. An open by a whole name is never paired: its event has another key's
   block.
3. **Evidence** (`KeyEvidence`), for each key object from one open or close to the next. The base
   key of one paired open below it is enough. Of other operations two (`kAgreeing`) must have the
   same block and none another one. A key with two blocks has no name and is counted. Records that
   share events, as in a loop on one key, count as one answer.
4. The operations still held count too, but for those of the last 500 ms, whose event in the other
   session can still come.

A wrong name stays possible, whole: a key takes another one's when its operations have no kernel
event near and the other key's have one but no record.

The block's name replaces a missing or partial one. A whole name stays, unless the block's is below
`\REGISTRY\WC` or records of the manifest session were missing since the name was given.

| Missing | Effect |
|---|---|
| Records of the kernel session | Every block's name goes. Later creates name again; the rundown does not |
| Records of the manifest session | Every key's evidence goes |
| Records lost without a marker | Both, when the merge sees the count rise |
| The rundown fails, or loses an event | One WARN; keys of blocks from before the capture stay unnamed |
| A bound (1,048,576 operations, 524,288 keys) | Everything goes, counted in `names_evicted` |
| A bound of the names (262,144 blocks, 64 MiB of text) | The name is refused, counted in `names_evicted` |

After missing records no operation of the next 2 s is paired or named; without a marker, none from
before the merge saw the count rise. A name given before stays in use until the key's block is
certain again, and its rows carry `kNameBeforeGap`.

One INFO line at the merge's end has the counts: the rundown's names, the keys with two blocks, the
processes marked as a [container's](#keys-opened-in-a-container), the names refused, and the keys
whose whole name differs from their block's. A difference alone tells no error: a key opened through
a link such as `CurrentControlSet`, or renamed, has two names.

- A key's rows stay partial until its own control block is certain, also when it is opened below a
  key without a name.
- A block keeps the name of its create. A key renamed since then has its old name from its block,
  whole, and so do the keys opened below it.

## Keys opened in a container

In a process-isolated Windows container a key opened as `\REGISTRY\MACHINE\...` can be the
container's copy, below `\REGISTRY\WC`, and the open's record has the name asked for. When the key's
control block then has a name below `\REGISTRY\WC`, the process that opened it runs in a container.
`detail::ContainerProcesses` marks it, with every process it started, before or after. A process
that asked for the copy itself is not marked: services of the host do.

- A key that a marked process opened by a whole name has that name in the open's own row only. Later
  rows have its control block's, or a partial path; so do keys opened below it, by any process.
- The names of the start's read, of key name records, of control blocks and of other processes'
  opens stay, also for the keys that a marked process opens below them.
- The mark ends with the process: the next one with its PID has none. An evicted process counts as
  marked once any process is. A mark stays when the evidence for it turns: names are missing then,
  none is wrong.

These rows can still have the host's name, whole:

- The open's own row, which has the name asked for.
- Rows stored before the first operation that shows the container.
- Rows of a container's process that opens no such key and does not descend from one that does, as
  far as the start's list and the start records tell.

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
etw.md](../../native/docs/etw.md#stacks)). The window finds the other part by that id, whichever
record comes first, and puts the user part's addresses behind the kernel part's. A user part makes
no row. As an id is unique in its session, a gap between the two records does not keep them apart.

- An operation whose window passes first keeps its kernel part, with `kHalfStack`, and is counted
  (`half_stacks`).
- A user part without a stored operation is dropped and counted (`lone_stacks`).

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

- `StackIndex` knows a part of a stack by its addresses and the version of its half's module list
  (`ModuleVersions`), so a part with a module loaded, unloaded or replaced since, or of another
  process, is another one.
- Past the limit the oldest chunk is released. Its segment is freed with its last chunk, so a string
  only released rows name does not stay; one that a later segment also names is stored again there. A
  segment ends early when its tables pass a quarter of the limit.
- A `StoreView` keeps its chunks and segments alive past their release. `RetainedBytes` counts the
  ring only: a caller must not hold a view longer than it reads.
- `Stored` and `Discarded` count events, not markers. Rows are numbered from the store's start and
  keep their numbers.
