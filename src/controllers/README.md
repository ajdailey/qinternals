# controllers

One controller per tab and window: it holds the model state its view renders, computes every
command's enablement and the busy count, and starts work through `services`. A controller runs on
the controller thread (the UI thread in `qinternals.exe`) and never blocks.

## Build rules

`qi_add_controller_library` makes `controllers` a core library (`NOUSER`, `NOGDI`, `NOMENUS`) and
force-includes `qi/ui_thread_bans.h`, so a blocking Win32 call is C4995. It links `services` and the
model libraries only, so a component header does not compile here ([services
README](../services/README.md#dependencies)).

Two Semgrep rules cover these sources, tests exempt: `ui-thread-no-blocking`, and
`controllers-no-blocking-calls`, which bans `Workers`' blocking calls, an owned `Workers`,
`ConsoleDispatcher`, and every `native` name and header but the value-only `qi/native/values.h`
(native's include directory reaches controllers through `workers`). The second misses a comment or a
macro inside a qualified name (`qi::/* */native`); check for those in review.

## Controller base

`ControllerBase` keeps, per operation kind, a `workers::Generation` and an in-flight count. An
operation takes `NextGeneration`, and a result is applied only while `IsCurrent` holds. `Enter`
raises the in-flight count and the controller's busy or background count; the `BusyGuard` lowers
them on every exit path ([services README](../services/README.md#operations)).

`MarkStopped` (shutdown step 1) moves every generation on, so a result already queued on the
Dispatcher is dropped. `WhileAlive` wraps a service callback so it does nothing once the
controller is destroyed.

## Notices

A status-bar message is a `Notice` (`notice.h`): a kind the view words from its string table, a
detail, a warning flag and a serial. `ShellController` implements `Notices`; the log, About and
processes controllers send their results and failures there. A later notice replaces the shown one.
The view dismisses a notice after 8 s by its serial, so a dismissal never clears a later notice.
An operation its controller canceled gives none. The one ERROR_CANCELLED that gives a notice is a
declined administrator prompt (`kRestartDeclined`).

## ShellController

The main window's controller behind `ShellView`. Under the System theme it reads Windows' app mode
(a background count) at start and on `AppModeChanged`; a newer read drops an older one, and a failed
read keeps the last mode. Without the dark-mode interfaces (`ui_native` probe) the theme is Light,
Dark and System are disabled, and one notice says so.

`RestartAsAdministrator` writes the settings first, since the elevated instance reads the file at
its start, and closes the window only once the new instance's window shows. Both steps are busy, and
`Stop` cancels either. A failed write starts nothing; while saving is disabled, the next restart
goes on without the choice ([services README](../services/README.md#settings-flush)). Every failure
is a notice and keeps the window open; a declined prompt's is not a warning. An unelevated run's
state shows the banner until `HideBanner`.

| Command | Enabled when |
|---|---|
| Exit, Theme Light | Not stopped |
| Restart as Administrator | Not stopped, not elevated, no restart in flight or done |
| Hide (the banner) | Not stopped, not elevated |
| Theme Dark, Theme System | Not stopped, the dark-mode interfaces available |
| The toolbar's commands but Pause Updates (`ProcessesController`) | Never, until the command is implemented and replaces its rule |

## LogController

Behind `LogView`. The new-warnings marker shows while the warning watch reports a WARN or ERROR line
since Show Log last opened. Closing the window drops a read of its lines in flight. The check of
Debug Log File follows the result of the switch, not the click. Save Diagnostics reports the zip's
path. A failed switch, folder or bundle is a warning notice; a failed read for Show Log gives none
and leaves its window without new lines.

| Command | Enabled when |
|---|---|
| Show Log | Not stopped |
| Copy (Show Log) | Not stopped, lines shown |
| Debug Log File, Open Log Folder, Save Diagnostics | Not stopped, none of its own in flight |

## AboutController

Behind `AboutView`. The modal dialog opens at once and fills when the About lines arrive; closing it
first drops them. A failed read or link is a warning notice.

| Command | Enabled when |
|---|---|
| About | Not stopped, no About open |
| Copy Details | Not stopped, About open with its facts |
| Project link | Not stopped, no link opening in flight |

## ProcessesController

Behind `ProcessesView`, which receives the arranged rows (`snapshot::ArrangedRows`, immutable), and
the state (`ProcessesState`) whenever a field of it changes. The choices start from the settings
(the `processes.` keys of the [settings README](../settings/README.md#file-format)) and each change
is saved before it is taken; the filter is not saved.

- The pair shown is the newest from `ProcessService::Watch` while updates are live; a pair older
  than the newest received is ignored. Paused, the pair is frozen and the newest is kept for
  resume. Ambient updates never count as busy.
- The figures are those of the pair shown; while the tab is hidden and updates are live, those of
  the newest pair.
- The snapshots read what the shown columns and the switched-on highlights need, and always the
  user and the image path, which the filter matches and the icons load from.
- Refresh Now is busy: its pair is shown even while paused, and a failure other than
  ERROR_CANCELLED is a warning notice. After Cancel, a result that finished first is dropped, and
  the busy count falls when the canceled operation delivers.
- Each new pair and each change of the order, filter, pseudo rows, highlights or heatmap requests
  one arrangement (`ProcessService::Arrange`) of the pair shown: continuous for a pair, busy for a
  user change. One runs at a time; a later request waits for it and starts with the newest choices
  and pair. A user change also cancels the one in flight and drops its result, and its busy count
  covers the wait. A failed arrangement keeps the rows shown. A hidden tab arranges nothing until it
  shows again.
- Each arrangement marks new and exiting rows against the snapshot shown before it, which for a pair
  that waited is the one arranged before it. A choice on the pair shown keeps its marks, a resume
  marks what changed during the pause, and a tab shown again marks nothing.
- The Process header cycles flat ascending, flat descending and the tree; another column sorts
  flat ascending, then toggles. Hiding the column the list is sorted by returns to the tree.
- A column set saved under a new name past 20 (`snapshot::kMostColumnSets`), or renamed to another
  set's name, changes nothing; the call returns why.
- The selection clears when its process leaves the snapshot shown; a row the filter leaves out
  stays selected. `snapshot` is the number (`history::Latest::ticks`) of the pair shown, which the
  lower pane follows.
- Show Lower Pane toggles the saved `lower_pane`; Show Handles and Lower Pane > Handles only show
  it. Neither arranges the rows.

`Stop` (shutdown step 1) disables every command and makes later results and input no-ops. It
publishes last: the view and `state()` keep the busy count it published while a canceled operation's
guard lowers `busy_count()`.

| Command | Enabled when |
|---|---|
| Refresh Now | Not stopped, no Refresh Now in flight |
| Cancel | Not stopped, a Refresh Now in flight |
| Every other command | Not stopped |

A rule (`kRules` in `processes_controller.cpp`) reads the live counts, so a guard released between
two publications takes effect on the next command.

## HandlesController

Behind `HandlesView`, which receives the rows (`ShowRows`: the controller's vector, shared, again
after each batch appended to it, and another vector for a new result), `ShowOrder` for a sort, and
the state (`HandlesState`) whenever a field of it changes. A replaced result goes to
`HandleService::Discard`, so its rows are freed on a worker. It drives
the Handles tab and `qi handles` ([cli README](../cli/README.md)).

- The query (pattern, regular expression, type, unnamed, process) is model state; each change to the
  pattern or the regular-expression switch is checked through `HandleService::CheckPattern`, and a
  refused pattern disables Search.
- Searches run one at a time: a search started over another cancels it and drops its batches and
  result. Cancel keeps the rows found so far.
- The first batch reserves room for every handle the search names (`HandleBatch::total`), so no
  append moves the rows on the controller thread. A completed result of at most 8192 rows gives the
  room back.
- Search runs the query being edited, Refresh the query of the rows shown; both are busy and append
  rows as they arrive.
- Auto-refresh (off, 5, 10, 30 or 60 s; `kAutoRefreshIntervals`) runs the rows' query through
  `HandleService::RunEvery` while the tab is visible (`SetVisible`), and once when the tab shows
  again. Each run is continuous, skipped while a search runs, and its rows replace the shown ones
  when it completes, so the list does not empty between runs. Hiding the tab cancels a run in
  flight; the rows shown stay.
- `SortBy` sets the order (a second click on the column descends); `HandleService::Sort` orders the
  rows on a worker: at once, unless a busy search runs, whose rows it sorts when it completes; and
  again after an Auto-refresh or a Show NT Paths change under a Name sort. A sort is busy, but for
  the one after an Auto-refresh. A sort result of rows a new result replaced is dropped. Under a
  sort, an Auto-refresh's rows show only with their order, in one task; an Auto-refresh leaves a
  sort of the shown rows running.
- The state carries the progress (`done` of `total`), the rows found, the names that hit the
  deadline, the snapshot's time, the type names for the Type list, the interval, the order, the
  background count (an Auto-refresh search or its sort) and the failure's text.
- Show NT Paths is view state for the cells: each row carries both forms.

| Command | Enabled when |
|---|---|
| Search | Not stopped, the pattern accepted |
| Cancel | Not stopped, a search in flight |
| Refresh | Not stopped, a search has started |
| Every other command | Not stopped |

In `qi.exe` the controller lives on the main thread, which drains the `ConsoleDispatcher`. A console
event runs the shutdown on the system's handler thread, whose step 1 closes the dispatcher; the main
thread then calls `Stop` itself. `qi.exe` never makes it visible, sorts or sets an interval.

## ProcessHandlesController

Behind `ProcessHandlesView`, which receives the rows (shared, immutable) and the state
(`ProcessHandlesState`). It drives the lower pane's Handles view, view-bound and continuous:

- `Follow` takes the selection, the snapshot number and the selection's handle count;
  `SetVisible` whether the pane shows (the Processes tab selected, the pane on, the window not
  minimized). While visible, a query (`HandleService::Search` for the PID, unnamed handles
  included) runs when the process changes.
- The same process is queried again only when its handle count differs from the one at the last
  query, and only after a rest: as many snapshots as arrived during that query, plus one. The rest
  is at least as long as the query took, so the pane's name calls, which share the `qi-names`
  worker with a Handles tab search one call at a time, take at most half of its time. A change
  during a query waits.
- One query runs at a time; a process change cancels it, drops its result and clears the rows at
  once.
- Hidden, nothing starts; shown again, it queries under the same rules. A canceled query is queried
  again at the next change or show.
- The rows of a query replace the shown ones when it completes. A row of another process with the
  same PID (create times known and different) is left out.

| Command | Enabled when |
|---|---|
| Copy Name | Not stopped |

## ModulesController

Behind `ModulesView`, which receives the rows of a completed search (shared, immutable) and the
state (`ModulesState`), with no window yet: `qi modules` is its one view. It holds the query (pattern,
regular expression switch, PID or name prefix), checks the pattern as it changes
(`ModuleService::CheckPattern`) and runs one busy `ModuleService::Search` at a time. A search
started over another cancels it and drops its result by generation; the rows of a completed search
replace the shown ones. The state carries the processes read and those whose region walk failed.

| Command | Enabled when |
|---|---|
| Search | Not stopped and the pattern compiles |
| Cancel | Not stopped and a search runs |
| Pattern, regular expression, NT paths, process | Not stopped |

## Testing

Controller tests drain a `ManualDispatcher` on the test thread, with no sleep. The fakes
(`test/fakes.h`) record the thread of every call; a call off the test thread fails the test in
`TearDown`.

| Test | Guards |
|---|---|
| `ProcessesControllerTest` | The `ProcessesController` contract above, in three source files; also a submission that throws after its task was queued, a closed Dispatcher and a controller destroyed with results queued |
| `HandlesControllerTest` | The `HandlesController` contract above: batches appended, a replaced search dropped, cancel, failure, a refused pattern, Refresh, Auto-refresh, the sort, a sort of replaced rows dropped, an Auto-refresh's rows shown with their order and leaving a sort running, hiding stopping an Auto-refresh, `Stop`, batches appended without moving the rows, a small result giving back its room |
| `ModulesControllerTest` | The `ModulesController` contract above: rows and failures of a search, a replaced search dropped, cancel, failure, a refused pattern, `Stop` |
| `ProcessHandlesControllerTest` | The `ProcessHandlesController` contract above: a query per selection while visible, the handle-count condition and the rest as long as the query, a hidden pane querying the newest selection when shown, a process change canceling with the stale batch and result dropped by generation alone, a PID reuse left out, `Stop` |
| `ShellControllersTest` | `ShellController` but its restart, `LogController` and `AboutController`: stale reads, notices, enablement and `Stop` |
| `ShellControllerTest` | The elevated restart: nothing starts before the settings are written, and the window closes only once the new instance shows |
| `ThreadCheckTest` | The off-thread detection of the fakes |
| `BusyCoverageTest` | Every `Workers` submission site is in the [busy coverage](../services/README.md#busy-coverage) table with the kind it states; it reads the sources under `src` and `apps` |
