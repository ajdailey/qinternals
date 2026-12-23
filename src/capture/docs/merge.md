# Merge and event store

`detail::Merger` joins both channels' records into rows by query performance counter time, on
`qi-capture-merge`. `EventStore` holds the rows.

## Order

`ReorderWindow` holds each record until it is 2 s old: a real-time session delivers an event with a
measured p99 of 1.44 s after its time at a 250 ms flush. Records leave in the order time, kernel
session first, then the order their channel delivered, whichever channel arrived first.

- A record older than one already taken is late: it is placed at once, after rows of a later time,
  with `event_flag::kLate`, and sets no name.
- Past the window's record or byte bound the oldest record leaves early.
- `dropped_before` and a trailing gap become a `kDropped` row at their place: `value` is the count,
  `info` the `Channel`. A session's own losses have no place in time and stay counters.

## Joins

| Join | Key | Rule |
|---|---|---|
| Operation and completion | IRP, by the next completion before the IRP's next use and before a gap in its channel | The row has the operation's time, the completion's status and the duration between. Without one inside the window the row is stored `kUnpaired`, with no status |
| Rename, link and delete path | IRP and file object, either order, not across a gap | Sets the kind and the new path |
| File path | File object, else file key | Open objects at the start, creates, renames, `FileCreate` and `FileRundown` names. An object keeps the name it was opened by, brought up to date with later renames of that name through any object of the file |
| Registry path | Key object, else the KCB at the address | Open objects at the start, opens and creates (joined to their base key), KCB names. A value's name follows the key's path. Without the key's name the path is the end of one, `kPartialPath` |
| Process | PID and time | An instance per start. A record goes to the instance that ran at its time, so a reused PID never takes the earlier process's name |
| Command line | PID, both sessions' start records in either order | The kernel record's; one cut at 1,024 characters is read from the process, and kept when it continues the cut text and the process has the create time of the start or of the start's process list; without a known create time the cut text stays |
| Stack module | Address, in the modules loaded at the row's time | Kernel addresses use the drivers loaded during the capture |

A name ends with its object: a file object at its close or a failed create, a file key at its name's
delete, unless the key has another name by then (a rename logs the old name's delete inside the
operation), a key object at its close or a failed open, a KCB at its delete. A rename without a path
removes the old name from every object that had it. A name learned before a gap stays in use, and its rows carry `kNameBeforeGap`:
the gap can hold the event that ended it. An ended process takes no record after a gap.

- Two hard links share a file key. The key has one name, the newest, so a map row, which has the key
  alone, can show the other link's.
- A name of the open objects gives way to a name its file key learned after the start: the object can
  have been closed and used again before the sessions started.
- A rename of a directory does not change the names of the files open below it.
- A partial path stays with the key object it was opened as, and marks every row joined to it, until
  a KCB name at that address is whole. `event_text.h` shows it behind "(not captured)".
- A process listed at the start keeps its name when the kernel session's record has a byte above
  ASCII in its name: the record does not say in which code page.

Modules loaded before the capture are not known, so frames in a process that was already running have
an address and no module.

## Sources

| Rows | Source | Not captured |
|---|---|---|
| File operations | Kernel-File | Desired access, data of a query or set |
| File maps and unmaps | System logger, `VAMAP` | Result, duration, stack |
| Volume query and set, device control | System logger, minifilter callbacks (costly option); one row for each operation, however many filters report it | Result, duration, class, control code |
| Registry operations | Kernel-Registry | Desired access, value data; duration |
| Process, thread, image | Kernel-Process | Result, duration, counters at exit |
| Network | Kernel-Network | Result, duration |

The system logger's other records name things and make no row: file key names, KCB names, and the
command lines of starts and of processes running at the start. `event_text.h` gives "(not captured)"
for a field no source reports.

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

- Past the limit the oldest chunk is released. Its segment is freed with its last chunk, so a string
  only released rows name does not stay; one that a later segment also names is stored again there. A
  segment ends early when its tables pass a quarter of the limit.
- A `StoreView` keeps its chunks and segments alive past their release. `RetainedBytes` counts the
  ring only: a caller must not hold a view longer than it reads.
- `Stored` and `Discarded` count events, not markers. Rows are numbered from the store's start and
  keep their numbers.
