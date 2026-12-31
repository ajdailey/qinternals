# services

Asynchronous adapters between the controllers and the components: each method starts a component
call on the right `Workers` pool and delivers the result to the controller thread through the
`Dispatcher`. A core library. Its threads beside the pools are in the [workers
README](../workers/README.md#threads).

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
the guard before it runs the completion, so the completion reads the lowered counts.

A continuous operation (`Watch`) calls its `Updates` with the newest value until `StopWatching`: a
value not yet delivered is replaced by a newer one.

### Task names

Every task a service posts to the Dispatcher carries a name, which `Win32Dispatcher` times it under
([ui](../ui/docs/ui-task-limit.md)). The result of a submission site is `<site> result`, with the
site's name in the [busy coverage table](#busy-coverage), such as `handle search result`. Any other
name is the literal its service passes; a counters session's begin with the session, `network` or
`disk`.

## ProcessService

`MakeAmbientProcessService` builds the `ProcessService` over `history::AmbientRefresh`. It installs
the refresh's published listener, so one service serves one refresh. `Watch` delivers each published
pair, coalesced: one delivery queued at a time, carrying the newest pair.

Queued tasks use the service and the refresh, so both, with the `Workers` and the `Dispatcher`,
outlive `Workers::Shutdown`.

## HandleService

`MakeHandleService` builds the service over this system's sources: the handle table, process list
and name sources the probe report allows, the path map and the invariant upper-case table. Building
the last two blocks, so a program calls it from a worker. Names are queried on the terminable
`qi-names` thread, and token users' account names looked up on the abandonable `qi-token-sid`
thread. A search waits for an account name until its stop token is requested, then names the token
by its SID: a lookup blocked on an unreachable domain controller holds neither the search nor the
shutdown's join, and is left to end with the process ([workers
README](../workers/README.md#abandonable-threads)).

A caller must pass a replaced result to `Discard`, so that its rows are not freed on the controller
thread.

A search takes one handle snapshot, keeps the rows of the query's processes (PID, or a prefix of the
image name) and type, and names each, tokens last in background mode. A row's `name` is the path
map's display form of the NT name, which `nt_name` keeps. The pattern is a substring without case or
a `query::Regex`, matched against both forms. A row without a name, with or without a reason, shows
only with `HandleQuery::unnamed`, and the pattern does not filter it. A refused pattern fails with
`ERROR_INVALID_PARAMETER`; a canceled search with `ERROR_CANCELLED`, after any batch already posted.
One whose rows take more than 1 GiB (500,000 handles take some 300 MiB) ends with
`ERROR_NOT_ENOUGH_QUOTA` and a text that asks for a narrower search; the rows found until then stay.

## Verdict words

`VerdictText` gives a verdict's words and `SignerText` puts the signer's name after them where the
verdict trusts it ("verified: Mock Signer"), so a cut cell keeps the verdict; `LoadVerdictWords`
reads them from `apps/verdict_strings.rc`, which both programs include, so `qi modules -s` and the
GUI say the same. A missing revocation status is always part of the text.

## FileFactsService

Checks of files for the window's lists, over the program's
[`Enricher`](../enrich/README.md#enricher).

- `OpenFeed` gives a list its `FileFactsFeed`, whose lazy requests open no file on a share. Its
  answers arrive together, at most every 100 ms.
- `Verify` is busy and checks one file the user chose, also on a share. A cancel ends the wait, not
  a check that runs.

Every answer has facts: a file that could not be read, or a check without a thread, gives facts that
say so. `FileAnswer::lasting` is false for an answer another check can change: a failure, a file
that changed meanwhile, and a verdict a server can change (`enrich::CanKeep`). On a share it is
true. `SameFile` tells a list whether facts still hold for the file a later answer found; never for
a file on FAT or exFAT (`enrich::FileFacts::entry_place_ids`).

## Counters

`MakeNetworkCountersService` and `MakeDiskCountersService` build the two `CountersService`s, each
over one ETW session that runs while a list counts with it: the bytes per connection and process,
and the disk bytes per process. The sessions, their statuses, the rates and the disk figures are in
[Counters](docs/counters.md). `qinternals.exe` makes both after `MakeNetworkService`; `qi.exe` makes
none. Destroy each after the workers' join and before the `Workers` object, as `NetworkService`.

## DotNetService

`Detect` runs `snapshot::DotNetDetector::Detect` for each process passed, one after the other on one
I/O worker in background mode (`Priority::kLazy`), and delivers one result per process.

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
