# NetworkController

The Network tab's controller in [`controllers`](../README.md).

Behind `NetworkView`, which receives the rows (`services::NetworkRows`, shared, immutable), every
name looked up so far, the counts (`services::NetworkCounterTable`) and the state (`NetworkState`).
It drives `qi network`, whose list never shows. The list starts hidden.

- Visible and live, it watches the tables at the update interval (`NetworkService::Watch`); hidden,
  it stops the watch, so nothing reads them, cancels the arrangement in flight, drops it and the one
  queued, and looks up nothing. `SetInterval` restarts a running watch.
- Each snapshot shown is arranged against the snapshot shown before it, so new, changed and closed
  rows keep their marks for one interval. A filter or switch change arranges the rows shown again,
  busy, against the snapshot they were marked against, and keeps their marks. One arrangement runs
  at a time, as in `ProcessesController`.
- Paused, it keeps the newest snapshot and shows none; a resume shows the newest, marked against the
  rows shown before the pause. A resume while hidden arranges nothing. The pause is
  `ProcessesController`'s: the view forwards its `UpdateMode` (`SetUpdates`) and its interval
  (`SetInterval`), so Pause Updates holds both lists. Shown again after hidden, nothing is marked
  against the rows shown before the hide: the first snapshot shown marks nothing, and a filter
  change while paused arranges the newest snapshot unmarked. Before any snapshot arrives, a filter
  change arranges nothing.
- Refresh Now: one snapshot, busy, shown whatever the visibility and the pause. A hide or a show
  cancels one in flight and drops its result, which the next snapshot would be marked against. A
  failed Refresh Now or arrangement sets `NetworkState::failure` until the next Refresh Now.
- A header click sorts (`SortBy`: ascending, the same column again reverses), busy, through the
  arrangement (`NetworkArrangeRequest::order`); a counter column sorts by the counts shown when the
  arrangement starts. Resolve Addresses (`SetResolve`), the columns (`SetColumns`) and the sort are
  saved through `services::NetworkChoices` before they take effect, so a save that throws changes
  nothing: `SettingsService` in `qinternals.exe`, nothing in `qi network`. `kColumnSets` is never
  enabled: View > Column Sets holds Processes layouts.
- A shown snapshot whose set of unread tables differs from the last one's, with some unread, sends
  one `kNetworkTableFailed` notice with the first error; the tables are in `NetworkState::failures`.
- With Resolve Addresses on, it looks up the remote addresses of the rows on screen (`ShowOnScreen`,
  `LookupScope::kOnScreen`) or of every row shown (`kAllRows`, `qi network`) that have no answer or
  only an abandoned one, one `Resolve` at a time; a changed set cancels the one in flight, which
  drops its queued lookups. Turning it off cancels the lookup. Under `kOnScreen` nothing is looked
  up while the list is hidden; a show looks up the rows on screen the view last passed.
- The counts come from `NetworkCounterTracker` over `NetworkCountersService`, as
  `CounterSubscriber::kNetworkList`, continuous. The list counts only while visible: a hide stops
  its counting and drops an update of that show. The session it shares with the Processes tab runs
  on while that tab counts, and a start after both stopped counts from zero
  (`CounterState::since`). Paused, the session runs on and the table shown stays, with its `since`
  and `events_lost`, also over a hide and a new session: until the resume or until the session is
  unavailable, which shows no table. A table whose rates are not known yet does not stay: the
  session's updates replace it up to the first with rates. A show that kept a table is `kCounting`
  from its start, so the cells keep their counts. An unavailable session sends one
  `kCountersUnavailable` notice per show, its error in the state; the next start tries again.
  Unelevated the state is `kAdministrator` and no session is attempted (the service decides).
  `SetInterval` keeps a running session.

| Command | Enabled when |
|---|---|
| Refresh Now | Not stopped, no Refresh Now in flight |
| Cancel | Not stopped, a Refresh Now in flight |
| Every other command | Not stopped |
