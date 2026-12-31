# Busy coverage

The busy coverage table of [`services`](../README.md), and how the test finds the sites.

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
| `qinternals startup` | Continuous | `qinternals.exe`'s start-up before any window ([startup README](../../startup/README.md#start)) |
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
