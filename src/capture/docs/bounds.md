# Bounds

Every limit of [`capture`](../README.md) with what happens past it, and the memory they allow.

| Bound | Value | Past it |
|---|---|---|
| Records, kernel channel | 1,048,576 (128 MiB), provisional | Dropped, with a gap marker |
| Parts, kernel channel | 32 MiB, provisional | Dropped, with a gap marker |
| Records, manifest channel | 262,144 (32 MiB), provisional | Dropped, with a gap marker |
| Parts, manifest channel | 64 MiB, provisional | Dropped, with a gap marker |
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
| Frames in a segment of the store | 1,048,576 | A new segment |
| Index of a segment's stack parts | A thirty-second of the store's bytes | It takes no more parts: a new one's frames are looked up one by one, a known one's still as a whole |
| Frames per stored stack, and per part of one | 256 | Cut |
| The two parts of a stack | The reorder window | The row keeps the kernel part, marked `kHalfStack` and counted (`half_stacks`); the user part is dropped, counted (`lone_stacks`) |
| Stored string | 65,535 characters | Cut |
| Texts a CSV export keeps of a segment | 32 MiB each of frames, paths and processes; 1 MiB a text | The cache is cleared and its texts are built again; a longer text is not kept |
| A section of a capture file | 1 MiB uncompressed; three buffers of it while saving, two while loading | The writer starts another; the reader refuses the file |
| A capture file being loaded | `QicLimits`: 2 GiB of content, 2 GiB in memory as `StoreBytes` counts, 65,536 sections | `ERROR_FILE_TOO_LARGE`; for the sections `ERROR_FILE_CORRUPT` |
| Consumers attaching at a stop | 250 ms after each `ProcessTrace` call (`attach_bound`) | The session is stopped; a consumer that fails reads as not drained |
| Capture stop | `stop_bound` (10 s) for the consumers, the merge and its thread's end; a shutdown during it ends it at once | `Stop` returns false with the reason |
| Capture start after a stop | 1 s for the last run's threads | `Start` fails with `ERROR_INVALID_STATE` |
| Session lock at shutdown step 4 | 1 s, shared with the process's other sessions | Both sessions stopped by name, one WARN |
| Session buffers | 1 MiB, 64 to 1024 (64 MiB to 1 GiB of nonpaged pool per session), flush 1 s, provisional | The session counts lost events |

At the provisional rates, 230,000 records a second in the kernel channel and 100,000 in the manifest
one, a channel's records fill before its parts do.

The memory outside the store is bounded by about 1.5 GiB as counted, and the names of the open files
and keys. `MergeBytes` counts entries and texts, not the heap's own cost of each.
`CaptureView::merge_bytes` has what is in use:

| `MergeBytes` | At most |
|---|---|
| `window` | 524 MiB |
| `names` | 620 MiB, and what a busy registry adds: about 640 bytes for each thread, operation and session with a registry event in the window |
| `processes` | 160 MiB, modules included |
| `filter_passes` | 1 MiB |
| `channels` | 256 MiB, allocated at the start, freed with the merge |
| `open_objects` | 262,144 names, freed with the merge |
