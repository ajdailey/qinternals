# Handle and module controllers

The controllers of the Handles tab, the Modules tab and the lower pane, in
[`controllers`](../README.md).

## HandlesController

Behind `HandlesView`, which shares the controller's vector of rows and keeps no copy. It drives the
Handles tab and `qi handles` ([cli README](../../cli/README.md)).

- The query (pattern, regular expression, type, unnamed, process) is model state; a pattern
  `HandleService::CheckPattern` refuses disables Search.
- Searches run one at a time: a search started over another cancels it and drops its batches and
  result. Cancel keeps the rows found so far.
- Search runs the query being edited, Refresh the query of the rows shown; both are busy and append
  rows as they arrive.
- Auto-refresh (off, 5, 10, 30 or 60 s; `kAutoRefreshIntervals`) runs the rows' query while the tab
  is visible (`SetVisible`), and once when the tab shows again. Each run is continuous, skipped
  while a search runs, and its rows replace the shown ones when it completes, so the list does not
  empty between runs. Hiding the tab cancels a run in flight; the rows shown stay.
- `HandleService::Sort` orders the rows on a worker: at once, or when the busy search that runs
  completes, and again after an Auto-refresh or a Show NT Paths change under a Name sort. A sort is
  busy, but for the one after an Auto-refresh, whose rows show only with their order.

| Command | Enabled when |
|---|---|
| Search, Modules (the pattern searched on the Modules tab) | Not stopped, the pattern accepted |
| Cancel | Not stopped, a search in flight |
| Refresh | Not stopped, a search has started |
| Every other command | Not stopped |

In `qi.exe` the controller lives on the main thread, which drains the `ConsoleDispatcher`. A console
event runs the shutdown on the system's handler thread, whose step 1 closes the dispatcher; the main
thread then calls `Stop` itself.

## SelectionQuery

When the two lower pane controllers query the selected process. `Follow` takes the selection, the
snapshot number and a change mark, a figure of the process that moves when what the pane lists
changes; `SetVisible` whether the pane shows that view (the Processes tab selected, the pane on, the
window not minimized).

- While visible, a query is due when the process changes.
- The same process is due again only when its mark differs from the one at the last query, and only
  after a rest: as many snapshots as arrived during that query, plus one. The rest is at least as
  long as the query took. A change during a query waits.
- One query runs at a time. Hidden, none is due; shown again, the same rules hold.

| Controller | Change mark | Cost |
|---|---|---|
| `ProcessHandlesController` | Handle count | Its name calls share the `qi-names` worker with a Handles tab search, one at a time, and take at most half of its time |
| `ProcessModulesController` | Virtual size, which mapping or unmapping a module changes; without one (the Toolhelp32 list) every snapshot counts as a change | A query walks the process and reads each module's file headers. It repeats at most every second snapshot, and an idle process costs none |

## ProcessHandlesController

Behind `ProcessHandlesView`, for the lower pane's Handles view. It queries the PID's handles,
unnamed ones included, continuous, when [SelectionQuery](#selectionquery) says a query is due. A
process change cancels the query in flight, drops its result and clears the rows at once. The rows
of a query replace the shown ones when it completes. A row of another process with the same PID
(create times known and different) is left out.

| Command | Enabled when |
|---|---|
| Copy Name | Not stopped |

## ModulesController

Behind `ModulesView`, which receives the rows of a completed search with their order. It drives the
Modules tab and `qi modules`.

- The query (pattern, regular expression, Mapped views, Relocated only, PID or name prefix) is model
  state, checked as `HandlesController`'s. The Modules tab's also asks for a row per process whose
  modules could not be read.
- One search runs at a time; one started over another cancels it and drops its result. The service
  gives one result at the end, so the rows shown stay until a search completes; Refresh runs their
  query again.
- The order goes with the search, whose rows arrive sorted on its worker. A header click also sorts
  the rows shown (`ModuleService::Sort`, busy).
- Auto-refresh runs as `HandlesController`'s. Its searches pass the interval as
  `ModuleQuery::views_reuse`, so System's views come from a rundown at most one interval old; a
  search the user starts runs a new rundown.
- With Verify, off at first, a search checks every file (`ModuleQuery::check`). Options > Verify
  Signatures does not set it. Not verified only, enabled with it, leaves out the rows with a plain
  verified signature, as `qi modules -u`: an untrusted, unknown or missing one stays.
- The revocation option is that of the search's start. Turning it off during such a search starts
  the search again without the servers.
- An Auto-refresh starts by itself, so it asks no server and opens no file on a share: a verdict the
  `Enricher` did not keep then shows as not checked online.
- `VerifySignature` checks one row's file; the verdict stays with the row (`ModulesState::checked`,
  a [FileFactsTracker](processes-controller.md#filefactstracker) of its own) while the same file is
  mapped there: a check that ends after a search put another file at the base gives that row
  nothing. A search with a check the user asked for drops every such verdict; any other search keeps
  them and has their files' identities read again, so a file replaced at the path loses its verdict.
  A sort by Verified reads the search's verdicts alone.
- Applying a result must read only the rows with such a verdict (`services::IndexByBase`): a
  whole-system result is too large for a pass on the UI thread.

| Command | Enabled when |
|---|---|
| Search | Not stopped, the pattern accepted |
| Cancel | Not stopped, a search in flight |
| Refresh | Not stopped, a search has completed |
| Not verified only | Not stopped, Verify on |
| Every other command | Not stopped |

## ProcessModulesController

Behind `ProcessModulesView`. It drives the lower pane's Modules view as `ProcessHandlesController`
does the Handles view, through `ModuleService::Search` for the PID, mapped views and the reason of a
failed process included. One PID is one process in a module snapshot, so a reuse leaves every row
out. A query passes the process list's update interval (`SetRefreshInterval`) as
`ModuleQuery::views_reuse`, so System's views come from a rundown at most one interval old. With
Verify Signatures on, the signatures of the rows on screen are checked in the background
([FileFactsTracker](processes-controller.md#filefactstracker)). A query forgets the facts of a row
with another file at its base, on screen or not, and has the rows on screen with facts read again
(`Recheck`).

| Command | Enabled when |
|---|---|
| Copy Path | Not stopped |
