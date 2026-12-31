# startup

The start-up work both programs share, the About facts and the usage lines. A core library over
`log`, `settings`, `native` and `common`.

## Start

`Start(command_line, log, program, setting)` runs on a worker after the program has created its
`Log` and `Workers`:

1. `settings::SelectLocation`; without a location, defaults apply, one ERROR says why and the
   pending log lines are dropped. `Started::unusable_folder` names a folder that a run as
   administrator does not use, and `folder_error` why it could not be opened
   ([settings](../settings/README.md#settings-location)).
2. `SettingsStore::Load`.
3. `Log::AttachFile` when `-l` is given, or `log.file` is true under `LogFileSetting::kFollow`,
   creating the settings folder if missing; otherwise `Log::DiscardPending`. `qinternals.exe`
   passes `kFollow`; `qi.exe` passes `kIgnore`, so a `qi` run writes a log only under `-l`.
4. One INFO line: program, version, architecture, process id, settings folder and portable mode.

`Started` carries the location, the store (for later saves), the settings and the attached file.

Each program first applies the process's loader rules
([native](../native/docs/symbols.md#loader-rules)), parses the command line, calls
`enrich::OpenEarlySession` (`qi.exe` for `--version` only), then starts the log writer
(`Workers::DedicatedUntilRelease`, `qi-log`) and registers `Log::Close` first, so it runs last in
step 5.

Each command of `qi.exe` runs its start-up in one I/O-pool task:

| Command | Runs in the task | Then, on the main thread |
|---|---|---|
| `--version` | `Start`, `enrich::MakeProgramSymbolEngine`, `QueryAboutInfo` | Prints the lines through its `ConsoleDispatcher` |
| `handles` | `Start`, the enabling of `SeDebugPrivilege`, `native::RunProbes`, `services::MakeHandleService` | The search ([cli README](../cli/README.md)) |
| `modules`, `network` | As `handles`, with `services::MakeModuleService` or `MakeNetworkService` | As `handles` |

Each command except `capture --load` also runs `etw::CleanStale` after `Start`
([etw README](../etw/README.md#stale-sessions)).

`EnableDebugPrivilege` enables `SeDebugPrivilege` for the life of the scope it returns; a token that
does not hold it (every run that is not elevated) is logged at DEBUG, another failure at WARN.

`qinternals.exe` runs these in one I/O-pool task:

- the enabling of `SeDebugPrivilege`, `Start` and `etw::CleanStale`;
- the symbol downloader over Options > Symbols' choice, with the leftover partial downloads of its
  cache folder deleted, and `enrich::MakeProgramSymbolEngine` over it ([enrich
  README](../enrich/README.md));
- `native::RunProbes`;
- the GUI's probe and loads (`ui::ProbeUi`: the UI and window icons, the fonts and `oleacc.dll`);
- the reads of its user and elevation;
- `services::MakeHandleService` and `MakeModuleService` over a copy of the probe report, and
  `MakeNetworkService` over another;
- the construction of its `AmbientRefresh`.

It then opens its window on the UI thread through its `Win32Dispatcher` ([ui
README](../ui/README.md)). A failed start-up ends the message loop: the process exits with 1 and
writes the reason to stderr when its parent redirected one.

## About facts

`QueryAboutInfo` reads the facts About and `qi --version` show; each query that fails leaves its
field unknown:

| Fact | Source |
|---|---|
| Windows edition | `ProductName` without `Windows `; a client build 22000 or later reads 11 where `ProductName` still says 10 (`EditionName`) |
| Display version, revision | `DisplayVersion`, `UBR` under `HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion` |
| Build | `RtlGetVersion` |
| OS architecture | `IsWow64Process2`'s native machine |
| Process architecture | The build target; an x64 build on ARM64 shows `x64 on ARM64` |
| Elevation, `SeDebugPrivilege` | The process token: enabled, not enabled, or not held |
| Settings folder, portable mode | The chosen `SettingsLocation` |
| Symbol DLLs | `enrich::SymbolEngine::info`: the folder and file versions, or why symbols are unavailable |

`FormatAbout` lays the facts out with patterns from the string table (`about_resource_ids.h`,
`apps/about_strings.rc`):

```
QInternals 0.1.0
Version: 0.1.0
Windows: 11 Pro 26H2, build 26300.10075, x64
Process: x64, elevated, SeDebugPrivilege enabled
Settings: C:\Users\user\AppData\Local\QInternals (portable off)
Symbols: dbghelp.dll 10.0.1.2, msdia140.dll 14.1.2.3 in C:\QInternals
```

The Common Controls version is the GUI's own line.

## Usage lines

`UsageLines` returns the refusal of a `log::UsageError`, when there is one, then the usage line. The
ids are in `usage_resource_ids.h`; `qi.rc` and `qinternals.rc` each define the strings.

## Testing

`StartupTest` covers the start, `AboutTest` the facts, `UsageTest` the usage lines and
`cmake/QiCheckVersion.cmake` (ctest `qi_version`) the output of `qi --version`.

`EntryPointTest` fails when the loader rules are not the first statement of an entry point, when an
image does not limit its static imports to System32, and when the early symbol session opens before
the command line is parsed or after a thread starts.
