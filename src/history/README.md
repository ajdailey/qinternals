# history

Counter rings for the system and each process, and the ambient task that fills them. A core
library over `snapshot` and `workers`. The published values (samples, slices and `Latest`, in
`published.h`) are in `model/include`, the `history_model` library, which controllers reach
through `services`.

## Counter history

`CounterHistory::Append(processes, system)` adds one sample to the system ring, to each
per-processor ring and to the ring of every process in the snapshot. Each ring keeps `capacity`
samples (3,600: one hour at the 1 s interval), oldest dropped. A process ring starts at the
process's first snapshot; its first sample has `deltas_known` false and CPU and I/O 0. Sizes are
KiB in 32 bits, saturated at 4 TiB; `memory_known` is false, and both sizes 0, when the process
list had no private bytes or working set (the Toolhelp32 list on a process it cannot open).

| Process ring | When |
|---|---|
| Freed | Its process has been absent for `capacity` appends |
| Evicted | A new process would pass `max_processes` (1,024): the ring absent longest goes first. With every tracked process present, the new process gets no ring |

1,024 full rings take 74 MB (computed); a ring's storage grows with its samples.

`System` and `Process` return immutable copies, oldest first, with `last_tick`, the number of the
`Append` that wrote the last sample; earlier samples are the ticks before it. A reader holds
`mutex_` while it copies a slice.

`Append` runs one call at a time. It must allocate and free outside `mutex_`, which it holds only to
change the maps and write one sample per ring.

## Ambient refresh

`AmbientRefresh` is the ambient tier: `Start(interval)` runs `Workers::Every` on the I/O pool, and
each run takes the process and system snapshots, appends them to the history and publishes them
(`latest`). Runs do not overlap: a timer run that finds another in progress skips. `SetColumns`
changes the per-process columns from the next run; they start as the user, the image path and the
GDI and USER counts.

The constructor starts the `qi-sid` thread (`Workers::DedicatedAbandonable`), which looks up the
account names the process snapshot queues, so a slow lookup delays no run; one blocked at shutdown
is left to end with the process, logged at INFO.

`SetPublished` installs the one listener each successful run calls with the published pair, on
the run's worker thread and outside every lock of the class; `services` posts from it to the
controller thread.

`RunNow(stop)` runs one run on the calling worker: it waits for a run in progress, then runs,
publishes and calls the listener. It returns the pair or the process snapshot's error,
ERROR_CANCELLED when `stop` comes first. Refresh Now is `RunNow` on the I/O pool.

The constructor registers a `Phase::kRelease` shutdown step that closes the process handle cache.
Every task and the step hold the shared state, not the object: both can run after the object is
gone.

`qinternals.exe` makes its `AmbientRefresh` on the start-up worker, over the sources the probes
allow, and starts the timer once the window is open.
