# Counters

`NetworkCountersService` and `DiskCountersService` are `CountersService<Table>` of two tables, each
built by `Counting<Kind>` (`src/counting.h`) over a `CounterSource` of its events. Each service owns
one ETW session of the process, started and stopped by name through `etw::MakeSystemSessionBackend`:

| | `NetworkCountersService` | `DiskCountersService` |
|---|---|---|
| Provider | `Microsoft-Windows-Kernel-Network` ([etw](../../etw/README.md#kernel-network)) | `Microsoft-Windows-Kernel-Disk` ([etw](../../etw/README.md#kernel-disk)) |
| Session, consumer thread | `QInternals-network-<pid>-<create time>`, `qi-etw-network` | `QInternals-disk-<pid>-<create time>`, `qi-etw-disk` |
| Table | `NetworkCounterTable`: per connection or socket, and per PID (`snapshot::ProcessTraffic`) | `snapshot::ProcessDisk`: per PID |
| Subscribers | `kNetworkList` (the Network tab), `kProcessList` (the Processes tab's Network column) | `kProcessList` (its Disk column) |

## Subscribers and the session

| Method | Pool | Busy | Delivers |
|---|---|---|---|
| `Count(subscriber, ...)` | I/O: the start, a join, then every interval | Continuous | Each update to each counting subscriber with its own generation, coalesced; the latest `Count`'s interval holds for all |
| `Stop(subscriber)` | The caller's thread; the last one posts the stop, which runs on I/O | - | Nothing more to `subscriber` |

The session runs while one subscriber counts: a subscriber joining a running session gets
its state at once (the task `<session> counters join`) and keeps its counts. The last `Stop` posts the stop
through the Dispatcher, and a `Count` before that task runs keeps the session: a tab switch hides
one list before it shows the other in one dispatch, and an immediate stop would restart the session
and zero its counts at every switch. After shutdown step 1 the Dispatcher drops the task and step 4
stops the session. A failed session is tried again only after every subscriber stops and
the posted stop runs; a switch between the two tabs keeps the `kUnavailable` attempt. The Network
tab does not count with the disk session, which therefore stops on a switch to it. A start after
the session stopped is a new attempt, counting from zero:

| Condition | `CounterStatus` | Session |
|---|---|---|
| Not elevated | `kAdministrator` | None attempted |
| The start fails | `kUnavailable`, the error, one WARN | None |
| The consumer ends | `kUnavailable` at the next update, one WARN | Stopped by that update |
| Events come and none decodes | `kUnavailable` with the first one's error, one WARN | Runs on: the first event that decodes gives `kCounting` |
| Running | `kCounting`, `since` the start, the lost count | Runs until the last `Stop`'s task or shutdown step 4 |

The start, each update and the stop run on the I/O pool under the attempt's lock
(`etw::SessionLock`), which is held across the session calls so one runs at a time; `Count` and
`Stop` touch only an atomic token and controller-thread state, so the controller thread never waits
on it. A task's update is dropped for a subscriber once a `Stop` of it comes after the `Count` that
submitted the task, so a show never receives an earlier show's state. Shutdown step 4
(`Phase::kStopSessions`) stops a session still running; when a worker has not returned from a
session call within 1 s, one bound for every session the shutdown stops
([Session lock](../../etw/README.md#session-lock)), it logs WARN and stops the session by its name.
The lost count is `EventsLost`, `RealTimeBuffersLost` and the events that did not decode, read at
each update. A program can write a malformed event, so one does not end the counting.

## Network counts

`NetworkCounters` sums the decoded events per `CounterKey`:

- A TCP connection's key is its addresses and ports with PID 0, as `snapshot::KeyOf` keys it, so
  its counts stay through TIME_WAIT. An address has no zone, and an IPv4-mapped IPv6 address is its
  IPv4 address.
- A UDP socket's key is its family, local port and PID: a socket bound to any address takes the
  traffic of every address, a broadcast included. Two sockets of one process on one port and family
  share their counts. A dual-stack IPv6 socket's IPv4 traffic counts under the IPv4 family, so its
  row does not show it (not verified).
- A TCP listener has no key.
- Packets count events with a nonzero size; the zero-size receive events inside a TCP transfer add
  neither bytes nor packets.
- Rates go by event time ([below](#rates-by-event-time)).
- At most 65,536 keys stay; past that, each update drops the keys counted least recently.

`NetworkCounterTable::traffic` sums the same events by PID (`snapshot::ProcessTraffic`): bytes and
rates each way, the TCP connections included. `CountsAsProcessTraffic`, the one predicate, leaves
out loopback, a remote address `snapshot::IsLoopback` matches (127.0.0.0/8, `::1`, IPv4-mapped
127.0.0.0/8), as Task Manager's Network column does; the per-key counts keep it. Traffic to this
computer's own non-loopback address counts (assumed to match Task Manager, not measured). The
PIDs are capped and dropped as the keys are.

## Rates by event time

A session with a 1 s flush timer delivers its events in batches: measured at a low event rate, half
of them 1.4 s after their time stamps, 99% within 2.01 s and the last at 2.11 s. A rate over arrivals
would swing between 0 and a multiple of the true rate, so `RateInterval` and `EventRate`
(`event_rates.h`) count each byte at its event's time stamp:

- Event time is counted in slices of 100 ms (`kRateSlice`). A slice closes 2.5 s
  (`kLateEventWait`) after it ends.
- Each update's rate covers the slices closed since the previous update: whole slices, with no gap
  or overlap, so each byte is in one rate. **A shown rate is 2.5 to 2.6 s old**, at every update
  interval. An update that closes no slice keeps the rate.
- An event that arrives after its slice closed adds to the totals only. The totals hold every event
  received and do not wait.
- `rates_known`, in each table, is false until the first interval, which starts once the session's
  providers are enabled, has ended.

`KeyedCounters` keeps the totals and the open slices per key. The clock is `CounterSource::Clock`,
the performance counter the time stamps use. Nothing waits for late events, and no thread flushes the
session.

A process's rate (`snapshot::ProcessActivity::RateOf`) is 0 when its earliest byte (`rated_from`) is
older than the process: that byte belongs to an earlier process with the PID. A rate that mixes both
is replaced within the wait. The comparison uses the system clock. After that clock is set back, a
running process's create time, which Windows leaves as it was (assumed), is later than the table
(`published`): more than 60 s later, it is taken as unknown and the rate shows. Known limits:

- A create time up to 60 s after the table's still compares: when the clock was set back, that
  process shows 0 until the clock has passed its create time.
- A PID used again more than 60 s after the table was published shows the earlier process's rate.
  Only Refresh Now while paused lists such a process with a table that old.
- On the Network tab, a connection opened after a pause shows 0, not blank, once a filter or sort
  change lists it against the table the pause kept.
- The Network tab sorted by a rate and paused before its session's first rates shows them once known
  but keeps its row order until a sort, a filter change or the resume.

## Disk counts

`DiskCounters` sums the bytes read from and written to physical disks per PID, the event header's:
the process whose thread issued the transfer. The PIDs are capped as the network's are.

- The read-ahead of a buffered read is issued by System's threads and counts for System, not for the
  process that read the file.
- A buffered write counts for the process when its own threads write the pages, and for System when
  Windows writes them later. Both measured on 26300 with nearly all the bytes: data written from
  memory to a USB drive counted for the process, a file copy to the system drive for System.
- A process's own page faults on mapped files, its image included, count for the process (assumed).
- A read served from the cache reaches no disk and counts nowhere.
- A transfer event of a layout the decoder does not read is a decode error. On a build where
  every one has it the counters read `kUnavailable`, and the notice and the WARN name the event and
  this Windows build.
