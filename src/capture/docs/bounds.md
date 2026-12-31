# Bounds

Every limit of [`capture`](../README.md) with what happens past it, and the memory they allow.

| Bound | Value | Past it |
|---|---|---|
| Records, kernel channel | 1,048,576 (128 MiB): 4.5 s at 230,000 a second, provisional | Dropped, with a gap marker |
| Parts, kernel channel | 32 MiB: 24 s at 230,000 a second and 6 bytes a record, provisional | Dropped, with a gap marker |
| Records, manifest channel | 262,144 (32 MiB): 2.6 s at 100,000 a second, provisional | Dropped, with a gap marker |
| Parts, manifest channel | 64 MiB: 4.0 s at 100,000 a second and 165 bytes a record, provisional | Dropped, with a gap marker |
| Parts per record | 128 KiB | Counted oversized, not stored |
| Key rundown at a start | 1 s for its consumer's thread to run, 2 s for it to drain | No names from it, one WARN |
| Open files, and open keys | 262,144 objects, 256 MiB of names and 10 s for each of the two; 50 ms a file name query, one query an object, and 20 objects given up a process | The rest unnamed; `incomplete` says why, or `given_up` counts the queries and `not_queried` the handles after them |
| Consumer wait at stop | 7.5 s for both consumers (`stop_bound` less the merge's 2.5 s), without the session lock | The trace is closed, the trailing gap unknown; the thread is joined at shutdown |
| Reorder window | 2 s, at a start until up to 6 s after the read of the open keys; 1,048,576 records, 256 MiB of parts and joined texts | By time: placed late and counted (`late`). By size: the oldest stored early and counted (`early`) |
| Key opens and closes that leave the window before the open keys are read | 1,048,576 (16 MiB) | No open key is named |
| Name tables (file objects, file keys, key objects) | 524,288 names and 64 MiB of text each | The one unused longest goes, counted (`names_evicted`) |
| Registry operations to pair | 1,048,576 of both sessions | All that is known of the control blocks of key objects goes, counted (`names_evicted`) |
| Key objects with a control block | 524,288 | The same |
| Key control blocks | 262,144 names, 64 MiB of text | The name is refused, counted (`names_evicted`) |
| File renames | 16,384, 8 MiB of names; one object follows at most the last 256 of its file | The oldest goes, counted (`names_evicted`): objects opened before it keep the old name |
| Renames without a completion | 256, one a file key | The oldest goes, counted (`names_evicted`): its file keeps the old name |
| Threads in a filter pass | 4,096 | The one silent longest goes, counted (`filter_threads_evicted`): its operation in progress can have a second row |
| Command lines waiting to be read | 4,096; 250 ms a read, and a process whose read was given up not again for 60 s | Not read: the record keeps the cut text, marked `kCutCommandLine` and `kCutDetail` |
| Process instances | 65,536, 64 MiB of images and command lines | The one ended first goes, then the oldest, counted (`processes_evicted`) |
| Loaded modules, all processes | 262,144, 64 MiB of paths | The load is not kept, counted (`modules_refused`): its frames have no module |
| Event store | `StoreLimits::bytes`; by default an eighth of the physical memory, at most 1 GiB; at least 8 MiB | The oldest chunk is released, its rows counted `discarded` |
| Frames in a segment of the store | 1,048,576; its frame index at most 48 MiB | A new segment, whose index starts with room for as many frames while that takes at most a sixteenth of the store's bytes |
| Index of a segment's stack parts | A thirty-second of the store's bytes: 32 MiB at 1 GiB | It takes no more parts: a new one's frames are looked up one by one, a known one's still as a whole. The index counts toward the store's bytes and can end a segment earlier, so the store can hold fewer rows |
| Frames per stored stack, and per part of one | 256 | Cut |
| The two parts of a stack | The reorder window | The row keeps the kernel part, marked `kHalfStack` and counted (`half_stacks`); the user part is dropped, counted (`lone_stacks`) |
| Stored string | 65,535 characters | Cut |
| Texts a CSV export keeps of a segment | 32 MiB each of frames, paths and processes, 33 MiB of their indexes; 1 MiB a text | The cache is cleared and its texts are built again; a longer text is not kept |
| Tables of the segment being saved | About 30 bytes for each string, process, module and frame its rows name, computed: 30 MiB for the 1,048,576 frames of a full segment | Freed with the segment |
| A section of a capture file | 1 MiB uncompressed; three buffers of it while saving, two while loading | The writer starts another; the reader refuses the file |
| A capture file being loaded | `QicLimits`: 2 GiB of content, 2 GiB in memory as `StoreBytes` counts, 65,536 sections | `ERROR_FILE_TOO_LARGE`; for the sections `ERROR_FILE_CORRUPT` |
| Consumers attaching at a stop | 250 ms after each `ProcessTrace` call (`attach_bound`) | The session is stopped; a consumer that fails reads as not drained |
| Capture stop | `stop_bound` (10 s) for the consumers, the merge and its thread's end; a shutdown during it ends it at once | `Stop` returns false with the reason |
| Capture start after a stop | 1 s for the last run's threads | `Start` fails with `ERROR_INVALID_STATE` |
| Session lock at shutdown step 4 | 1 s, shared with the process's other sessions | Both sessions stopped by name, one WARN |
| Session buffers | 1 MiB, 64 to 1024 (64 MiB to 1 GiB of nonpaged pool per session), flush 1 s, provisional | The session counts lost events |

A manifest record's 165 bytes are computed from 26300's figures: a mean stack of 28 frames (226
bytes) for an operation, none for a completion, and one user part of a stack in 15 records. The
kernel channel's 6 bytes count the names, which few of its records have. Records and parts fill at
the same time only where the mean is higher: 256 bytes and 32.

The memory outside the store is bounded by about 1.5 GiB as counted, and the names of the open files
and keys, computed from the bounds above. `MergeBytes` counts entries and texts, not the heap's own
cost of each: a name's control block, string object and heap header, tens of MiB for each full name
table. `CaptureView::merge_bytes` has what is in use:

| `MergeBytes` | At most |
|---|---|
| `window` | 524 MiB: 204 MiB of slots, 256 MiB of parts, 64 MiB of indexes |
| `names` | 620 MiB: about 104 MiB a table, 10 MiB of renames; 102 MiB of control blocks, 108 MiB of key objects, 88 MiB of operations to pair; for the first seconds also 262,144 names of open keys |
| `processes` | 160 MiB, modules included |
| `filter_passes` | 1 MiB |
| `channels` | 256 MiB: 160 MiB kernel, 96 MiB manifest, allocated at the start, freed with the merge |
| `open_objects` | 262,144 names, freed with the merge |

Two parts of `names` come on top of its 620 MiB:

- About 640 bytes for each thread, operation and session with a registry event in the window. The
  bound of the operations is the only one: 640 MiB if each had a thread or operation of its own.
- 144 bytes for each open and close of a key in the window, at most 144 MiB. `MergeBytes` leaves
  them out.

A name that several entries share counts once for each. The window's slots, 1,024 to a block, are
freed as blocks empty, but for 32 blocks (6 MiB), while records stay held; its indexes shrink with
their entries.
