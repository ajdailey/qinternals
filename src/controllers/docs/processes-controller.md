# ProcessesController

The Processes tab's controller in [`controllers`](../README.md), with the trackers that
fill rows on screen.

Behind `ProcessesView`, which renders the arranged rows (`snapshot::ArrangedRows`) and the state
(`ProcessesState`). The choices start from the settings (the `processes.` keys of the [settings
README](../../settings/README.md#file-format)) and each change is saved before it is taken; the
filter is not saved.

- The pair shown is the newest from `ProcessService::Watch` while updates are live; paused, the pair
  is frozen and the newest is kept for resume. Ambient updates never count as busy.
- The figures are those of the pair shown; while the tab is hidden and updates are live, those of
  the newest pair. Each is unknown with no error while its delta or denominator is missing, and
  carries the read's error when the read failed (`src/system_figures.h`).
- The snapshots read what the shown columns and the switched-on highlights need, and always the
  user and the image path, which the filter matches and the icons load from.
- Each new pair and each change of the order, filter, pseudo rows, highlights or heatmap requests
  one arrangement (`ProcessService::Arrange`) of the pair shown: continuous for a pair, busy for a
  user change. One runs at a time; a later request waits for it and starts with the newest choices
  and pair. A user change also cancels the one in flight. A failed arrangement keeps the rows shown.
  A hidden tab arranges nothing until it shows again.
- Each arrangement marks new and exiting rows against the snapshot shown before it. A choice on the
  pair shown keeps its marks, a resume marks what changed during the pause, and a tab shown again
  marks nothing.
- Hiding the column the list is sorted by returns to the tree.
- The selection clears when its process leaves the snapshot shown; a row the filter leaves out stays
  selected.
- `ShowOnScreen` also gives the [FileFactsTracker](#filefactstracker) the rows whose files the shown
  columns and the packed highlight need: the version, the headers, and the signature once Verify
  Signatures is on. Hidden or minimized (`SetMinimized`), none is read. A packer sign found arranges
  the rows again, continuous; every other answer only fills its cells.
- A sort by a column of the files asks for every process's, and places the rows twice: by the
  answers there when the user sorts, and by all of them once the last is in. No answer in between
  moves a row.
- `VerifySignature` checks one process's file through the
  [SignaturesController](../README.md#signaturescontroller), and its verdict shows in Verified
  Signer also with Verify Signatures off. Turning that option on shows Verified Signer, saved as the
  user's choice; turning it off empties the column.
- The file of a process is its image (`services::CheckedFile::process`). The check reads the image
  path from the process just before the open, since a process can rename its running file and put
  another at the path a snapshot read
  ([enrich README](../../enrich/README.md#the-file-of-a-request)).
- While the .NET highlight is on, `ShowOnScreen` passes the processes on screen to the
  [DotNetTracker](#dotnettracker). A changed result arranges the pair shown again, continuous.
- The Network and Disk columns' counts come from one `CounterTracker` each (`counter_tracker.h`):
  the list counts with a session while the tab shows, the window is not minimized and that session's
  column shows. An arrangement sorts and shades by the counts shown when it starts and its rows
  carry them. Of the tables, only the first with known rates after a show or a restore arranges the
  rows again. `traffic_in_rows` and `disk_in_rows` are true while the rows shown carry rates of the
  session the tracker shows: the page leaves a column's cells blank and unshaded otherwise, so no
  earlier session's counts show under a new one.
- The trackers' pause follows Pause Updates. The table with rates shown at the pause stays until the
  resume. An unavailable session sends its own notice, one per show.

`Stop` (shutdown step 1) disables every command and makes later results and input no-ops.

| Command | Enabled when |
|---|---|
| Refresh Now | Not stopped, no Refresh Now in flight |
| Cancel | Not stopped, a Refresh Now in flight |
| Every other command | Not stopped |

## DotNetTracker

Which processes run .NET, for the highlight: a cache by `ProcessKey`, filled through `DotNetService`
for the rows on screen only, top row first, at most 16 processes a batch and one batch at a time.

- A process is checked when first on screen. With evidence of .NET it is not checked again.
- Without evidence, or when it could not be read, it is checked again after each of
  `kDotNetRechecks` if it is on screen, since a process can load a runtime after it started; then
  its result stays.
- A read that failed is kept as the error: the row is in no .NET category, and its description gives
  the reason.

## FileFactsTracker

What is known of the files of one list's rows: the lazy tier over a `FileFactsFeed` ([services
README](../../services/README.md#filefactsservice)). The Processes tab and the lower pane's Modules
view have one each.

- It asks for the rows needed, in their order, and drops the requests of a row no longer needed.
- The version and the headers of every row come before the signatures, in requests of their own: a
  certificate server that does not answer holds up the signature alone.
- Answers are held by row, a process or a module's base, until the row is forgotten. A new snapshot
  asks nothing again, also not for an online verdict the `Enricher` does not keep. Another file
  under the same key starts again.
- After `Recheck`, each needed row with facts has its file opened for its identity alone. Another
  file at the same path is asked for again while the old facts show, and a verdict by hand is
  dropped. A file on a share, which a lazy request does not open, keeps its facts. A file on FAT or
  exFAT (`enrich::FileFacts::entry_place_ids`), whose identity another file can take, is asked for
  again at each recheck.
- An answer that does not last (`FileAnswer::lasting`) is asked for again after each of
  `kFileRechecks` while the row is needed; then it stays.
- Turning Check Revocation Online on asks again for the signatures checked without the servers.
  Turning it off drops what waits for the servers and asks without them; a verdict they gave stands.
- `StopAsking`, the task list's Stop, leaves the rows asked for without an answer until the columns,
  the options or the sort change.
