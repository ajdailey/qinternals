# services

Asynchronous adapters between the controllers and the components: each method starts a component
call on the right `Workers` pool and delivers the result to the controller thread through the
`Dispatcher`. A core library; the threads it asks `Workers` for are `qi-elevate` ([Elevated
restart](#elevated-restart)), `qi-launch` and `qi-open-<what>` ([Launcher
calls](#launcher-calls)), `qi-names` and `qi-token-sid` ([HandleService](#handleservice)),
`qi-capture-names` and `qi-capture-reads` ([CaptureService](docs/capture.md)), and, for the
shutdown's [release work](../workers/README.md#release-work), `qi-settings-exit` and
`qi-capture-file`. The program's `Enricher`, which the
services are given, starts `qi-verify-<n>` for a check of a file,
[NetworkService](#networkservice) starts `qi-dns-<n>` (its `AddressNames`) and
the [counters services](docs/counters.md) start `qi-etw-network` and `qi-etw-disk` (their sessions'
consumers). A capture starts its own threads ([capture README](../capture/README.md)).

## Dependencies

`services` links the components (`capture`, `etw`, `snapshot`, `history`, `names`, `paths`, `query`,
`enrich`, `log`, `settings`, `startup`) and `native` `PRIVATE`, and the model libraries
(`snapshot_model`, `history_model`, `names_model`, `query_model`, `enrich_model`) `PUBLIC`, with
`common` and `workers`. A controller can therefore use the values a component produces but cannot
name a component call: a component header does not compile in `controllers` (planted case
`controller-component-include`). Public headers hold no `std::future` or its relatives (Semgrep
`controller-api-no-futures`).

## Operations

| Header | Contents |
|---|---|
| `operation.h` | `Completion<T>`, `Updates<T>`, `Ticket`, `kErrorCancelled`, `kErrorInvalidParameter` |
| `busy.h` | `ActivityCounts`, `BusyGuard`, `Busy` |
| `process_service.h` | `ProcessService`, `MakeAmbientProcessService` |
| `handle_service.h` | `HandleService`, `HandleQuery`, `FoundHandle`, `HandleBatch`, `HandleSearchResult`, `MakeHandleService` |
| `module_service.h` | `ModuleService`, `ModuleQuery`, `ModuleOrder`, `FoundModule`, `ModuleFailure`, `SystemViewsNote`, `ModuleSearchResult`, `MakeModuleService` |
| `capture_service.h` | `CaptureService`, `CaptureStart`, `CaptureLoad`, `CaptureUpdate`, `CaptureStatus`, `CaptureLosses`, `CostlyRows`, `ExportProgress`, `ExportedFile`, `MakeCaptureService` ([CaptureService](docs/capture.md)) |
| `checked_file.h`, `verdict_text.h` | `CheckedFile`, the file of a row; the words of a verdict and of a module's path ([Verdict words](#verdict-words)) |
| `dotnet_service.h` | `DotNetService`, `MakeDotNetService` |
| `file_facts_service.h` | `FileFactsService`, `FileFactsFeed`, `FileWants`, `FileAnswer`, `MakeFileFactsService` |
| `network_service.h` | `NetworkService`, `NetworkFilter`, `NetworkArrangeRequest`, `NetworkRows`, `ShownEndpoint`, `EndpointMark`, `AddressNameMap`, `MakeNetworkService` |
| `network_choices.h`, `network_text.h` | `NetworkChoices`, where a network list saves Resolve Addresses, its columns and its sort, and `NetworkViewChoice`; the endpoint text `qi network` and the Network tab share ([NetworkService](#networkservice)) |
| `time_text.h` | `LocalTimeText`: a time in the current zone, the Processes tab's Start Time and the Network tab's Created |
| `counters.h`, `counters_service.h` | `CounterStatus`, `CounterUpdateOf<Table>`; `CountersService<Table>`, `CounterSubscriber`, `CountersContext` ([Counters](docs/counters.md)) |
| `network_counters.h`, `network_counters_service.h` | `CounterUpdate`, `NetworkCounterTable`, `EndpointCounts`, `CounterKey`, `CounterKeyOf`; `NetworkCountersService`, `MakeNetworkCountersService` |
| `disk_counters_service.h` | `DiskCounterUpdate`, `DiskCountersService`, `MakeDiskCountersService` |
| `log_service.h`, `about_service.h`, `settings_service.h`, `file_service.h` | `LogService`, `AboutService`, `SettingsService`, `FileService`: the shell's services |
| `restart_service.h` | `RestartService`: File > Restart as Administrator |
| `shell_services.h` | `ShellContext`, `ShellServices`, `MakeShellServices`; component types are only forward-declared |
| `launcher.h` | `Launcher`: opens a folder or URL in the shell, shows a file in its folder, or starts a program elevated; implemented by the ui library, so no core library imports `shell32` |

Every method that delivers a result takes the generation the controller started the operation with
and passes it back with the result; the controller must drop a result whose generation is not its
current one. A one-shot operation returns a `Ticket` whose `Cancel` stops the task's
`std::stop_token`, and its `Completion` runs exactly once on the controller thread:

| Outcome | Result |
|---|---|
| The task returned | Its value or error |
| The task threw | ERROR_INTERNAL_ERROR with the exception text; the task wrapper also records and logs it |
| Canceled or refused before it ran | ERROR_CANCELLED (the task's `Delivery` was destroyed unrun) |
| Dispatcher closed (shutdown step 1) | Never runs |

A busy operation takes a `BusyGuard` from the controller's `ActivityCounts`; a continuous one may
take a continuous guard, which raises the controller's background count. The posted task
releases the guard before it runs the completion, so the completion reads the lowered counts. When
the Dispatcher drops the posted task, the guard is released where the task is destroyed, on a worker
or the closing thread, so the counts are atomics. When the post itself fails (out of memory), the
guard is released on the worker and the controller does not publish: its view keeps the busy state
until its next publication.

A continuous operation (`Watch`) calls its `Updates` with the newest value until `StopWatching`: a
value not yet delivered is replaced by a newer one.

### Task names

Every task a service posts to the Dispatcher carries a name, which `Win32Dispatcher` times it under
([ui README](../ui/README.md#ui-task-limit)):

| Name | Posted by |
|---|---|
| `<site> result` | A `Delivery`: the result of the submission site of that name in the [busy coverage table](#busy-coverage), such as `handle search result` |
| `process watch` | `ProcessService::Watch` |
| `warnings watch` | `LogService::WatchWarnings` |
| `saves watch` | `SettingsService::WatchSaves` |
| `handle batch` | `HandleService::Search`: a batch of rows |
| `file facts answers` | A `FileFactsFeed`: the answers since the last delivery |
| `module check progress` | `ModuleService::Search` with a check: the files checked so far |
| `handle auto-refresh tick`, `module auto-refresh tick` | `HandleService::RunEvery`, `ModuleService::RunEvery` |
| `network watch` | `NetworkService::Watch` |
| `<session> counters network list`, `<session> counters process list` (`network` or `disk`) | `CountersService::Count`: the update of each subscriber |
| `capture update`, `capture export progress` | `CaptureService::Start`: the state; `CaptureService::Export`: the rows written |
| `<session> counters last stop` | `CountersService::Stop`: the last subscriber's, which stops the session when it runs |

## ProcessService

`MakeAmbientProcessService` builds the `ProcessService` over `history::AmbientRefresh`. It installs
the refresh's published listener, so one service serves one refresh.

| Method | Pool | Busy | Delivers |
|---|---|---|---|
| `Watch` | Ambient run's thread | Continuous | Each published pair, coalesced: one delivery queued at a time, carrying the newest pair |
| `SetInterval`, `SetColumns` | The caller's thread | - | Nothing: restart the ambient timer; give the next runs their columns |
| `RefreshNow` | I/O | Busy | One `AmbientRefresh::RunNow`; its pair also reaches `Watch` |
| `Arrange` | CPU | Busy or continuous, as the guard passed | The rows `snapshot::Arrange` makes of the request |
| `ReadSystemHistory` | CPU | Continuous | A copy of the system counter history |
| `ReadProcessHistory` | CPU | Continuous | A copy of one process's counter history; null without a ring |

Queued tasks use the service and the refresh, so both, with the `Workers` and the `Dispatcher`,
outlive `Workers::Shutdown`.

## HandleService

`MakeHandleService` builds the service over this system's sources: the handle table, process list
and name sources the probe report allows, the path map and the invariant upper-case table. Building
the last two blocks, so a program calls it from a worker. It asks `Workers` for the terminable
`qi-names` thread and the abandonable `qi-token-sid` thread (`TokenAccounts`), which looks up
token users' account names with `snapshot::AccountNames`. A search waits for an account name until
its stop token is requested, then names the token by its SID: a lookup blocked on an unreachable
domain controller holds neither the search nor the shutdown's join, and is left to end with the
process ([workers README](../workers/README.md#abandonable-threads)).

| Method | Pool | Busy | Delivers |
|---|---|---|---|
| `CheckPattern` | The caller's thread | - | The refusal of a regular expression; compiling is bounded by the pattern length limit ([query README](../query/README.md)) |
| `Search` | I/O, then `qi-names` for each name query | Busy or continuous, as the guard passed | Batches of matching rows with the progress, at least every 100 ms or 4,096 rows; then the result |
| `Sort` | CPU | Busy or continuous, as the guard passed | `SortHandles` over the rows passed: their indexes in the order |
| `Discard` | CPU | Continuous | Nothing: drops the rows passed, so a large result is not freed on the controller thread |
| `RunEvery` | CPU (`Workers::Every`), then the Dispatcher | Continuous | A tick every period until the ticket cancels the timer |

A search takes one handle snapshot, keeps the rows of the query's processes (PID, or a prefix of the
image name) and type, and names each through a `names::NameResolver`, tokens last inside
`native::BackgroundModeScope` as part of the same busy search. A row's `name` is the path map's
display form of the NT name, which `nt_name` keeps. The pattern is a substring (`FindStringOrdinal`
without case) or a `query::Regex` over the upper-case table, matched against both forms. A row
without a name, with or without a reason, shows only with `HandleQuery::unnamed`, and the pattern
does not filter it. A refused pattern fails with `ERROR_INVALID_PARAMETER`; a canceled search with
`ERROR_CANCELLED`, after any batch already posted. One whose rows take more than 1 GiB (500,000
handles take some 300 MiB) ends with `ERROR_NOT_ENOUGH_QUOTA` and a text that asks for a narrower
search; the rows found until then stay.

The pattern compiles once per search, and one `query::Regex::Workspace` serves every name the search
matches.

`SortHandles` compares text without case (`native::CompareIgnoringCase`), numbers by value and the
name in the form `HandleOrder::nt_paths` picks, in a stable sort: equal rows keep the order found.

## ModuleService

`MakeModuleService` builds the service over the process list, loader walk and image flags the probe
report allows (`snapshot::ModuleSnapshotter`), System's views (`snapshot::ChooseSystemViews`: the
map-file rundown when elevated), the path map, the upper-case table and the program's
`enrich::Enricher`; it blocks, so a program calls it from a worker.

| Method | Pool | Busy | Delivers |
|---|---|---|---|
| `CheckPattern` | The caller's thread | - | As `HandleService::CheckPattern` |
| `Search` | I/O | Busy or continuous, as the guard passed | One result: the rows, their order (`SortModules`) when one is asked for, their index by process and base (`IndexByBase`), the processes read and those whose modules could not be read. With a check, before it: the files checked so far, when the count changed, at most every 100 ms |
| `Sort` | CPU | Busy | `SortModules` over the rows passed |
| `Discard`, `RunEvery` | CPU | Continuous | As `HandleService`'s |

A search takes one module snapshot of the query's processes (PID or name prefix) and keeps the rows
its filters (`ModuleFilter`) show:

- the pattern, a substring or a `query::Regex` compiled once, against either form of the path;
- without `mapped_views`, only images mapped executable: no data view and no image resource;
- with `relocated_only`, only `Relocation::kForced`. ASLR moves nearly every image, so its rows do not
  count as relocated; most kernel drivers do, since the system moves them whatever their file allows.

| `FoundModule` | Holds |
|---|---|
| `path` | The loader path, else the path map's display form of the NT path. For an image in the WOW64 loader list, the mapped file's drive or UNC path when it has one (`ShownPath`), since a 32-bit process's loader path can name the 64-bit file in `System32` |
| `mapped_file` | The mapped file's display form when `path` names another file ([Mapped file](#mapped-file)), else empty |
| `file` | The mapped file as a drive or UNC path, for Open File Location: from the NT path, else the loader path; empty without one |
| `facts` | The signature and version of the file, for a query with a `check`; null for a row without a file |
| `failure` | Why the process's modules could not be read, or why some are missing. Such a row stands for its process under `failed_processes`, while neither a pattern nor `relocated_only` filters the rows |

`ModuleSearchResult::system_views` states what the rows leave out of the files mapped into the
System process: that the views could not be read, with the error, that some may be missing, that
none has a name, or how many have none. It is empty where System is outside the query, has a failure
of its own, or the query lists no mapped view.

`share_headers` also reads the image headers of files on a share ([snapshot
README](../snapshot/README.md#module-snapshot)). `qi modules` sets it. The GUI does not: Auto-refresh
and the lower pane query by themselves, and a server that does not answer would hold I/O workers.

`check` reads the facts of each row's file through the [`Enricher`](../enrich/README.md#enricher), with
one normal request per distinct file, files on a share included. Paths are compared exactly, since a
folder can tell names apart by case. The search waits for every answer on its I/O worker and delivers
the rows with their facts. Under `unverified_only` it then leaves out the `kVerified` rows.

- The file checked is the one mapped at the row's base when the check runs, which must be the row's
  file, bound by a lock, a data file by its name alone (`CheckedFile::base`, `data`, [enrich
  README](../enrich/README.md#the-file-of-a-request)), through the first row of each file, then each
  next row when that process exited or unmapped it, and the NT path alone only when every row's is
  gone. Another row takes that answer only while its own base maps the file (`GetMappedFileNameW`,
  one handle per process for the search), read with the file locked at its path
  (`enrich::Enricher::WhileLocked`; a mapped data file unlocked), or its process is gone; else it
  reads `kChanged`. On FAT and exFAT, where a file moved into the checked file's directory entry
  takes its identity, each other row is checked by itself instead. A main
  image row is checked by itself, so its image in memory is compared for its process; a driver's
  by its NT path, `\??\` as `\GLOBAL??\`. A row without an NT path is checked by the path its process
  reports in its loader list, which that process can write, only on a local drive and under `\\?\`
  (`enrich::FileTarget::stated`). A row of `snapshot::ModuleRow::main_image_unidentified` is checked
  as a module, and its signature's `image` reads `main image not identified`.
- Without `asked`, for a search that started by itself, the checks are lazy: they come after every other
  one, and a file on a share is not opened.
- A canceled search, or the shutdown, drops the checks that have not started and does not wait for
  one that runs. A check that ends unanswered as the shutdown begins cancels the search too.
- When a thread for a check or an answer cannot start, the search fails with that error.
- Each such search holds one of the I/O pool's 4 threads and needs another for its answers: 4 at once
  wait for each other until canceled.

### Mapped file

A process writes its own loader list, so the path in it can name another file than the one mapped, which
the facts are of. `MappedNames` compares the two for each row, the shown path first in display form
(`\SystemRoot` as the Windows folder):

- Paths equal but for case are one file.
- A mapped file on a share is not opened: the shown path in NT form (`PathMap::ToNt`, a mapped drive
  through its redirector) must name the same server, share and path, else it is another file. Another
  name of the same server counts as another file.
- Otherwise the identities of both files decide, each opened for its attributes, the shown path only
  where `native::OnLocalDrive` accepts it. A path whose file is gone or cannot be opened names another
  one, as after a rename of a loaded file.

`ModulePathText` writes the mapped file after the path.

Case alone tells no two files apart here, so a folder that does can hide the difference.

### Search handles

The snapshotter's process handles are closed after each search (`ReleaseHandles`), as
`HandleService`'s are.

A refused pattern fails with `ERROR_INVALID_PARAMETER`, a search canceled before its result is whole
with `ERROR_CANCELLED`.

## Verdict words

`VerdictText` gives a verdict's words and `SignerText` puts the signer's name after them where the
verdict trusts it ("verified: Mock Signer"), so a cut cell keeps the verdict; `LoadVerdictWords` reads them from `apps/verdict_strings.rc`, which both programs
include, so `qi modules -s` and the GUI say the same. A missing revocation status is always part of the
text.

## FileFactsService

Checks of files for the window's lists, over the program's [`Enricher`](../enrich/README.md#enricher).

| Method | Busy | Behavior |
|---|---|---|
| `OpenFeed` | Continuous, with no guard | A `FileFactsFeed` per list. `Request` asks for the wanted facts of one file at lazy priority, so a file on a share is not opened, or for no fact, for its identity; `Drop` forgets it. The answers arrive together, at most every 100 ms (`kFactsInterval`), by a timer that runs only while a request is open. A request that fails at once is delivered in a task of its own |
| `Verify` | Busy | The signature and version of one file, at normal priority, also on a share. An I/O worker waits for the answer, as a search with a check does. A cancel ends the wait, not a check that runs |

Every answer has facts: a file that could not be read, or a check without a thread, gives facts that say
so. `FileAnswer::lasting` is false for an answer another check can change: a failure, a file that changed
meanwhile, and a verdict a server can change (`enrich::CanKeep`). On a share it is true. `SameFile`
tells a list whether facts read from one identity hold for the identity a later answer gives; never
for a file on FAT or exFAT (`enrich::FileFacts::entry_place_ids`).

## NetworkService

`MakeNetworkService` builds the service over `snapshot::EndpointSnapshotter` (the endpoint tables
and the process list the probe report allows) and an `enrich::AddressNames` of its own. The
counters session is `NetworkCountersService`'s ([Counters](docs/counters.md)).

| Method | Pool | Busy | Delivers |
|---|---|---|---|
| `Take` | I/O | Busy | One endpoint snapshot: Refresh Now, `qi network` |
| `Watch` | I/O, now and every interval (`Workers::Every`) | Continuous | Each snapshot, coalesced: one delivery queued at a time, carrying the newest |
| `StopWatching` | The caller's thread | - | Nothing: cancels the timer; nothing reads the tables until the next `Watch`, and a snapshot still reading reaches no later `Watch` (`CoalescedWatch::OfferFrom`) |
| `Arrange` | CPU | Busy or continuous, as the guard passed | `NetworkRows`: the snapshot's rows that pass the filter, marked against the previous snapshot (`snapshot::Diff`), with the previous snapshot's closed rows that pass it, in key order, then stably by the request's `NetworkOrder`: text without case, addresses by their bytes then the port, a counter column by the request's counts with an uncounted row first |
| `Resolve` | I/O, background mode | Continuous | One map of the addresses' names (`AddressNames::Resolve`), once each has its answer or 5 s after the task starts its lookups; `ERROR_CANCELLED` after Cancel |

`NetworkFilter` matches its text without case against the process name, both address texts and the
decimal ports, and has the PID, the process-name prefix and the TCP, UDP and Listening switches;
Listening covers TCP rows in the LISTEN state. A `TIME_WAIT` row carries the owner of the
connection row it follows ([`snapshot`](../snapshot/README.md#endpoint-snapshot)), so a PID or
process filter keeps an active close as a changed row; one with no earlier row in the watch, or
whose owner has exited, has PID 0. Marks are
per row: of two sockets under one key, one
can show closed while the other stays unmarked, equal creation times included (each
`snapshot::EndpointId` marks as many rows as `Diff` lists it). A row of a table that
failed in either snapshot is neither new nor closed.

`network_text.h` forms what both presentations show of a row without words of their own, which
each passes in: the process column (`NetworkProcessText`), an endpoint with its port name and the
host name in parentheses after it, IPv6 addresses in brackets (`NetworkEndpointText`), the host name
alone (`NetworkNameText`), the local end without one (`LocalNaming`), the creation time in UTC (`CreatedText`, `qi network`) and in local time
(`CreatedLocalText`, the Network tab), and what a counter cell shows for a counter status
(`CounterCellOf`: blank for a TCP listener and before a session; its status-only form for the
Processes tab's Network and Disk columns). `CreatedLocalText` is blank before 1970 and otherwise
`LocalTimeText` (`time_text.h`), which the Processes tab's Start Time calls too.

`SettingsService` is the GUI's `NetworkChoices` and reads them at start (`network_view()`) under
the `network.` keys ([`settings`](../settings/README.md)); `qi network` saves nothing.

A table the watch finds failing is logged at WARN, and one that reads again at INFO: one line per
change, never one per snapshot. `Take` logs a failed table at DEBUG only: its caller reports it
(`qi network` on stderr after the rows), and `qi.exe` writes WARN to stderr. Destroy the service
after the workers' join and before the `Workers` object: its destructor cancels the timers.

## Counters

`MakeNetworkCountersService` and `MakeDiskCountersService` build the two `CountersService`s, each
over one ETW session that runs while a list counts with it: the bytes per connection and process,
and the disk bytes per process. The sessions, their statuses, the rates and the disk figures are in
[Counters](docs/counters.md). `qinternals.exe` makes both after `MakeNetworkService`; `qi.exe` makes
none. Destroy each after the workers' join and before the `Workers` object, as `NetworkService`.

## DotNetService

`Detect` runs `snapshot::DotNetDetector::Detect` for each process passed, one after the other on one
I/O worker in background mode (`Priority::kLazy`), and delivers one result per process. It is
continuous and takes no guard, so it raises neither count. A cancel takes effect between two
processes, and during the WOW64 layout check. One check is an `OpenProcess`, a walk of the loader
lists and a read of the image's size and write time, and for a file not read before or changed since,
a read of its headers and exports. Its time is not measured.

## Shell services

`MakeShellServices` builds the six shell services over a `ShellContext` (Workers, Dispatcher, Log,
`Launcher` ([ui](../ui/README.md#launchers)), the settings location and store, the symbol downloader and engine, the program name, the
probe report, the run's arguments).
They share one settings value: each change saves on the I/O pool, one save at a time, also when the
program closes before the save ran, and a change during a save is saved by the running task. Without
a settings folder, saving is skipped, and attaching the debug log file, Open Log Folder and Save
Diagnostics fail with ERROR_PATH_NOT_FOUND. `WatchSaves` then delivers `ShellContext::unusable_folder`
once, when a run as administrator may not use that folder. A failure is logged at WARN, with three exceptions: a
failed read of the About strings (not logged), a failed attach (logged at ERROR by the log,
`ERROR_BUSY` not at all) and a failed app-mode read (logged at DEBUG). The services, like
`ProcessService`, must outlive the join of `Workers::Shutdown`.

| Method | Pool | Busy | Delivers |
|---|---|---|---|
| `LogService::ReadRecentLines` | CPU | Busy | The recent lines |
| `LogService::WatchWarnings` | The logging thread | Continuous | The WARN and ERROR count, coalesced, now and after each such line (the log's one warning listener) |
| `LogService::SetDebugLogFile` | I/O | Busy | The attached file's path, or none once detached; saves `log.file` |
| `LogService::OpenLogFolder` | [`Dedicated`](#launcher-calls) | Busy | `logs` created owner-only, then opened through the `Launcher` |
| `LogService::SaveDiagnostics` | I/O | Busy | The zip's path (`log::WriteDiagnostics`, after the writer drains for up to 2 s when a log file is attached) |
| `AboutService::ReadAbout` | I/O | Busy | The About lines (`startup::FormatAbout`) |
| `AboutService::OpenProjectPage` | [`Dedicated`](#launcher-calls) | Busy | `kProjectUrl` opened through the `Launcher`; no other URL |
| `FileService::OpenFileLocation` | [`Dedicated`](#launcher-calls) | Busy | The file's folder shown with the file selected, through `Launcher::ShowInFolder` |
| `SettingsService::ReadAppMode` | I/O | Continuous | Whether Windows' app mode is dark; the read logged at DEBUG |
| `SettingsService::SaveTheme` | I/O | Continuous | Nothing: saves `view.theme` |
| `SettingsService::SaveSignatureOptions` | I/O | Continuous | Nothing: saves the `signatures.` keys |
| `SettingsService::SaveProcessesView` | I/O | Continuous | Nothing: saves the `processes.` keys ([settings README](../settings/README.md)) |
| `SettingsService::WatchSaves` | The saving thread | Continuous | The first of several failed saves, a failure that turns out to last for the run, and the save that ends them, coalesced; at once a load that left saving disabled |
| `SettingsService::Flush` | I/O | Busy | Whether the choices are in the file ([Settings flush](#settings-flush)) |
| `RestartService::Restart` | I/O | Busy | Success once the elevated instance's window shows ([Elevated restart](#elevated-restart)) |
| `SymbolService::Test` | I/O | Busy | The name of `NtClose` in this system's `ntdll.dll`, from its PDB found in the cache or downloaded ([Symbols](#symbols)) |
| `SymbolService::ClearCache` | I/O | Busy | The files deleted (`enrich::ClearSymbolCache`) |
| `SymbolService::OpenCache` | [`Dedicated`](#launcher-calls) | Busy | The cache folder, created owner-only when missing, opened through the `Launcher` |

### Settings flush

`Flush` waits for a save in progress, then writes the newest settings when a choice is not in the
file yet. Its result does not depend on whether a queued save or the flush meets a failure first.

| State | `Flush` |
|---|---|
| Every choice saved, or none made since the load; no settings folder | Writes nothing, succeeds |
| A choice not saved, saving enabled | Writes, and completes with the write's result; a failure leaves the choice for the next flush to write |
| A choice not saved, saving disabled, by this write or before it ([settings README](../settings/README.md#load-and-save)) | Fails once, then succeeds: a folder that refuses writes stops Restart as Administrator only once per unsaved choice |

A choice whose save fails while saving stays enabled, such as with the file open in another program,
is kept. `SharedSettings` tries again 3 times, 10 s apart, after each failed save of a choice or
flush, and then ends its timer. Later the next choice, a `Flush` or the end of the program saves it:
`ExitSave` gives the shutdown one more save as release work (`qi-settings-exit`, [workers
README](../workers/README.md#release-work)). One that does not end in time is left behind, and the
file stays as it was.

### Launcher calls

`LaunchCalls` makes each `Launcher::Open` and `ShowInFolder` on a thread of its own, `qi-launch`
(`Workers::DedicatedAbandonable`): an Explorer or a server that does not answer holds the call,
which cannot be canceled. A `Dedicated` thread, `qi-open-<what>`, prepares the
folder, keeps the `Delivery` and waits for the answer as in [Elevated restart](#elevated-restart), so an
Explorer that does not answer takes no thread of the I/O pool.

`LogService`, `AboutService`, `FileService` and `SymbolService` share one `LaunchCalls`, with at most
one `qi-launch` alive: a call while one is, also after its operation was canceled, fails with
`ERROR_BUSY`. Each command stays disabled until its own answer, so there are at most four waiting
threads. A failure is logged at WARN, unless the operation was canceled.

### Symbols

`SymbolService` holds Options > Symbols' choice: the server and the cache folder. `CheckSymbolChoice`
refuses what the dialog refuses ([enrich README](../enrich/README.md#symbol-server)); `SymbolChoiceOf`
reads `symbols.server` and `symbols.cache`, and a value edited into the file that the dialog would
refuse reads as its default: no server, and `Symbols` in the settings folder. `Apply` configures the
downloader the engine uses and saves the keys; a default cache is saved as no key.

`Test` reads the PDB key of `ntdll.dll` as this process loaded it, asks the downloader with the
dialog's choice, not the one in force, and looks up `NtClose` in the PDB folder it returns. Its
worker waits for each answer; a cancel or the shutdown cancels the download and ends the wait at once,
while a lookup already in DbgHelp runs to its end. A failure is logged at WARN without the server,
then given the server's host for the dialog. Without a downloader and engine (the GUI tests' App)
it fails with `ERROR_NOT_SUPPORTED`. A cache folder another account owns or can write fails Test,
Clear Cache and Open with the reason ([native](../native/README.md#private-folders)); a missing one
that a run as administrator does not create fails Test and Open with `kErrorCacheNotCreated`. A cache
other than the default one fails also when another account can rename a folder above it.

Save Diagnostics adds `Symbol server: set` or `none` and the cache folder to `windows.txt`, and its
copy of `qinternals.conf` reads `symbols.server=<set>` ([log README](../log/README.md)): the bundle
never holds the server's URL.

### Elevated restart

`Restart` creates a `native::RestartEvent`, starts this executable through `Launcher::RunElevated`
with the run's arguments and `--restart-event <name>`, and waits on its I/O worker for the event,
the end of the new process or `kRestartBound` (10 s). Every failure, a declined prompt included, is
logged at WARN, unless the operation was canceled or the program is shutting down.

The administrator prompt holds `RunElevated` until it is answered and cannot be canceled, so the
call runs on a thread of its own, `qi-elevate` (`Workers::DedicatedAbandonable`). The worker keeps
the `Delivery` and waits for the answer in an `AbandonableCall`, which both threads hold by
`shared_ptr` and which holds the `Launcher` the same way. Both of the worker's waits, for the answer
and for the new window, read the stop token every 50 ms.

When the window closes while the prompt is open, the worker ends within the join bound, the shutdown
leaves `qi-elevate` behind after 500 ms ([workers
README](../workers/README.md#abandonable-threads)), and the exit code is 0. The handle of a process
started after that closes with the `AbandonableCall`. A stop requested before the thread makes the
call opens no prompt.

| Error | Meaning |
|---|---|
| `ERROR_CANCELLED` | The administrator prompt was declined, or the operation was canceled or the program is shutting down |
| `ERROR_PROCESS_ABORTED` | The new instance ended before its window |
| `ERROR_TIMEOUT` | No window within the bound; the new instance can still show one |

Both instances run until the new window shows, with two effects:

- With the debug log file on, the old instance holds it, so the new one logs to
  `qinternals-<pid>.log` for its whole run.
- A choice made in the old window after the flush is saved, but the new instance, when it has read
  the file by then, does not show it and writes over it at its next save.

A new instance under another account (over-the-shoulder elevation) reads that account's settings
file unless the program is portable (assumed).

## Busy coverage

Every `Workers` submission site in `src` and `apps`, outside the test directories and the `Workers`
implementation (`src/workers`, but for its client `DispatchWatchdog`), is in the busy coverage table
of `BusyCoverageTest` (`src/controllers/test`), marked busy or continuous. The test scans the
sources: a `Submit`, `Every`, `Dedicated*` or `Terminable` call is a site named by the first wide
string literal in its arguments (the task name), prefixed with the program under `apps/<program>`. A
services site that delivers a result states its kind in the `Delivery` it builds (`Busy::kBusy` or
`Busy::kContinuous`), and `Delivery` throws `std::logic_error` when the controller's guard differs
from it; `save settings` and `elevate` deliver none and state none. The test fails on a site missing
from the table, a call with no literal name, a table row with other than one site, a row whose kind
differs from the one its site states, a site that states both kinds, and a busy row whose site
states none: a component's own timer or thread holds no busy guard.

| Site | Busy | Call |
|---|---|---|
| `refresh now` | Busy | `ProcessService::RefreshNow` |
| `arrange rows` | Busy | `ProcessService::Arrange` with a busy guard: a filter, order, row, highlight or heatmap choice |
| `arrange new pair` | Continuous | `ProcessService::Arrange` without one: a new snapshot pair |
| `system history` | Continuous | `ProcessService::ReadSystemHistory` |
| `process history` | Continuous | `ProcessService::ReadProcessHistory` |
| `capture start`, `capture stop` | Busy | `CaptureService::Start`; `CaptureService::Stop` with a busy guard: the user's stop |
| `capture end` | Continuous | `CaptureService::Stop` without one: a capture that ended by itself |
| `capture export` | Busy | `CaptureService::Export` |
| `capture load` | Busy | `CaptureService::Load` |
| `loaded capture release` | Continuous | `CaptureService::Clear` of a loaded capture |
| `capture updates` | Continuous | `CaptureService`'s 100 ms timer while a capture runs |
| `capture-names` | Continuous | `CaptureService`'s terminable `qi-capture-names` thread |
| `capture-reads` | Continuous | `CaptureService`'s terminable `qi-capture-reads` thread: the command lines of other processes |
| `capture command lines` | Continuous | `capture::Capture`: the task that asks for them |
| `handle search` | Busy | `HandleService::Search` with a busy guard: Search, Refresh |
| `handle refresh` | Continuous | `HandleService::Search` without one: Auto-refresh, the lower pane |
| `handle sort` | Busy | `HandleService::Sort` with a busy guard: a header click, Show NT Paths |
| `handle resort` | Continuous | `HandleService::Sort` without one: after an Auto-refresh |
| `handle discard` | Continuous | `HandleService::Discard`: a replaced result, dropped off the controller thread |
| `handle auto-refresh` | Continuous | `HandleService::RunEvery`: the Auto-refresh interval |
| `names` | Continuous | `HandleService`'s terminable `qi-names` thread |
| `token-sid` | Continuous | `HandleService`'s `qi-token-sid` thread: token account lookups |
| `module snapshot` | Busy | `ModuleService::Search` with a busy guard: Search, Refresh, `qi modules`, with Verify until every file is checked |
| `module refresh` | Continuous | `ModuleService::Search` without one: Auto-refresh, the lower pane |
| `module sort` | Busy | `ModuleService::Sort`: a header click, Show NT Paths |
| `module discard` | Continuous | `ModuleService::Discard`: a replaced result |
| `module auto-refresh` | Continuous | `ModuleService::RunEvery`: the Auto-refresh interval |
| `dotnet check` | Continuous | `DotNetService::Detect`: processes on screen |
| `verify signature` | Busy | `FileFactsService::Verify`: Verify Signature on a row |
| `file facts updates` | Continuous | A `FileFactsFeed`'s timer, while a request is open |
| `ambient refresh` | Continuous | `AmbientRefresh`'s `Every` |
| `sid` | Continuous | `AmbientRefresh`'s `qi-sid` thread |
| `symbol lookup` | Continuous | `enrich::SymbolEngine::Find`: one request, then the next |
| `symbol download` | Continuous | `enrich::SymbolDownloader::Fetch`: one transfer, then the next |
| `symbol test` | Busy | `SymbolService::Test` |
| `clear symbol cache` | Busy | `SymbolService::ClearCache` |
| `open-symbol-cache` | Busy | `SymbolService::OpenCache` |
| `verify-{}` | Continuous | `enrich::Enricher`'s `qi-verify-<n>` threads: one file's signature and version at a time |
| `file facts` | Continuous | `enrich::Enricher`: the answers of one check |
| `qi log` | Continuous | `qi.exe`'s log writer thread |
| `qi startup` | Continuous | `qi --version`: `startup::Start` and the About facts |
| `qi handles startup` | Continuous | `qi handles`: `startup::Start`, the probes and `MakeHandleService` |
| `qi modules startup` | Continuous | `qi modules`: `startup::Start`, the probes and `MakeModuleService` |
| `qi process-reads`, `qinternals process-reads` | Continuous | The program's terminable `qi-process-reads` thread: reads of other processes' memory |
| `qinternals log` | Continuous | `qinternals.exe`'s log writer thread |
| `qinternals startup` | Continuous | `qinternals.exe`'s start-up before any window ([startup README](../startup/README.md#start)) |
| `icon cache` | Continuous | `MainWindow::RequestIcons`: the UI icons for a new DPI |
| `image icon` | Continuous | `ui::ImageIconCache`: one program's icon, for a row on screen |
| `recent lines` | Busy | `LogService::ReadRecentLines` |
| `debug log file` | Busy | `LogService::SetDebugLogFile` |
| `open-log-folder` | Busy | `LogService::OpenLogFolder` |
| `save diagnostics` | Busy | `LogService::SaveDiagnostics` |
| `about` | Busy | `AboutService::ReadAbout` |
| `open-link` | Busy | `AboutService::OpenProjectPage` |
| `open-file-location` | Busy | `FileService::OpenFileLocation` |
| `launch` | Continuous | The `qi-launch` threads of `LaunchCalls`: Open Log Folder, the project page, Open File Location and the symbol cache, held by an Explorer or a server that does not answer |
| `app mode` | Continuous | `SettingsService::ReadAppMode` |
| `save settings` | Continuous | The shared settings' one save at a time |
| `retry settings save` | Continuous | The shared settings' tries after a save that failed |
| `flush settings` | Busy | `SettingsService::Flush` |
| `restart elevated` | Busy | `RestartService::Restart` |
| `elevate` | Continuous | The `qi-elevate` thread of `RestartService::Restart`, held by the administrator prompt |
| `qinternals restart event` | Continuous | An instance started by a restart sets its event |
| `watchdog` | Continuous | `workers::DispatchWatchdog`'s `qi-watchdog` thread (`-d debug` or finer) |
| `endpoint snapshot` | Busy | `NetworkService::Take`: Refresh Now, `qi network` |
| `endpoint watch start` | Continuous | `NetworkService::Watch`: the first snapshot |
| `endpoint watch` | Continuous | `NetworkService::Watch`: the interval |
| `arrange endpoints` | Busy | `NetworkService::Arrange` with a busy guard: a filter or switch change |
| `arrange endpoint snapshot` | Continuous | `NetworkService::Arrange` without one: a new snapshot |
| `address names` | Continuous | `NetworkService::Resolve`: the addresses of the rows shown |
| `dns-{}` | Continuous | `enrich::AddressNames`' `qi-dns-<n>` threads: one lookup at a time |
| `qi capture startup` | Continuous | `qi capture`: `startup::Start` and `MakeCaptureService`; for a recording also the stale session cleanup, `SeDebugPrivilege` and the probes |
| `qi network startup` | Continuous | `qi network`: `startup::Start`, the probes and `MakeNetworkService` |
| `{} start` | Continuous | `CountersService::Count`: a session's start, `network counters start` or `disk counters start`, as the next three |
| `{} join` | Continuous | `CountersService::Count`: a subscriber joining a running session |
| `{} update` | Continuous | `CountersService::Count`: the interval |
| `{} stop` | Continuous | `CountersService::Stop`: the last one's posted stop |
| `etw-{}` | Continuous | `etw::Consumer`'s `qi-etw-<kind>` thread: `qi-etw-network` and `qi-etw-disk`; `qi-etw-rundown`, inside a module snapshot's task; `qi-etw-manifest` and `qi-etw-kernel`, started by `capture::CaptureSessions` |
| `capture-merge`, `capture-flush` | Continuous | `capture::Capture::Start`: the capture's two threads |
| `capture release` | Continuous | `capture::Capture`: frees the store that a start or a clear replaced |

## Testing

| Test | Covers |
|---|---|
| `CaptureFileTest` | The file made at the start failing at its first write, in the middle and at the rename: the rows in a new file at the same path, for both formats; both failing, with one error that names both; a full disk, a used-up quota and an error of the rows not tried again; a loaded capture's CSV file the disk has no room for neither begun nor tried again, a recording's written |
| `BusyGuardTest` | A guard raises its counts and lowers them once, also after a move |
| `DeliveryTest` | Exactly one completion, after the guard is released; a closed Dispatcher still releases the guard; a guard of the wrong kind throws |
| `ShellServicesTest` | The shell services on `Workers` with a real `Log`, a `ManualDispatcher` and a fake launcher, also with no settings folder, and with one the run may not use |
| `SymbolServiceTest` | Each refused choice, a hand-edited value read as its default, the keys `Apply` saves, the bundle's bytes without the URL (after the save is in the file) and without an empty withheld line, Test without an engine, a stopped Test keeping the PDB held until its lookup ends, Open creating the cache owner-only and Clear Cache emptying the layout |
| `ShellLaunchTest` | Open File Location and Restart through the same harness: their answers; a shutdown while the administrator prompt is open, or while a file location, the log folder, the project page or the symbol cache is opening without an answer, stays within the join bound; meanwhile the only I/O thread is free and a second open is refused, whichever service has it |
| `SharedSettingsTest`, `SharedSettingsShutdownTest`, `SharedSettingsThrowTest` | The flush table above, with the queued save running before the flush and after it; a choice made at the shutdown or after a save that threw is written |
| `HeldSettingsTest` | With the settings file open in another handle: a choice kept and written by the next one, by a flush, by a try of the timer or at the exit; one WARN and one report for all failures; the tries end; an exit with the file still held leaves it whole |
| `ExitSaveTest` | A save at the exit that does not end is left behind within the shutdown's bound, with the file whole, and ends after its store is destroyed |
| `AbandonableCallTest` | The answer, also after the waiting task gave up (its process is closed); no call after a stop; what the call holds released before the answer |
| `HandleServiceTest` | On `Workers` with this system's sources and a `ManualDispatcher`: this process's named event found by pattern, type and process, a regular expression over both forms, batches before one completion, the busy count back to 0, a refused pattern and a cancel |
| `HandleFilterTest` | The process prefix, type, pattern and unnamed rules |
| `FoundBytesTest` | The memory limit of the rows found |
| `ModuleServiceTest` | On `Workers` with this system's sources: this process's `ntdll.dll` from the loader list, one completion, the busy count back to 0, a refused pattern, a search that arrives sorted, one with a check and its progress, a loaded DLL renamed behind its path, the timer; the two `ntdll.dll` files of a 32-bit child |
| `ModuleSearchTest` | Over fake sources: the headers of a file on a share are read, and files checked, only for a query that asks; what is missing of System's mapped files, and nothing for a query that leaves them out |
| `CaptureServiceTest`, `CaptureStartTest`, `CaptureRowsTest`, `CaptureLoadTest` | On `Workers` over capture's fake sessions and a `ManualDispatcher`, one completion each and the busy count back to 0: the updates from a start to its stop's result and none after, a stop that fails, a capture that ends by itself, a shutdown while running; the file made at the start, whose folder keeps its name until the export and which goes when no export writes it; the free space asked for by the CSV file of a loaded capture only; a start with a file that cannot be written or replaced, unelevated, whose merge fails or canceled during the snapshot, the costly option's reason; a clear, an export beside a clear, a canceled export without a file; a loaded capture's state, its CSV and its second save, a failed and a canceled load, a clear and a start after one, the facts in a recording's file |
| `FileFactsServiceTest` | A feed's answers in few deliveries, dropped requests and an ended feed, which answers last, a mapped file on a share by itself and asked for, a loader path there never, a held check with a cancel and the shutdown |
| `ProcessFileTest` | On this system: a program that renamed its running file after a snapshot read its path is checked by the file it runs |
| `MappedNamesTest` | When the path of a row names another file than the mapped one; no path that can lead to a server or a pipe is opened; on shares, server, share and path decide |
| `VerdictTextTest` | The words load; a signer is named only beside a verdict that trusts it |
| `TimeTextTest` | A time in a fixed zone east and west of UTC, a time before 1970 shown, blank for 0 |
| `ModuleChecksTest`, `ModuleChecksThreadTest`, `CheckedPathTest` | A file checked through the next row when the first process is gone, and by its NT path alone; a row whose base maps another file, its name read with the file locked; a gone row; each other row checked by itself on FAT; the lock tried once more; an unidentified main image; a device name or a last dot in a stated path read as named, a driver's path through `GLOBAL??`; one check per file, names that differ in case, rows without a file, the unverified filter, the progress, a file on a share in a search nobody asked for, a loader path on a share never opened, a shutdown while a check is held and as one ends, a missing thread; the NT path before the loader path, and the target of each kind of file |
| `ModuleFilterTest` | The pattern over both path forms, the kind and relocation filters, when failed processes show; one filter over many rows |
| `SortModulesTest`, `IndexByBaseTest`, `ShownPathTest`, `ShellPathTest` | Each column's order; the rows at one process and base; the path shown by loader list; which path forms the shell is given |
| `DotNetServiceTest` | A result per process, delivered once; a cancel between two processes |
| `TokenAccountsTest` | A shutdown while an account lookup blocks ends inside the join bound with no WARN, and the waiting search gets no name |
| `ProcessServiceTest` | On `Workers` with this system's sources and a `ManualDispatcher`: coalesced publications, the busy count back to 0 on every outcome, and ERROR_CANCELLED for a refresh canceled while queued |
| `EndpointTableReportTest` | The watch logging a table's failure at WARN and its recovery at INFO, once each; a one-shot snapshot's failure at DEBUG only, leaving the watch's state alone |
| `NetworkArrangeTest` | Over built snapshots: no marks without a previous snapshot; new, changed and closed rows; one of two sockets under one key closing, with distinct and with equal creation times; the filter on closed rows too; an active close, carried by the snapshotter, kept under a PID and a process filter; the protocol and Listening switches; a failed table showing no closed rows |
| `NetworkServiceTest` | On `Workers` with this system's sources and a `ManualDispatcher`: this process's loopback listener with its owner, busy, with the busy count back to 0; the watch until stopped, and a snapshot read across a stop reaching no later watch (a gated `EndpointSource`); `Arrange`; a loopback address answered without a lookup |
| `EventRatesTest` | Planted time stamps and arrivals: a steady stream in batches 1.1 to 2.1 s late at one rate in every update, each byte in one interval, slice edges included, an event later than the wait in no rate, an update that closes no slice, slices out of order, the first interval from the session's start |
| `NetworkCountersTest` | Over Kernel-Network payloads built and decoded as the consumer decodes them, 100,000 events: sums per key, packets without the zero-size events, one connection's counts under its ESTABLISHED and TIME_WAIT rows, a UDP socket on any address, an IPv4-mapped row, the rates by event time, unknown before the first interval, the key limit; the sums and rates per PID, TCP and UDP, no rate for a process that began after the rate's first byte, the PID limit; 127.0.0.1, 127.255.255.254, `::1` and `::ffff:127.0.0.1` counted by key and not per PID, 10.0.0.1 and an IPv6 address of another host per PID |
| `DiskCountersTest`, `DiskCountingTest` | Over planted events: the sums and rates per PID, read and write; one start over 50 hides and shows of the Processes tab; unelevated, no start; an event that does not decode counted as lost while the others count, and unavailable with one WARN while none decodes; the WARN and each task name the disk counters; a PID used again starts at 0; a clock set back keeps a running process's rate |
| `NetworkOrderTest`, `NetworkTextTest`, `NetworkViewSettingTest` | The arrangement's sort either way with equal rows in key order and a counter column from the request's counts; the shared endpoint text and each counter status's cell; the `network.` keys read back, the defaults written as no key, an unknown column and a bad sort left out |
| `NetworkCountingTest` | On `Workers` with a fake source: unelevated, no start; a failed start unavailable with one WARN and tried again after a stop; events in the table; a consumer that ends stops the session; the last `Stop` after its task and step 4 stop it; a second `Count` keeps it; a start of an earlier show delivers nothing to the next; a start that hangs leaves the stop to go by name within the bound; two subscribers on one session, a hide of one keeping it; a hand-over before the drain keeping it and its counts; a `Stop` after the Dispatcher closed leaving the stop to step 4; each task names the network counters |
| `NetworkCountersAdminTest` (`admin`, `qi_services_admin_test`) | This system's session: the bytes of known loopback transfers, TCP and UDP over IPv4 and IPv6, equal each way per connection, and none in this process's traffic; one session, started once, across a hand-over; no session of this process after the last `Stop`'s task, the shutdown, a failed consumer, and no `qi-etw-network` thread; a shutdown during the start, in a child process with a 500 ms join bound: the survivor WARN, one stop by name with its WARN, and no session after (a session the child left is stopped by name and fails the test) |
| `DiskCountersAdminTest` (`admin`, `qi_services_admin_test`) | This system's Kernel-Disk session: an unbuffered 16 MiB read of a temporary file counts its bytes for this process, with at most 1 MiB of the process's own reads beside them and no WARN; the network session beside it, each ending on its own; a shutdown during the start, in a child process, stopping the session by its name; no session of this process and no `qi-etw-disk` thread after the last `Stop`'s task, the shutdown and a failed consumer |
| `ViewSettingsCorpusTest` | The seeds of the `view_settings` fuzz target through its harness; column sets past the limit left out |
| `ProcessesViewSettingTest` | The Processes tab's choices read back from the settings file; an unreadable value gives its default; the default layout writes no key and reads back with Memory %, Network and Disk, each saved by name; a layout saved without Disk stays without it |

The `view_settings` fuzz target (`fuzz/view_settings`) reads the Processes and Network tabs' choices
from any settings file that parses. It checks the limits on columns, widths and column sets, and that
the choices written to a file and read back are the same.
