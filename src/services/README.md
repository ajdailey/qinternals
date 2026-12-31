# services

Asynchronous adapters between the controllers and the components: each method starts a component
call on the right `Workers` pool and delivers the result to the controller thread through the
`Dispatcher`. A core library. Besides the pools, its work uses these threads of `Workers`; a capture
starts its own ([capture README](../capture/README.md)):

| Threads | For |
|---|---|
| `qi-elevate` | [Elevated restart](docs/shell-services.md#elevated-restart) |
| `qi-launch`, `qi-open-<what>` | [Launcher calls](docs/shell-services.md#launcher-calls) |
| `qi-names`, `qi-token-sid` | [HandleService](#handleservice) |
| `qi-capture-names`, `qi-capture-reads` | [CaptureService](docs/capture.md) |
| `qi-settings-exit`, `qi-capture-file` | The shutdown's [release work](../workers/README.md#release-work) |
| `qi-verify-<n>` | A check of a file, by the program's `Enricher`, which the services are given |
| `qi-dns-<n>` | The `AddressNames` of [NetworkService](docs/network-service.md) |
| `qi-etw-network`, `qi-etw-disk` | The consumers of the [counters services](docs/counters.md)' sessions |

## Dependencies

`services` links the components (`capture`, `etw`, `snapshot`, `history`, `names`, `paths`, `query`,
`enrich`, `log`, `settings`, `startup`) and `native` `PRIVATE`, and the model libraries
(`snapshot_model`, `history_model`, `names_model`, `query_model`, `enrich_model`) `PUBLIC`, with
`common` and `workers`. A controller can therefore use the values a component produces but cannot
name a component call: a component header does not compile in `controllers` (planted case
`controller-component-include`). Public headers hold no `std::future` or its relatives (Semgrep
`controller-api-no-futures`).

## Topics

| Document | Contents |
|---|---|
| [ModuleService](docs/module-service.md) | A module search: filters, the check of each file, the mapped file behind a path |
| [NetworkService](docs/network-service.md) | The endpoint watch, arrangement, name lookups and the shared endpoint text |
| [Counters](docs/counters.md) | The network and disk counter sessions, their statuses and rates |
| [CaptureService](docs/capture.md) | A capture's start, state, export and load |
| [Shell services](docs/shell-services.md) | Log, About, settings, launcher calls, Options > Symbols and Restart as Administrator |

## Public interface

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
| `network_choices.h`, `network_text.h` | `NetworkChoices`, where a network list saves Resolve Addresses, its columns and its sort, and `NetworkViewChoice`; the endpoint text `qi network` and the Network tab share ([NetworkService](docs/network-service.md)) |
| `time_text.h` | `LocalTimeText`: a time in the current zone, the Processes tab's Start Time and the Network tab's Created |
| `counters.h`, `counters_service.h` | `CounterStatus`, `CounterUpdateOf<Table>`; `CountersService<Table>`, `CounterSubscriber`, `CountersContext` ([Counters](docs/counters.md)) |
| `network_counters.h`, `network_counters_service.h` | `CounterUpdate`, `NetworkCounterTable`, `EndpointCounts`, `CounterKey`, `CounterKeyOf`; `NetworkCountersService`, `MakeNetworkCountersService` |
| `disk_counters_service.h` | `DiskCounterUpdate`, `DiskCountersService`, `MakeDiskCountersService` |
| `log_service.h`, `about_service.h`, `settings_service.h`, `file_service.h` | `LogService`, `AboutService`, `SettingsService`, `FileService`: the shell's services |
| `restart_service.h` | `RestartService`: File > Restart as Administrator |
| `shell_services.h` | `ShellContext`, `ShellServices`, `MakeShellServices`; component types are only forward-declared |
| `launcher.h` | `Launcher`: opens a folder or URL in the shell, shows a file in its folder, or starts a program elevated; implemented by the ui library, so no core library imports `shell32` |

## Operations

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
take a continuous guard, which raises the controller's background count. The posted task releases
the guard before it runs the completion, so the completion reads the lowered counts. When the
Dispatcher drops the posted task, the guard is released where the task is destroyed, on a worker or
the closing thread, so the counts are atomics.

A continuous operation (`Watch`) calls its `Updates` with the newest value until `StopWatching`: a
value not yet delivered is replaced by a newer one.

### Task names

Every task a service posts to the Dispatcher carries a name, which `Win32Dispatcher` times it under
([ui](../ui/docs/ui-task-limit.md)):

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

`SortHandles` compares text without case (`native::CompareIgnoringCase`), numbers by value and the
name in the form `HandleOrder::nt_paths` picks, in a stable sort: equal rows keep the order found.

## Verdict words

`VerdictText` gives a verdict's words and `SignerText` puts the signer's name after them where the
verdict trusts it ("verified: Mock Signer"), so a cut cell keeps the verdict; `LoadVerdictWords`
reads them from `apps/verdict_strings.rc`, which both programs include, so `qi modules -s` and the
GUI say the same. A missing revocation status is always part of the text.

## FileFactsService

Checks of files for the window's lists, over the program's
[`Enricher`](../enrich/README.md#enricher).

| Method | Busy | Behavior |
|---|---|---|
| `OpenFeed` | Continuous, with no guard | A `FileFactsFeed` per list. `Request` asks for the wanted facts of one file at lazy priority, so a file on a share is not opened, or for no fact, for its identity; `Drop` forgets it. The answers arrive together, at most every 100 ms (`kFactsInterval`), by a timer that runs only while a request is open. A request that fails at once is delivered in a task of its own |
| `Verify` | Busy | The signature and version of one file, at normal priority, also on a share. An I/O worker waits for the answer, as a search with a check does. A cancel ends the wait, not a check that runs |

Every answer has facts: a file that could not be read, or a check without a thread, gives facts that
say so. `FileAnswer::lasting` is false for an answer another check can change: a failure, a file
that changed meanwhile, and a verdict a server can change (`enrich::CanKeep`). On a share it is
true. `SameFile` tells a list whether facts read from one identity hold for the identity a later
answer gives; never for a file on FAT or exFAT (`enrich::FileFacts::entry_place_ids`).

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
lists and, for a file not read before or changed since, a read of its headers and exports.

## Busy coverage

Every `Workers` submission site in `src` and `apps`, outside the test directories and the `Workers`
implementation (`src/workers`, but for its client `DispatchWatchdog`), must be in the table of
`BusyCoverageTest` (`src/controllers/test/busy_coverage_test.cpp`), marked busy (an operation the
user starts) or continuous. When you add a site:

- Give the call (`Submit`, `Every`, `Dedicated*` or `Terminable`) its task name as the first wide
  string literal in its arguments. The test scans the sources for it and prefixes it with the
  program under `apps/<program>`.
- State the kind in the `Delivery` a services site builds (`Busy::kBusy` or `Busy::kContinuous`).
  `Delivery` throws `std::logic_error` when the controller's guard differs from it. A site that
  delivers no result states none.
- Add the row. A component's own timer or thread holds no busy guard, so its row is continuous.

## Testing

Most tests run the services on `Workers` with a `ManualDispatcher`, over this system's sources or
fakes, and open no window. `NetworkCountersAdminTest` and `DiskCountersAdminTest` (`admin`,
`qi_services_admin_test`) start this system's ETW sessions, and a session left running fails them.

The `view_settings` fuzz target (`fuzz/view_settings`) reads the Processes and Network tabs' choices
from any settings file that parses. It checks the limits on columns, widths and column sets, and
that the choices written to a file and read back are the same.
