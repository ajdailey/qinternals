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
  `info` the `Channel`.
- Events and buffers a session itself lost have no place in time. They stay counters, and no join
  sees a gap there: after a lost close and a lost create, rows have the earlier object's name,
  without `kNameBeforeGap`.

## Joins

| Join | Key | Rule |
|---|---|---|
| Operation and completion | IRP, by the next completion before the IRP's next use and before a gap in its channel | The row has the operation's time, the completion's status and the duration between. Without one inside the window the row is stored `kUnpaired`, with no status |
| Rename, link and delete path | IRP and file object, either order, not across a gap | Sets the kind and the new path |
| File path | File object, else file key | Open files at the start, creates, renames, `FileCreate` and `FileRundown` names. An object keeps the name it was opened by, brought up to date with later renames of that name through any object of the file |
| Registry path | Key object, also of the base key | [Open keys](#names-of-the-open-keys), opens and creates (joined to their base key), key name records. A value's name follows the key's path. Without the key's name the path is the end of one, `kPartialPath`. A process [in a container](#keys-opened-in-a-container) gives no name |
| Process | PID and time | An instance per start. A record goes to the instance that ran at its time, so a reused PID never takes the earlier process's name |
| Command line | PID, both sessions' start records in either order | The kernel record's. Windows cuts it at 512 or 1,024 characters by build, so one of 511 or more is read from the process, and kept when it continues the record's text and the process has the create time of the start or of the start's process list. Otherwise the record's text stays, and at a length that can be a cut one (511, 512, 1,023, 1,024) the process's rows carry `kCutCommandLine` and the rows with it in their detail `kCutDetail` |
| User part of a stack | Match id, in either order | The addresses of the user part, behind the kernel part's ([below](#stacks-in-two-parts)) |
| Stack module | Address, in the modules loaded at the row's time | The images and drivers of the start's rundown, whatever the time of its record, then each load and unload. A kernel session's load or unload that comes late changes nothing. Kernel addresses use the drivers |

A name ends with its object: a file object at its close, or at a create that failed or has no path,
a file key at its name's delete, a key object at its close or a failed open. A rename logs the old
name's delete inside the operation, which ends nothing: a delete between the rename and its
completion, or of the name the rename took from the key. Any other delete ends the key's name
whatever its spelling, as a file opened by its short name is deleted by its long one. A rename whose
completion was lost takes every delete of its old name as its own, since both sessions report one. A
rename without a path removes the old name from every object that had it. A name learned before a
gap stays in use, and its rows carry `kNameBeforeGap`: the gap can hold the event that ended it. An
ended process takes no record after a gap.

- A rename that failed and whose completion was lost keeps the file's name past the file's own
  delete, until the key's next name.
- Two hard links share a file key. The key has one name, the newest, so a map row, which has the key
  alone, can show the other link's. The delete of the link whose name the key has leaves the key
  without a name until the next open, although the other link stays.
- A name of the open files gives way to a name its file key learned after the start when the two
  end in different file names, case aside: the object can have been closed and used again before the
  sessions started. With one file name it stays, as the key's is then another hard link's or an
  earlier path of the file. A link with another file name still takes its place. An object
  that another file used again before the sessions started shows the earlier file's path, whole:
  - Until its file key has a name, and always for an object without a file key (a pipe, a device).
  - For the object's life when the new file has the same name in another folder.
- A late registry record takes no name that was learned after its time.
- A rename whose completion was lost can have failed. It is applied when the key's next name is its
  target, and dropped when that is another name.
- A handle opened by a file's short name does not follow a rename.
- A rename of a directory does not change the names of the files open below it.
- A partial path stays with the key object it was opened as, and marks every row joined to it, until
  a record names that object whole. `event_text.h` shows it behind "(not captured)".
- A process listed at the start keeps its name when the kernel session's record has a byte above
  ASCII in its name: the record does not say in which code page.

The kernel session's start rundown lists the images each process and the kernel had loaded, with
their NT paths. It goes on after the first events, so an image of a process in the start's list
applies when its record arrives, inside the 2 s window: it names the frames of rows with earlier
times too. An address that held another image, unloaded before the rundown came to the process, then
has the listed one's name in rows before that unload. The images of any other process apply at their
time.

- A listed image that overlaps one known already is older and left out.
- The process's own image gives its path to a process known by file name only.
- A listed process that exited before the sessions started, and whose PID another process has: the
  other one's rundown record moves the images to it.
- The kernel session's loads and unloads make no row. They cover the time before the manifest
  providers started; a load that the manifest session reported first adds nothing. When the kernel
  session's unload comes first, the manifest session's row still has the path, for the last 64
  unloads.

## Names of the open keys

`detail::OpenKeyNames` gives out the names of the keys opened before the capture. Each key had its
name and address at one time, `OpenKeys::time`, while the registry provider ran, so it had them from
its last open or close before that time on.

1. No row is stored until 2 s after the read, when a manifest record 2 s newer than the read has
   arrived, so that the ones from before it have too, and the merge has polled the losses. Without
   such a record or poll by 6 s after the read, or 2 s into a stop's drain, the wait ends and no key
   is named. Both bounds go by the clock, whatever still waits in the channels. A stop that has
   drained needs no such record.
2. The held records then give each key's last open or close up to the read. The key takes its name
   once that record is stored, or at once without one. Rows before it, of whatever key had the
   address, show no whole path.
3. The read's name replaces the one an earlier open gave, whole or partial. An open or a close after
   the read has its usual effect. An open with a relative name just after the read replaces a whole
   name by a partial one, also when it is of the object the read had named.

With a gap of the manifest channel before the read, the names wait until its marker is stored. No
open key is named when:

- The manifest channel has a gap after the read, up to when the names are given out.
- The read failed. Handles it did not reach or could not duplicate have no name.
- No registry record is as old as the read: the provider may have started after it.
- A record was lost without a marker: events or buffers of a session, or one that could not be
  decoded. Or a session ended by itself before the names were settled.

One INFO line tells how many keys are named, and how many handles were refused to a key that no
other handle named, or why no key is named.

- Past the window's size the oldest rows are stored before the names come, without a whole path.
- When the close of one key and the open of the next at its address both arrive after manifest
  records more than 2 s newer, the first key's rows before its close can have the next one's whole
  path. With one of them in time no path is wrong.
- A key renamed after its open and the read keeps the old name, whole, and so do the keys below it.

## Keys opened in a container

In a process-isolated Windows container a key opened as `\REGISTRY\MACHINE\...` can be the
container's copy, below `\REGISTRY\WC`, and the open's record has the name asked for. An open or
create with a relative name that ends in `STATUS_REPARSE_GLOBAL` (0x368) shows such a process.
`detail::ContainerProcesses` marks it when the record arrives, with every process it started, before
or after.

- A key that a marked process opened gives no name to a row, nor to an open below it: the path is
  partial. The open's own row keeps the name asked for.
- The names of the start's read, of key name records and of other processes' opens stay.
- The mark ends with the process: the next one with its PID has none. Once a process is marked, an
  evicted one counts as marked.

These rows can still have the host's name, whole:

- Rows stored before the mark: more than 2 s before the first such open.
- Rows of a container's process that makes no such open and does not descend from one that does, as
  far as the start's list and the start records tell.
- A key that an unmarked process opened below one that a process marked later had opened.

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
- A user part whose operation is stored, was dropped or never came is dropped and counted
  (`lone_stacks`).
- Where Windows refused the stack filter, completions have two parts as well. Such a record keeps
  its match id without the stack, so its user part ends with it uncounted.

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

- A stack is looked up as its kernel and its user part before its frames are. `StackIndex` knows a
  part of the segment by its addresses and the version of its half's module list
  (`ModuleVersions`): each load, unload and replacement gives a list a number that no other list
  has. So a part with a module loaded, unloaded or replaced since, or of another process, is
  another one, and its frames are looked up one by one.
- Past the limit the oldest chunk is released. Its segment is freed with its last chunk, so a string
  only released rows name does not stay; one that a later segment also names is stored again there. A
  segment ends early when its tables pass a quarter of the limit.
- A `StoreView` keeps its chunks and segments alive past their release. `RetainedBytes` counts the
  ring only: a caller must not hold a view longer than it reads.
- `Stored` and `Discarded` count events, not markers. Rows are numbered from the store's start and
  keep their numbers.
