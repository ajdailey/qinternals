# NetworkService

`network_service.h` and `network_text.h` of [`services`](../README.md): the endpoint lists.

`MakeNetworkService` builds the service over `snapshot::EndpointSnapshotter` (the endpoint tables
and the process list the probe report allows) and an `enrich::AddressNames` of its own. The
counters session is `NetworkCountersService`'s ([Counters](counters.md)).

| Method | Pool | Busy | Delivers |
|---|---|---|---|
| `Take` | I/O | Busy | One endpoint snapshot: Refresh Now, `qi network` |
| `Watch` | I/O, now and every interval (`Workers::Every`) | Continuous | Each snapshot, coalesced: one delivery queued at a time, carrying the newest |
| `StopWatching` | The caller's thread | - | Nothing: cancels the timer; nothing reads the tables until the next `Watch`, and a snapshot still reading reaches no later `Watch` (`CoalescedWatch::OfferFrom`) |
| `Arrange` | CPU | Busy or continuous, as the guard passed | `NetworkRows`: the snapshot's rows that pass the filter, marked against the previous snapshot (`snapshot::Diff`), with the previous snapshot's closed rows that pass it, in key order, then stably by the request's `NetworkOrder`: text without case, addresses by their bytes then the port, a counter column by the request's counts with an uncounted row first |
| `Resolve` | I/O, background mode | Continuous | One map of the addresses' names (`AddressNames::Resolve`), once each has its answer or 5 s after the task starts its lookups; `ERROR_CANCELLED` after Cancel |

`NetworkFilter` matches its text without case against the process name, both address texts and the
decimal ports, and has the PID, the process-name prefix and the TCP, UDP and Listening switches;
Listening covers TCP rows in the LISTEN state. A `TIME_WAIT` row carries the owner of the
connection row it follows ([`snapshot`](../../snapshot/README.md#endpoint-snapshot)), so a PID or
process filter keeps an active close as a changed row; one with no earlier row in the watch, or
whose owner has exited, has PID 0. Marks are
per row: of two sockets under one key, one
can show closed while the other stays unmarked, equal creation times included (each
`snapshot::EndpointId` marks as many rows as `Diff` lists it). A row of a table that
failed in either snapshot is neither new nor closed.

`network_text.h` forms what both presentations show of a row without words of their own, which
each passes in: the process column (`NetworkProcessText`), an endpoint with its port name and the
host name in parentheses after it, IPv6 addresses in brackets (`NetworkEndpointText`), the host name
alone (`NetworkNameText`), the local end without one (`LocalNaming`), the creation time in UTC (`CreatedText`, `qi network`) and in local time
(`CreatedLocalText`, the Network tab), and what a counter cell shows for a counter status
(`CounterCellOf`: blank for a TCP listener and before a session; its status-only form for the
Processes tab's Network and Disk columns). `CreatedLocalText` is blank before 1970 and otherwise
`LocalTimeText` (`time_text.h`), which the Processes tab's Start Time calls too.

`SettingsService` is the GUI's `NetworkChoices` and reads them at start (`network_view()`) under
the `network.` keys ([`settings`](../../settings/README.md)); `qi network` saves nothing.

A table the watch finds failing is logged at WARN, and one that reads again at INFO: one line per
change, never one per snapshot. `Take` logs a failed table at DEBUG only: its caller reports it
(`qi network` on stderr after the rows), and `qi.exe` writes WARN to stderr. Destroy the service
after the workers' join and before the `Workers` object: its destructor cancels the timers.
