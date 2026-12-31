# Network tab

The Network tab of [`ui`](../README.md): its page, columns, marks and commands.

`NetworkPage` is the fifth tab's page, made when its tab is first selected, over
`NetworkController`: the filter row (the edit, Clear, the TCP, UDP and Listening boxes, the row
count) over an `LVS_OWNERDATA` list. It shows while the tab is selected and the window is not
minimized (`ShowBoundViews`); hidden, nothing reads the tables and the list does not count. The
network counters session runs while it or the Processes tab's Network column counts.
Pause Updates and Update Interval are the Processes tab's, forwarded to the network list, so one
"Paused" holds both.

`NetworkPage` renders `NetworkController`
([controllers](../../controllers/docs/network-controller.md)): the rows (`services::NetworkRows`),
the names looked up so far, the counts of the counters session and the state. The session is shared
with the Processes tab's Network column ([Counters](../../services/docs/counters.md)):
switching between the two tabs keeps it and its counts, and "Counters since" names its start. Every
cell is a lookup in those while the list paints (`network_cells.h`); nothing loads then.

## Columns

Process, PID, Service, Protocol, Local, Remote, State, Sent and Received show by default. View >
Columns on the tab adds Created, Send Rate, Receive Rate, Sent Packets and Received Packets; a header
drag and a width change are kept. The layout and the sort are saved (`network.columns`,
`network.order`, [settings README](../../settings/README.md)). The list and its Columns dialog share
the Processes tab's machinery: `ListColumnsOf` over `snapshot::NetworkLayout` and `ColumnsDialog`
over the column table `kNetworkColumns`. A header click sorts the rows on the CPU pool, busy; a
second click on the same column reverses it.

| Cell | Text |
|---|---|
| Process | The name; "(no process)" for PID 0, "(exited)" for a socket whose process has ended |
| Service | The owner module Windows names for the socket: the service name for a service in a shared `svchost.exe`, the program's file name for another process (`curl.exe`, Observed); blank where the lookup fails |
| Local | `address:port`, the address as numbers, IPv6 in brackets |
| Remote | `address:port`, then in parentheses the name Resolve Addresses found; `*:*` for UDP |
| Ports | The service name from the local services file under Resolve Addresses, else decimal |
| Sent, Received, rates | Whole K rounded up below 1 M, then M and G; a rate per second, 2.5 s old ([Rates by event time](../../services/docs/counters.md#rates-by-event-time)), blank until the first one is known |
| Packets | Send or receive events with a nonzero size, in decimal |
| Counter cells | "(administrator)" unelevated, "(unavailable)" when the session did not start; blank for a TCP listener and before the session starts; 0 where it counted nothing |
| Created | The socket's creation time in local time (`2026-12-18 11:20:30`), as the Processes tab's Start Time; blank when unknown |

The endpoint, process and creation-time text comes from `services` `network_text.h`, as the text
of `qi network` does; Created is its local form, where `qi network` prints UTC.

## Marks and colors

A new, changed (a TCP state change) or closed row is filled with the palette's `added`, `changed` or
`closed` color until the next rows show, in Light and Dark; the text is the palette's, or black or
white where that lacks contrast on the fill (`ColorsOver`). `added` and `closed` equal the
Highlight Colors defaults for a new and an exiting process; Highlight Colors does not change them.
Under Light a marked row is filled across its whole width before the list draws it, as the
Processes tab does. A row's UI Automation description names its mark ("new", "changed",
"closed"), so color is never the only sign, and, unelevated or with the session unavailable, the
counters' reason.

## Status part and notices

While the tab is selected the status row shows Endpoints, New, Changed and Closed, then "Counters
since <time>" while counting (local time) or the counters' reason, then the lost events when there
are any. The part's width is its text's, rounded up to four character widths, and the status row
is laid out again only when that width changes. Its tooltip names each table the shown snapshot
could not read. A new set of unread tables sends one notice (`kNetworkTableFailed`); a session that
does not start sends `kCountersUnavailable`.

## Commands

| Command | Effect |
|---|---|
| Filter edit, Clear, TCP, UDP, Listening | `NetworkController::SetFilter`; the edit matches the process name, both addresses and the ports |
| Refresh Now (F5), while the tab is selected | One snapshot, busy |
| Pause Updates (Space), Update Interval | The Processes tab's, forwarded (`NetworkController::SetUpdates`, `SetInterval`) |
| Options > Resolve Addresses | On at first: a name lookup (`enrich` `AddressNames`) for each remote address on screen, never a loopback or unspecified one; a public address is asked for in DNS only. The name shows in parentheses after the address, which the Remote column sorts by. Saved (`network.resolve`); off shows numbers and cancels the lookups |
| View > Column Sets | Disabled while the tab is selected: the sets hold Processes layouts (`NetworkCommand::kColumnSets`) |
| Copy (context menu) | The row as its columns show it, tab-separated |
| Copy Address (context menu) | The remote address and port as numbers; the local ones for a listener and UDP |

Close Connection, Kill Process, Process Properties and Filter Activity to Process are not in the
menu yet. The selected row stays selected across new rows by its `snapshot::EndpointId`. The page
tells the controller the remote addresses of the rows on screen after new rows, a scroll and a
resize, from a deferred task, once per loop turn, and passes none while the window is minimized;
the controller looks them up only while the list shows, and a restore looks up the rows it last
got.
