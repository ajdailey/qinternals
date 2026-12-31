# NetworkService

`network_service.h` and `network_text.h` of [`services`](../README.md): the endpoint lists.

`MakeNetworkService` builds the service over `snapshot::EndpointSnapshotter` (the endpoint tables
and the process list the probe report allows) and an `enrich::AddressNames` of its own. The
counters session is `NetworkCountersService`'s ([Counters](counters.md)).

- `Take` delivers one endpoint snapshot, `Watch` one now and every interval, coalesced, until
  `StopWatching`: then nothing reads the tables, and a snapshot still being read reaches no later
  `Watch`.
- `Arrange` delivers `NetworkRows`: the snapshot's rows that pass the filter, marked against the
  previous snapshot (`snapshot::Diff`), with the previous snapshot's closed rows that pass it, in
  the request's order.
- `Resolve` delivers one map of the addresses' names, once each has its answer or after 5 s.

`NetworkFilter` matches its text without case against the process name, both address texts and the
decimal ports, and has the PID, the process-name prefix and the TCP, UDP and Listening switches;
Listening covers TCP rows in the LISTEN state. A `TIME_WAIT` row carries the owner of the connection
row it follows ([`snapshot`](../../snapshot/README.md#endpoint-snapshot)), so a PID or process
filter keeps an active close as a changed row; one with no earlier row in the watch, or whose owner
has exited, has PID 0. Marks are per row, not per key. A row of a table that failed in either
snapshot is neither new nor closed.

`network_text.h` forms what `qi network` and the Network tab both show of a row: the process, an
endpoint with its port and host name, the creation time and the counter cells. It has no words of
its own; each presentation passes its words in.

`SettingsService` is the GUI's `NetworkChoices` and reads them at start (`network_view()`) under
the `network.` keys ([`settings`](../../settings/README.md)); `qi network` saves nothing.

A table the watch finds failing is logged at WARN, and one that reads again at INFO: one line per
change. `Take` logs a failed table at DEBUG only, since its caller reports it. Destroy the service
after the workers' join and before the `Workers` object: its destructor cancels the timers.
