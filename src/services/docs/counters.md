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

`Count(subscriber, ...)` starts a list's counting and `Stop(subscriber)` ends it. Each update
reaches every counting subscriber, at the latest `Count`'s interval.

The session runs while one subscriber counts:

- A subscriber joining a running session gets its state at once (the task `<session> counters join`)
  and keeps its counts.
- The last `Stop` posts the stop through the Dispatcher, and a `Count` before that task runs keeps
  the session: a tab switch hides one list before it shows the other, and an immediate stop would
  zero its counts at every switch.
- A failed session is tried again only after every subscriber stops and the posted stop runs; a
  switch between the two tabs keeps the `kUnavailable` attempt.

A start after the session stopped is a new attempt, counting from zero:

| Condition | `CounterStatus` | Session |
|---|---|---|
| Not elevated | `kAdministrator` | None attempted |
| The start fails | `kUnavailable`, the error, one WARN | None |
| The consumer ends | `kUnavailable` at the next update, one WARN | Stopped by that update |
| Events come and none decodes | `kUnavailable` with the first one's error, one WARN | Runs on: the first event that decodes gives `kCounting` |
| Running | `kCounting`, `since` the start, the lost count | Runs until the last `Stop`'s task or shutdown step 4 |

The start, each update and the stop run on the I/O pool under the attempt's lock
(`etw::SessionLock`), which is held across the session calls so one runs at a time. The controller
thread must never take it: `Count` and `Stop` touch only an atomic token and controller-thread
state. Shutdown step 4 (`Phase::kStopSessions`) stops a session still running; when a worker has not
returned from a session call within 1 s, one bound for every session the shutdown stops ([Session
lock](../../etw/README.md#session-lock)), it logs WARN and stops the session by its name. The lost
count is `EventsLost`, `RealTimeBuffersLost` and the events that did not decode. A program can write
a malformed event, so one does not end the counting.

## Network counts

`NetworkCounters` sums the decoded events per `CounterKey`:

- A TCP connection is counted by its addresses and ports, without the PID, so its counts stay
  through TIME_WAIT. A TCP listener has no counts.
- A UDP socket is counted by its family, local port and PID. Two sockets of one process on one port
  and family share their counts. A dual-stack IPv6 socket's IPv4 traffic counts under the IPv4
  family, so its row does not show it (not verified).
- At most 65,536 keys, and as many PIDs, stay; past that, each update drops those counted least
  recently.

`NetworkCounterTable::traffic` sums the same events by PID (`snapshot::ProcessTraffic`): bytes and
rates each way, the TCP connections included. `CountsAsProcessTraffic`, the one predicate, leaves
out loopback, as Task Manager's Network column does; the per-key counts keep it.

## Rates by event time

A session with a 1 s flush timer delivers its events in batches, up to 2.1 s after their time stamps
(measured). A rate over arrivals would swing between 0 and a multiple of the true rate, so
`RateInterval` and `EventRate` (`event_rates.h`) count each byte at its event's time stamp. A shown
rate is therefore 2.5 to 2.6 s old, at every update interval. An event later than that adds to the
totals only, which do not wait. `rates_known`, in each table, is false until the first interval has
ended.

A process's rate (`snapshot::ProcessActivity::RateOf`) is 0 when its earliest byte (`rated_from`) is
older than the process: that byte belongs to an earlier process with the PID.

## Disk counts

`DiskCounters` sums the bytes read from and written to physical disks per PID, that of the process
whose thread issued the transfer.

- The read-ahead of a buffered read is issued by System's threads and counts for System, not for the
  process that read the file.
- A buffered write counts for the process when its own threads write the pages, and for System when
  Windows writes them later.
- A read served from the cache reaches no disk and counts nowhere.
