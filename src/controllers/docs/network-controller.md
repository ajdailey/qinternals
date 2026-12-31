# NetworkController

The Network tab's controller in [`controllers`](../README.md).

Behind `NetworkView`. It drives the Network tab and `qi network`, whose list never shows. The list
starts hidden.

- Visible and live, it watches the tables at the update interval (`NetworkService::Watch`); hidden,
  it stops the watch, so nothing reads them, drops the arrangements and looks up nothing.
- Each snapshot shown is arranged against the snapshot shown before it, so new, changed and closed
  rows keep their marks for one interval. A filter or switch change arranges the rows shown again,
  busy, against the snapshot they were marked against, and keeps their marks.
- Paused, it keeps the newest snapshot and shows none; a resume shows the newest, marked against the
  rows shown before the pause. The view forwards the pause and the interval of
  `ProcessesController`, so Pause Updates holds both lists. Shown again after hidden, the first
  snapshot marks nothing.
- Refresh Now: one snapshot, busy, shown whatever the visibility and the pause. A hide or a show
  cancels one in flight.
- A sort by a counter column takes the counts shown when the arrangement starts. Resolve Addresses
  (`SetResolve`), the columns (`SetColumns`) and the sort are saved through
  `services::NetworkChoices` before they take effect, so a save that throws changes nothing; `qi
  network` saves nothing. `kColumnSets` is never enabled: View > Column Sets holds Processes
  layouts.
- A shown snapshot whose set of unread tables differs from the last one's, with some unread, sends
  one `kNetworkTableFailed` notice with the first error; the tables are in `NetworkState::failures`.
- With Resolve Addresses on, it looks up the remote addresses of the rows on screen (`ShowOnScreen`,
  `LookupScope::kOnScreen`) or of every row shown (`kAllRows`, `qi network`) that have no final
  answer, one `Resolve` at a time. A changed set, or turning it off, cancels the lookup. Under
  `kOnScreen` nothing is looked up while the list is hidden.
- The counts come from `NetworkCounterTracker` over `NetworkCountersService`, as
  `CounterSubscriber::kNetworkList`, continuous. The list counts only while visible. The session it
  shares with the Processes tab runs on while that tab counts, and a start after both stopped counts
  from zero (`CounterState::since`). Paused, the session runs on and the table shown stays until the
  resume. An unavailable session sends one `kCountersUnavailable` notice per show; the next start
  tries again. Unelevated, no session is attempted (`kAdministrator`).

| Command | Enabled when |
|---|---|
| Refresh Now | Not stopped, no Refresh Now in flight |
| Cancel | Not stopped, a Refresh Now in flight |
| Every other command | Not stopped |
