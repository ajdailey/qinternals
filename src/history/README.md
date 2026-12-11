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
| Evicted | A new process would pass `max_processes` (1,024): the ring absent longest goes first |
| Never made | Every tracked process is present at the cap: the new process gets no ring, and each append that refuses it adds one to `untracked` |

A ring's storage starts at 16 samples and doubles up to `capacity`, so a short-lived process
costs 320 bytes; 1,024 full rings of 3,600 20-byte samples take 74 MB (computed, not measured).

`System` and `Process` return immutable copies, oldest first, with `last_tick`, the number of the
`Append` that wrote the last sample; earlier samples are the ticks before it. A reader holds
`mutex_` while it copies a slice.

`Append` runs one call at a time. It allocates and frees outside `mutex_`, where it reads the rings
unlocked as their only writer, and holds the lock only to choose the rings to add and free, swap
storage and write one sample per ring.

## Ambient refresh

`AmbientRefresh` is the ambient tier: `Start(interval)` runs `Workers::Every` on the I/O pool
(`qi-timer` submits, a `qi-io` thread runs), and each run takes the process and system snapshots,
appends them to the history and publishes them (`latest`). Runs do not overlap: a timer run that
finds another in progress (the old and new timer entries of a `Start` that restarts) skips.
`SetColumns` changes the per-process columns from the next run; they start as the user, the image
path and the GDI and USER counts. A failed process snapshot is logged at WARN when its error differs
from the last failure's since a run succeeded.

The constructor starts the `qi-sid` thread (`Workers::DedicatedAbandonable`), which looks up the
account names the process snapshot queues, so a slow lookup delays no run; one blocked at shutdown
is left to end with the process, logged at INFO.

`SetPublished` installs the one listener each successful run calls with the published pair, on
the run's worker thread and outside every lock of the class; `services` posts from it to the
controller thread.

`RunNow(stop)` runs one run on the calling worker: it waits for a run in progress (the run lock,
polled every 10 ms for `stop`), then runs, publishes and calls the listener. It returns the pair or
the process snapshot's error, ERROR_CANCELLED when `stop` comes first. Refresh Now is `RunNow` on
the I/O pool.

The constructor registers a `Phase::kRelease` shutdown step that closes the process handle cache.
Every task and the step hold the shared state, not the object: a run the timer queued before the
destructor's `Stop` still runs safely, and the step runs after the object is gone.

`qinternals.exe` makes its `AmbientRefresh` on the start-up worker, over the sources the probes
allow, and starts the timer once the window is open.

## Testing

| Test | Guards |
|---|---|
| `CounterHistoryTest` | Sample order through growth and wrap, when a ring is freed, evicted or refused, and which samples are marked unknown |
| `AmbientRefreshTest` | On `Workers` with this system's sources: two runs never overlap, across a restart and `RunNow`; the shutdown empties the handle cache and leaves no `qi-` thread, except `qi-sid` while a lookup is blocked; the object can be destroyed before the shutdown |
