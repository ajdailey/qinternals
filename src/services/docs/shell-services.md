# Shell services

The log, About, settings, file, restart and symbol services of [`services`](../README.md).

`MakeShellServices` builds the six shell services over a `ShellContext` (Workers, Dispatcher, Log,
`Launcher` ([ui](../../ui/README.md#launchers)), the settings location and store, the symbol
downloader and engine, the program name, the probe report, the run's arguments).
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
| `SettingsService::SaveProcessesView` | I/O | Continuous | Nothing: saves the `processes.` keys ([settings README](../../settings/README.md)) |
| `SettingsService::WatchSaves` | The saving thread | Continuous | The first of several failed saves, a failure that turns out to last for the run, and the save that ends them, coalesced; at once a load that left saving disabled |
| `SettingsService::Flush` | I/O | Busy | Whether the choices are in the file ([Settings flush](#settings-flush)) |
| `RestartService::Restart` | I/O | Busy | Success once the elevated instance's window shows ([Elevated restart](#elevated-restart)) |
| `SymbolService::Test` | I/O | Busy | The name of `NtClose` in this system's `ntdll.dll`, from its PDB found in the cache or downloaded ([Symbols](#symbols)) |
| `SymbolService::ClearCache` | I/O | Busy | The files deleted (`enrich::ClearSymbolCache`) |
| `SymbolService::OpenCache` | [`Dedicated`](#launcher-calls) | Busy | The cache folder, created owner-only when missing, opened through the `Launcher` |

## Settings flush

`Flush` waits for a save in progress, then writes the newest settings when a choice is not in the
file yet. Its result does not depend on whether a queued save or the flush meets a failure first.

| State | `Flush` |
|---|---|
| Every choice saved, or none made since the load; no settings folder | Writes nothing, succeeds |
| A choice not saved, saving enabled | Writes, and completes with the write's result; a failure leaves the choice for the next flush to write |
| A choice not saved, saving disabled, by this write or before it ([settings README](../../settings/README.md#load-and-save)) | Fails once, then succeeds: a folder that refuses writes stops Restart as Administrator only once per unsaved choice |

A choice whose save fails while saving stays enabled, such as with the file open in another program,
is kept. `SharedSettings` tries again 3 times, 10 s apart, after each failed save of a choice or
flush, and then ends its timer. Later the next choice, a `Flush` or the end of the program saves it:
`ExitSave` gives the shutdown one more save as release work (`qi-settings-exit`, [workers
README](../../workers/README.md#release-work)). One that does not end in time is left behind, and
the file stays as it was.

## Launcher calls

`LaunchCalls` makes each `Launcher::Open` and `ShowInFolder` on a thread of its own, `qi-launch`
(`Workers::DedicatedAbandonable`): an Explorer or a server that does not answer holds the call,
which cannot be canceled. A `Dedicated` thread, `qi-open-<what>`, prepares the
folder, keeps the `Delivery` and waits for the answer as in [Elevated restart](#elevated-restart),
so an Explorer that does not answer takes no thread of the I/O pool.

`LogService`, `AboutService`, `FileService` and `SymbolService` share one `LaunchCalls`, with at most
one `qi-launch` alive: a call while one is, also after its operation was canceled, fails with
`ERROR_BUSY`. Each command stays disabled until its own answer, so there are at most four waiting
threads. A failure is logged at WARN, unless the operation was canceled.

## Symbols

`SymbolService` holds Options > Symbols' choice: the server and the cache folder. `CheckSymbolChoice`
refuses what the dialog refuses ([enrich README](../../enrich/README.md#symbol-server));
`SymbolChoiceOf` reads `symbols.server` and `symbols.cache`, and a value edited into the file that
the dialog would refuse reads as its default: no server, and `Symbols` in the settings folder.
`Apply` configures the downloader the engine uses and saves the keys; a default cache is saved as no
key.

`Test` reads the PDB key of `ntdll.dll` as this process loaded it, asks the downloader with the
dialog's choice, not the one in force, and looks up `NtClose` in the PDB folder it returns. Its
worker waits for each answer; a cancel or the shutdown cancels the download and ends the wait at once,
while a lookup already in DbgHelp runs to its end. A failure is logged at WARN without the server,
then given the server's host for the dialog. Without a downloader and engine (the GUI tests' App)
it fails with `ERROR_NOT_SUPPORTED`. A cache folder another account owns or can write fails Test,
Clear Cache and Open with the reason ([native](../../native/docs/private-folders.md)); a missing one
that a run as administrator does not create fails Test and Open with `kErrorCacheNotCreated`. A cache
other than the default one fails also when another account can rename a folder above it.

Save Diagnostics adds `Symbol server: set` or `none` and the cache folder to `windows.txt`, and its
copy of `qinternals.conf` reads `symbols.server=<set>` ([log README](../../log/README.md)): the
bundle never holds the server's URL.

## Elevated restart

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
README](../../workers/README.md#abandonable-threads)), and the exit code is 0. The handle of a
process started after that closes with the `AbandonableCall`. A stop requested before the thread
makes the call opens no prompt.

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
