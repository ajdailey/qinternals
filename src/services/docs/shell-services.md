# Shell services

The log, About, settings, file, restart and symbol services of [`services`](../README.md).

`MakeShellServices` builds the six shell services over a `ShellContext`. They share one settings
value: each change saves on the I/O pool, one save at a time, also when the program closes before
the save ran, and a change during a save is saved by the running task. Without a settings folder,
saving is skipped, and attaching the debug log file, Open Log Folder and Save Diagnostics fail with
ERROR_PATH_NOT_FOUND. `WatchSaves` then delivers `ShellContext::unusable_folder` once, when a run as
administrator may not use that folder. A failure is logged at WARN, a failed attach of the debug log
file at ERROR. The services, like `ProcessService`, must outlive the join of `Workers::Shutdown`.

`AboutService::OpenProjectPage` opens `kProjectUrl` and no other URL. `LogService::OpenLogFolder`
and `SymbolService::OpenCache` create a missing folder owner-only before they open it. With a log
file attached, `SaveDiagnostics` first waits up to 2 s for the log writer to drain.

## Settings flush

`Flush` waits for a save in progress, then writes the newest settings when a choice is not in the
file yet.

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
which cannot be canceled. A `Dedicated` thread, `qi-open-<what>`, waits for the answer, so that such
an Explorer takes no thread of the I/O pool.

`LogService`, `AboutService`, `FileService` and `SymbolService` share one `LaunchCalls`, with at
most one `qi-launch` alive: a call while one is, also after its operation was canceled, fails with
`ERROR_BUSY`.

## Symbols

`SymbolService` holds Options > Symbols' choice: the server and the cache folder.
`CheckSymbolChoice` refuses what the dialog refuses ([enrich
README](../../enrich/README.md#symbol-server)); `SymbolChoiceOf` reads `symbols.server` and
`symbols.cache`, and a value edited into the file that the dialog would refuse reads as its default:
no server, and `Symbols` in the settings folder.

`Test` looks up `NtClose` in the PDB of this system's `ntdll.dll`, with the dialog's choice, not the
one in force. A cancel or the shutdown ends the wait at once; after a cancel a lookup under way runs
on, for 60 s at most. A failure is logged at WARN without the server; the dialog names the server's
host. A cache folder another account owns or can write fails Test, Clear Cache and Open with the
reason ([native](../../native/docs/private-folders.md)); a missing one that a run as administrator
does not create fails Test and Open with `kErrorCacheNotCreated`. A cache other than the default one
fails also when another account can rename a folder above it.

Save Diagnostics adds `Symbol server: set` or `none` and the cache folder to `windows.txt`, and its
copy of `qinternals.conf` reads `symbols.server=<set>` ([log README](../../log/README.md)): the
bundle never holds the server's URL.

## Elevated restart

`Restart` creates a `native::RestartEvent`, starts this executable through `Launcher::RunElevated`
with the run's arguments and `--restart-event <name>`, and waits on its I/O worker for the event,
the end of the new process or `kRestartBound` (10 s). The administrator prompt holds `RunElevated`
until it is answered and cannot be canceled, so the call runs on a thread of its own, `qi-elevate`
(`Workers::DedicatedAbandonable`), and the worker waits for the answer in an `AbandonableCall`,
which both threads hold by `shared_ptr`.

When the window closes while the prompt is open, the worker ends within the join bound, the shutdown
leaves `qi-elevate` behind after 500 ms ([workers
README](../../workers/README.md#abandonable-threads)), and the exit code is 0. A stop requested
before the thread makes the call opens no prompt.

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
