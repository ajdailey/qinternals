# ProcessesController

The Processes tab's controller in [`controllers`](../README.md), with the trackers that
fill rows on screen.

Behind `ProcessesView`, which receives the arranged rows (`snapshot::ArrangedRows`, immutable), and
the state (`ProcessesState`) whenever a field of it changes. The choices start from the settings
(the `processes.` keys of the [settings README](../../settings/README.md#file-format)) and each
change is saved before it is taken; the filter is not saved.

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
  [SignaturesController](../README.md#signaturescontroller), also for an exiting row, whose check
  then says the process is gone; its verdict shows in Verified Signer also with Verify Signatures
  off. Turning that option on shows Verified Signer, saved as the user's choice; turning it off
  empties the column.
- The file of a process is its image (`services::CheckedFile::process`). The check reads the image
  path from the process just before the open, since a process can rename its running file and put
  another at the path a snapshot read
  ([enrich README](../../enrich/README.md#the-file-of-a-request)).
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

## DotNetTracker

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

## FileFactsTracker

What is known of the files of one list's rows: the lazy tier over a `FileFactsFeed` ([services
README](../../services/README.md#filefactsservice)). The Processes tab and the lower pane's Modules
view have one each.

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
