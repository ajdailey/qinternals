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
detail, a warning flag and a serial. `ShellController` implements `Notices`; the log, About, symbols and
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

`OpenFileLocation` shows a module's file in its folder through `FileService`, busy, one at a time; a
failure is a warning notice.

| Command | Enabled when |
|---|---|
| Exit, Theme Light | Not stopped |
| Restart as Administrator | Not stopped, not elevated, no restart in flight or done |
| Hide (the banner) | Not stopped, not elevated |
| Open File Location | Not stopped, none in flight |
| Theme Dark, Theme System | Not stopped, the dark-mode interfaces available |
| Find Handle or DLL | Not stopped |
| The toolbar's other commands but Pause Updates (`ProcessesController`) | Never, until the command is implemented and replaces its rule |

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

## SymbolsController

Behind `SymbolsView`: Options > Symbols. Test, Clear Cache, Open and OK take the dialog's fields as
typed, trim the spaces around them and read an empty cache field as the default folder. Each checks
the choice first (`services::CheckSymbolChoice`; Clear Cache and Open the cache folder only), and a
refused choice is an outcome the dialog shows, with nothing run. A field change clears the outcome
shown, but for "Testing". OK applies an accepted choice and returns a refused one's
problem, so the dialog stays open. The first server set, over none, gives a notice that symbol
requests go to it. Test is busy and shows "Testing..." until its result; Stop cancels it, and a
canceled Test leaves no outcome. Closing the dialog cancels a Test and drops every result in flight.

| Command | Enabled when |
|---|---|
| Symbols (the menu) | Not stopped, no dialog open |
| Test | Not stopped, dialog open, no Test (a closed dialog's included) or Clear Cache in flight: Clear Cache can delete the PDB a Test found |
| Stop | Not stopped, a Test of this dialog in flight |
| Clear Cache | Not stopped, dialog open, no Test or Clear Cache in flight: a Test can be writing into the cache |
| Open | Not stopped, dialog open, no Open in flight |
| OK | Not stopped, dialog open |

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
  lower pane follows with the selection's handle count and virtual size.
- Show Lower Pane toggles the saved `lower_pane`; Lower Pane > Handles and > Modules, Show Handles
  and Show Modules show it with that view, also saved (`lower_view`). None arranges the rows.
- While the .NET highlight is on, `ShowOnScreen` passes the processes on screen to the
  [DotNetTracker](#dotnettracker). A changed result arranges the pair shown again, continuous.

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

### DotNetTracker

Which processes run .NET, for the highlight: a cache by `ProcessKey`, filled through `DotNetService`
for the rows on screen only, top row first, at most 16 processes a batch and one batch at a time. A
row scrolled away before its batch starts is not checked; a process that leaves the snapshot is
forgotten.

- A process is checked when first on screen. With evidence of .NET it is not checked again.
- Without evidence, or when it could not be read, it is checked again 5, 30 and 120 s after the check
  before (`kDotNetRechecks`, on the snapshots' clock) if it is on screen, since a process can load a
  runtime after it started; then its result stays. So a process costs at most four checks.
- No check starts while the .NET highlight is off or the tab is hidden (`SetActive`); on again, the
  rows last shown are checked.
- A read that failed is kept as the error: the row is in no .NET category, and its description gives
  the reason.

## HandlesController

Behind `HandlesView`, which receives the rows (`ShowRows`: the controller's vector, shared, again
after each batch appended to it, and another vector for a new result, with its order when it has
one), `ShowOrder` for a sort of the rows shown, and the state (`HandlesState`) whenever a field of
it changes. A replaced result goes to `HandleService::Discard`, so its rows are freed on a worker.
It drives the Handles tab and `qi handles` ([cli README](../cli/README.md)).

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
  sort, an Auto-refresh's rows show only with their order, in one `ShowRows` call; an Auto-refresh
  leaves a sort of the shown rows running.
- The state carries the progress (`done` of `total`), the rows found, the names that hit the
  deadline, the snapshot's time, the type names for the Type list, the interval, the order, the
  background count (an Auto-refresh search or its sort) and the failure's text.
- Show NT Paths is view state for the cells: each row carries both forms.

| Command | Enabled when |
|---|---|
| Search, Modules (the pattern searched on the Modules tab) | Not stopped, the pattern accepted |
| Cancel | Not stopped, a search in flight |
| Refresh | Not stopped, a search has started |
| Every other command | Not stopped |

In `qi.exe` the controller lives on the main thread, which drains the `ConsoleDispatcher`. A console
event runs the shutdown on the system's handler thread, whose step 1 closes the dispatcher; the main
thread then calls `Stop` itself. `qi.exe` never makes it visible, sorts or sets an interval.

## SelectionQuery

When the two lower pane controllers query the selected process. `Follow` takes the selection, the
snapshot number and a change mark, a figure of the process that moves when what the pane lists
changes; `SetVisible` whether the pane shows that view (the Processes tab selected, the pane on, the
window not minimized).

- While visible, a query is due when the process changes.
- The same process is due again only when its mark differs from the one at the last query, and only
  after a rest: as many snapshots as arrived during that query, plus one. The rest is at least as
  long as the query took. A change during a query waits.
- One query runs at a time. Hidden, none is due; shown again, the same rules hold. A query that ends
  canceled runs again at once while the same process is selected and the view shows.

| Controller | Change mark | Cost |
|---|---|---|
| `ProcessHandlesController` | Handle count | Its name calls share the `qi-names` worker with a Handles tab search, one at a time, and take at most half of its time |
| `ProcessModulesController` | Virtual size, which mapping or unmapping a module changes; without one (the Toolhelp32 list) every snapshot counts as a change | A query takes the process list, walks the process and reads each module's file headers. A whole `qi modules -p` run on a process of 523 modules, process start included, takes 124 to 155 ms (six elevated runs on 26300). It repeats at most every second snapshot, and an idle process costs none |

A module unmapped and another of the same size mapped between two snapshots leave the size as it
was: the pane shows it at the next change.

## ProcessHandlesController

Behind `ProcessHandlesView`, which receives the rows (shared, immutable) and the state
(`ProcessHandlesState`). It drives the lower pane's Handles view, continuous, when
[SelectionQuery](#selectionquery) says a query is due: `HandleService::Search` for the PID, unnamed
handles included. A process change cancels the query in flight, drops its result and clears the rows
at once. The rows of a query replace the shown ones when it completes. A row of another process with
the same PID (create times known and different) is left out.

| Command | Enabled when |
|---|---|
| Copy Name | Not stopped |

## ModulesController

Behind `ModulesView`, which receives the rows of a completed search with their order (shared,
immutable), `ShowOrder` for a sort of the rows shown, and the state (`ModulesState`). It drives the
Modules tab and `qi modules`.

- The query (pattern, regular expression, Mapped views, Relocated only, PID or name prefix) is model
  state, checked as `HandlesController`'s. The Modules tab's also asks for a row per process whose
  modules could not be read.
- One search runs at a time; one started over another cancels it and drops its result. The service
  gives one result at the end, so the rows shown stay until a search completes; Refresh runs their
  query again.
- The order goes with the search, whose rows arrive sorted on its worker. A header click also sorts
  the rows shown (`ModuleService::Sort`, busy); one during a search, or Show NT Paths under a Path
  sort, sorts the arriving rows again before they show, as part of the search.
- `SearchFor` takes a pattern from the Handles tab and searches; a refused one only shows why.
- Auto-refresh runs as `HandlesController`'s.

| Command | Enabled when |
|---|---|
| Search | Not stopped, the pattern accepted |
| Cancel | Not stopped, a search in flight |
| Refresh | Not stopped, a search has completed |
| Every other command | Not stopped |

## ProcessModulesController

Behind `ProcessModulesView`. It drives the lower pane's Modules view as `ProcessHandlesController`
does the Handles view, through `ModuleService::Search` for the PID, mapped views and the reason of a
failed process included. One PID is one process in a module snapshot, so a reuse leaves every row
out.

| Command | Enabled when |
|---|---|
| Copy Path | Not stopped |

## Testing

Controller tests drain a `ManualDispatcher` on the test thread, with no sleep. The fakes
(`test/fakes.h`) record the thread of every call; a call off the test thread fails the test in
`TearDown`.

| Test | Guards |
|---|---|
| `ProcessesControllerTest` | The `ProcessesController` contract above, in three source files; also a submission that throws after its task was queued, a closed Dispatcher and a controller destroyed with results queued |
| `HandlesControllerTest` | The `HandlesController` contract above: batches appended, a replaced search dropped, cancel, failure, a refused pattern, Refresh, Auto-refresh, the sort, a sort of replaced rows dropped, an Auto-refresh's rows shown with their order and leaving a sort running, hiding stopping an Auto-refresh, `Stop`, batches appended without moving the rows, a small result giving back its room |
| `ModulesControllerTest` | The `ModulesController` contract above: rows and failures of a search, a replaced search dropped, cancel, failure, a refused pattern, the filters and Refresh, the sort, Auto-refresh with a stale result, `SearchFor`, the enablement table, `Stop` |
| `ProcessModulesControllerTest` | The `ProcessModulesController` contract above: the virtual size as the change mark, a process change, a PID reuse, a canceled and a failed query, a hidden pane, `Stop` |
| `DotNetTrackerTest` | The `DotNetTracker` contract above |
| `ProcessHandlesControllerTest` | The `ProcessHandlesController` and `SelectionQuery` contracts above: a query per selection while visible, the handle-count condition and the rest as long as the query, a hidden pane querying the newest selection when shown, a process change canceling with the stale batch and result dropped by generation alone, a PID reuse left out, `Stop` |
| `ShellControllersTest` | `ShellController` but its restart, `LogController` and `AboutController`: stale reads, notices, enablement and `Stop` |
| `ShellControllerTest` | The elevated restart: nothing starts before the settings are written, and the window closes only once the new instance shows |
| `SymbolsControllerTest` | The `SymbolsController` contract above: the enablement table, the fields trimmed and the default cache, a refused choice, Open and Clear Cache ignoring the server field, Test and Clear Cache waiting for each other, a field change, Test busy and Stop, a stale result after closing and Stop after reopening, the first-server notice, `Stop` |
| `ThreadCheckTest` | The off-thread detection of the fakes |
| `BusyCoverageTest` | Every `Workers` submission site is in the [busy coverage](../services/README.md#busy-coverage) table with the kind it states; it reads the sources under `src` and `apps` |
