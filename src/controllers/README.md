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
Turning Verify Signatures on, a Verify Signature and a sort that reads every file give one too.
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
goes on without the choice ([services README](../services/README.md#settings-flush)). While another
program has the settings file open, each restart is refused with the error. Every failure
is a notice and keeps the window open; a declined prompt's is not a warning. An unelevated run's
state shows the banner until `HideBanner`.

A settings save that fails gives one warning notice, `kSettingsUnsaved`, until a save succeeds, which
clears it; `kSettingsUnsavable` says that nothing is saved for the rest of the run, and
`kSettingsFolderUnusable` and `kSettingsFolderNotOpened` that a run as administrator has no settings
folder, since the local application data folder is not confirmed to be the user's or could not be opened.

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
refused choice is an outcome the dialog shows, with nothing run. A missing cache folder that a run as
administrator does not create has an outcome of its own (`kCacheNotCreated`). A field change clears the outcome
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
  the newest pair. `cpu` and `commit` feed the status row; `cpu`, `memory` (physical memory in use
  over `physical_total`), `disk` (the disks' mean active time) and `network` (a `SystemRate`: the
  hardware adapters' bytes per second) feed the column headers. Each is unknown with no error while
  its delta or denominator is missing, and carries the read's error when the read failed
  (`src/system_figures.h`).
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
- `ShowOnScreen` also gives the [FileFactsTracker](#filefactstracker) the rows whose files the shown
  columns and the packed highlight need: the version, the headers, and the signature once Verify
  Signatures is on. Hidden or minimized (`SetMinimized`), none is read. A packer sign found arranges
  the rows again, continuous; every other answer only fills its cells.
- A sort by a column of the files asks for every process's, says how many are left in a notice, and
  places the rows twice: by the answers there when the user sorts, and by all of them once the last is
  in. A row without one is last meanwhile, and an answer or a new pair in between moves no row by it.
- `VerifySignature` checks one process's file through the
  [SignaturesController](#signaturescontroller), also for an exiting row, whose check then says the
  process is gone; its verdict shows in Verified Signer also with Verify Signatures off. Turning that
  option on shows Verified Signer, saved as the user's choice; turning it off empties the column.
- The file of a process is its image (`services::CheckedFile::process`). The check reads the image
  path from the process just before the open, since a process can rename its running file and put
  another at the path a snapshot read
  ([enrich README](../enrich/README.md#the-file-of-a-request)).
- An exiting row keeps its facts while it shows, and asks for none.
- While the .NET highlight is on, `ShowOnScreen` passes the processes on screen to the
  [DotNetTracker](#dotnettracker). A changed result arranges the pair shown again, continuous.
- The Network and Disk columns' counts come from one `CounterTracker` each
  (`counter_tracker.h`; `NetworkCounterTracker` and `DiskCounterTracker`) as
  `CounterSubscriber::kProcessList` (`processes_counters.cpp`): the list counts with a session while
  the tab shows, the window is not minimized and that session's column shows. An arrangement sorts
  and shades by the counts shown when it starts (`ArrangeRequest::traffic`, `disk`), and its rows
  carry them. The first table of each with known rates after a show or a restore arranges the pair
  shown again, continuous; any other table arranges nothing by itself. The trackers' states are
  `ProcessesState::traffic` and `disk_counters`. `traffic_in_rows` and `disk_in_rows` are true while
  the rows shown carry rates of the session the tracker shows (`CounterTracker::session`): the page
  leaves a column's cells blank and unshaded otherwise, so no earlier session's counts show under a
  new one.
- The trackers' pause follows Pause Updates. One that finds rates shown keeps that table, over a
  minimize, a tab switch and a new session too, until the resume; one that finds none takes the
  first table with rates and keeps it. A resume arranges once for both trackers. An unavailable
  session sends its own notice, one per show (`kCountersUnavailable`, `kDiskCountersUnavailable`).
  No command's enablement reads the trackers.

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

### FileFactsTracker

What is known of the files of one list's rows: the lazy tier over a `FileFactsFeed` ([services
README](../services/README.md#filefactsservice)). The Processes tab and the lower pane's Modules view
have one each.

- It asks for the rows needed, in their order, and drops the requests of a row no longer needed
  (scrolled away, or a hidden or minimized list). Each request has an id, so a late answer to a dropped
  one changes nothing.
- The version and the headers of every row come before the signatures, in requests of their own: a
  certificate server that does not answer holds up the signature alone.
- Answers are held by row, a process or a module's base, until the row is forgotten. A new snapshot asks
  nothing again, also not for an online verdict the `Enricher` does not keep. Another file under the
  same key starts again, and so does a used PID, which is another process. `Forget` gets each row
  with its file, so a list forgets a row whose file changed, on screen or not.
- After `Recheck`, each needed row with facts has its file opened for its identity alone (a request
  for no fact, which no task counts). Another file at the same path, a DLL replaced between two loads
  at one base, is asked for again while the old facts show; facts the list does not want now, a verdict
  by hand among them, are dropped. A file on a share, which a lazy request does not open, keeps its
  facts. A file on FAT or exFAT (`enrich::FileFacts::entry_place_ids`), whose identity another file
  can take, is asked for again at each recheck; a check still open then stands, so one slower
  than the rechecks answers.
- An answer that does not last (`FileAnswer::lasting`) is asked for again 1 and 10 minutes after it
  (`kFileRechecks`), at the next `Show` while the row is needed; then it stays. A recheck dropped
  before its answer is not counted. Verify Signature asks at any time.
- Turning Check Revocation Online on asks again for the signatures checked without the servers. Turning
  it off drops what waits for the servers and asks without them; a verdict they gave stands.
- A check the user asks for drops the lazy requests for its file once it has started (`Hold`), and
  none follows until it ends. A refused one drops none.
- `StopAsking`, the task list's Stop, leaves the rows asked for without an answer until the columns, the
  options or the sort change. `stopped()` lists them, for the rows' descriptions.

## SignaturesController

Behind `SignaturesView`: the two signature options, saved as they change, and Verify Signature. The
lists' controllers follow the options (`Start`). Nothing is checked by the options alone but the rows on
screen of a list that shows a signature column, and only with Verify Signatures on. Turning it on while
servers are asked gives a notice that says so and names the option that stops it.

Verify Signature runs one check at a time, busy, under the revocation option of the moment. Turning
Check Revocation Online off during an online check starts it again without the servers, with the same
result callback, unless the user canceled it; the old check's answer is dropped, though a check already inside Windows runs to its
end. Its notice names the file, the verdict and the signer, a warning unless the verdict trusts the
signer; a failed check gives its error.

| Command | Enabled when |
|---|---|
| Verify Signatures, Check Revocation Online | Not stopped |
| Verify Signature | Not stopped, none in flight |
| Cancel (Stop in the task list) | Not stopped, one in flight |

## Running tasks

`RunningTasks` (`tasks.h`) makes the status bar's task list from the controllers' states: handle and
module searches, an Auto-refresh included, a Verify Signature, and the rows whose files are still read or
checked, each with its figures. A search or a check carries its number (`RunningTask::number`), so a
Stop chosen after it ended stops no later one. To add a kind, add it to `TaskKind`, a line here and a
case to `MainWindow::StopTask`. Reads that last a moment, such as a lower pane query, are not listed.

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
- Auto-refresh runs as `HandlesController`'s. Its searches pass the interval as
  `ModuleQuery::views_reuse`, so System's views come from a rundown at most one interval old; a
  search the user starts runs a new rundown.
- With Verify, off at first, a search checks every file (`ModuleQuery::check`); the state carries the
  files checked so far. Options > Verify Signatures does not set it. Not verified only, enabled with it,
  leaves out the rows with a plain verified signature, as `qi modules -u`: an untrusted, unknown or
  missing one stays.
- The revocation option is that of the search's start. Turning it off during a search that asks the
  servers starts the search again without them.
- An Auto-refresh starts by itself, so it asks no server and opens no file on a share: a verdict the
  `Enricher` did not keep then shows as not checked online.
- `VerifySignature` checks one row's file; the verdict stays with the row (`ModulesState::checked`, a
  [FileFactsTracker](#filefactstracker) of its own) while the same file is mapped there: a check that
  ends after a search put another file at the base gives that row nothing. A search with a check the
  user asked for drops every such verdict; any other search keeps them and has their files' identities
  read again, so a file replaced at the path loses its verdict. A sort by Verified reads the search's
  verdicts alone.
- `ModulesState::system_views` is the last search's note on System's mapped files that are missing
  ([services README](../services/README.md#moduleservice)); it is no failure.
- Applying a result reads only the rows with such a verdict, found through the result's index by
  process and base (`services::IndexByBase`, built on the search's worker): a whole-system result has
  about 19,000 rows on the test system, too many for a pass on the UI thread.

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
`ModuleQuery::views_reuse`, so System's views come from a rundown at most one interval old. With Verify Signatures on, the signatures of the rows on screen are checked in the background
([FileFactsTracker](#filefactstracker)). A query forgets the facts of a row with another file at its
base, on screen or not, and has the rows on screen with facts read again (`Recheck`). Verify Signature
works as on the Modules tab; with the column hidden, its notice alone gives the verdict.

| Command | Enabled when |
|---|---|
| Copy Path | Not stopped |

## NetworkController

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

## CaptureController

Behind `CaptureView`, over [`CaptureService`](../services/docs/capture.md). It drives `qi capture`;
the window has no view for it. `CaptureState` holds the capture's state, the last failure of a start,
stop or load, whether a load is in flight, and the last export.

| Shown state | From | To |
|---|---|---|
| `kStopped` | The program's start; a stop's result; a failed start; a load's result | A start |
| `kStarting` | `StartCapture`. No event is recorded yet | The start's result |
| `kRunning` | The start's result | A stop, or the capture's own end |
| `kStopping` | `StopCapture` | The stop's result |
| `kEnded` | The capture's own end, with the reason; it stays during and after the stop that follows | The next start |

- A stop while starting cancels the start. When the start won, the controller stops the capture at
  the start's result.
- A capture that ends by itself is stopped here, once and not busy, which stores its last events.
- A failed stop that leaves the capture running keeps its updates and its background count, shows
  the failure and leaves Stop enabled.
- A running capture raises the background count; a start, the user's stop, an export
  and a load are busy.
- An update or a result of an earlier start is dropped.
- Clear empties a stopped capture at once. A running one drops its rows at the merge's next turn: the
  old counts show, and Export is disabled, until an update without `CaptureUpdate::clearing`.
- An export runs beside a capture, one at a time. `ExportState::path` then has where the file is, which
  can be a free name beside a target that could not be replaced. `CancelExport` gives `kCanceled`, another error
  `kFailed`.
- `LoadCapture` shows a capture file in place of the last capture. A failed or canceled load keeps the
  last capture; only a failed one sets `failure`, and `CaptureUpdate::file_refused` when it is the
  output file's. `CancelLoad` ends it.
- `Stop` cancels a start, an export and a load. The program's shutdown stops a running capture.

| Command | Enabled when |
|---|---|
| Start, Load | Not stopped, no capture, no start, stop or load in flight |
| Stop | Not stopped, a start not yet canceled or a running capture, no stop or load in flight |
| Clear, Export | Not stopped, a start or a load has succeeded, no start, stop or load in flight; Export also with no export in flight and no clear still to show |

## Testing

Controller tests drain a `ManualDispatcher` on the test thread, with no sleep. The fakes
(`test/fakes.h`) record the thread of every call; a call off the test thread fails the test in
`TearDown`.

| Test | Guards |
|---|---|
| `ProcessesControllerTest` | The `ProcessesController` contract above, in three source files (the counting in `ProcessesCountersTest`); also a submission that throws after its task was queued, a closed Dispatcher and a controller destroyed with results queued |
| `HandlesControllerTest` | The `HandlesController` contract above: batches appended, a replaced search dropped, cancel, failure, a refused pattern, Refresh, Auto-refresh, the sort, a sort of replaced rows dropped, an Auto-refresh's rows shown with their order and leaving a sort running, hiding stopping an Auto-refresh, `Stop`, batches appended without moving the rows, a small result giving back its room |
| `ModulesControllerTest` | The `ModulesController` contract above: rows and failures of a search, a replaced search dropped, cancel, failure, a refused pattern, the filters and Refresh, the sort, Auto-refresh with its views reuse and a stale result, `SearchFor`, the enablement table, `Stop` |
| `CaptureControllerTest` | The `CaptureController` contract above, over a fake service: each state with its commands and counts, a canceled start that won, the capture's own end, a failed stop, a stale update, a clear that has not shown yet, an export beside a capture, a load, a failed and a canceled one, `Stop` in every state |
| `ProcessModulesControllerTest` | The `ProcessModulesController` contract above: the virtual size as the change mark, the update interval as `views_reuse`, a process change, a PID reuse, a canceled and a failed query, a hidden pane, the signatures of the rows on screen, another file at a base on screen and off, a check that ends after another file came, `Stop` |
| `DotNetTrackerTest` | The `DotNetTracker` contract above |
| `FileFactsTrackerTest` | The `FileFactsTracker` contract above, on a clock the test moves |
| `ProcessesFilesTest` | The file reads of the Processes tab: by column, highlight and screen, hidden and minimized, a reused PID and the exiting row, an option changed during a check, Verified Signer shown by the option, the sort's two placements, Verify Signature and a refused one, Stop and the rows it stopped |
| `ModulesChecksTest` | Verify and Not verified only, the revocation option before and during a search, the progress, what an Auto-refresh asks, a verdict by hand kept by file, through an Auto-refresh, and after a late check |
| `SignaturesControllerTest`, `RunningTasksTest` | The options, their notice, a check and its ends, a check started again without the servers but not a canceled one; each task from its state and number |
| `NetworkControllerTest` | The `NetworkController` contract above: live snapshots marked against the one shown, the pause and the resume, hidden and shown again, a filter change after shown again, live and paused, a list started hidden, an arrangement in flight or queued at a hide, one in flight across a hide and a show landing after the first snapshot shown again, a resume while hidden, no lookup while hidden, a failed arrangement, a stale arrangement, a filter keeping the marks, Refresh Now and its cancel, one in flight across a hide and a show, the lookups of the rows on screen and of every row, `Stop` |
| `NetworkChoicesTest` | The start choice, the forwarded pause, the columns and the sort saved before they take effect, a sort arranged busy with the counts shown and reversed by a second click, Resolve Addresses saved first, one notice per new set of unread tables, Column Sets never enabled |
| `NetworkCountersControllerTest` | The counters: counting while visible, a new count per show with the last one's update dropped, one notice per show and a retry, the unelevated state, the pause freezing the table with its lost count, over a hide too, taking the first with rates of a session started while paused, and showing none once the session fails, an interval change, a hidden list never counting, a counters update arranging nothing between snapshots or during an arrangement, `Stop`. The fakes are in `test/network_fakes.h` and `test/counters_fakes.h` |
| `ProcessesCounterCellsTest` | The Network and Disk cells, as the page reads them: blank from a new session until the rows with its rates, live, paused, after a failure and a show, and with an arrangement in flight over a hide; a resume onto new sessions arranging once |
| `ProcessesCountersTest` | The Processes tab's counting with each session: by tab, minimize and the session's own column; an interval change; the counts an arrangement reads, frozen by a pause, over a minimize and a tab switch too; the first table with rates after a show or a restore arranging; the first rates held where a pause found none (pressed while hidden, a column added, a new session); the unelevated status without a notice, enablement unchanged; the disk session's own notice; `Stop` |
| `ProcessHandlesControllerTest` | The `ProcessHandlesController` and `SelectionQuery` contracts above: a query per selection while visible, the handle-count condition and the rest as long as the query, a hidden pane querying the newest selection when shown, a process change canceling with the stale batch and result dropped by generation alone, a PID reuse left out, `Stop` |
| `ShellControllersTest` | `ShellController` but its restart, `LogController` and `AboutController`: stale reads, notices, enablement and `Stop` |
| `ShellControllerTest` | The elevated restart: nothing starts before the settings are written, and the window closes only once the new instance shows |
| `SymbolsControllerTest` | The `SymbolsController` contract above: the enablement table, the fields trimmed and the default cache, a refused choice, Open and Clear Cache ignoring the server field, Test and Clear Cache waiting for each other, a field change, Test busy and Stop, a stale result after closing and Stop after reopening, the first-server notice, `Stop` |
| `ThreadCheckTest` | The off-thread detection of the fakes |
| `BusyCoverageTest` | Every `Workers` submission site is in the [busy coverage](../services/README.md#busy-coverage) table with the kind it states; it reads the sources under `src` and `apps` |
