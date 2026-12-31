# log

The application log of both programs: `Log` implements `qi::LogSink` (`qi/common/log_sink.h`) and
holds the recent-lines ring for Show Log, the WARN marker count, stderr in `qi.exe` and the debug
log file. The library also holds the command-line parser and the diagnostics zip writer. It is a
core library over `native` and `common` and starts no thread.

## Levels

`Write` delivers a line on the calling thread to each output whose level admits it:

| Output | Default | Under `-d <level>` |
|---|---|---|
| Recent-lines ring (500 lines, 2,000 characters each) | INFO | The level |
| stderr (`qi.exe` only) | WARN | The level |
| Debug log file, through the writer's queue | DEBUG | TRACE under `-d trace`, else DEBUG |

A caller must format a message only when `Enabled` is true for its level (some output takes it).
Until `AttachFile` or `DiscardPending` runs, the writer keeps the lines at the file level, up to
1,048,576 characters; the attach writes them first.

Each line is `<ISO 8601 local time with offset> <LEVEL> [<thread>] <component> - <message>`, with
the thread's id when it has no name. Its hidden characters, controls and line breaks among them, are
U+FFFD (`MarkHidden`, `common` `visible_text.h`), so a message cannot forge a second line or send an
escape sequence to a console.

`WarningCount` counts the WARN and ERROR lines an output takes, since `ResetWarnings` (Show Log),
for the status-bar marker. Under `-d error` with no debug log file attached, no output takes WARN
and only ERROR lines count. The one listener runs on the thread that logged, after each such line,
outside the lock, and must not log at WARN or ERROR.

## Writer thread

Only `RunWriter` writes the debug log file. Each program must run it on
`Workers::DedicatedUntilRelease(L"log", ...)`, the thread `qi-log`. A logging thread never touches
the file or waits on the writer, so the UI thread does no file I/O. The queue holds 1,048,576
characters; a line past that is dropped and counted in `LostLines`. `mutex_` is held for no I/O, so
a writer stuck in `WriteFile` blocks no other thread. A crash loses the lines still queued.

| Event | Writer behavior |
|---|---|
| File reaches 10 MiB | Close, rename to `<name>.1` replacing it, reopen |
| Move fails (another program holds the file without delete sharing) | Reopen and keep appending; one WARN until a move succeeds; the next try is 10 MiB later or at the next attach |
| Reopen refused for sharing (another process took the name) | Reopen as `<program>-<pid>.log`, one WARN |
| Write or reopen fails | File detached, ERROR logged; the ring and stderr go on |
| The writer throws | File detached, queue dropped, ERROR logged |

Each program must register `Close` as its first `Phase::kRelease` step, so that it runs last. The
writer then writes what is queued and closes the file; one still running after 500 ms ends the
process with exit code 70 ([workers README](../workers/README.md#after-step-5)). Lines logged after
`Close` reach the ring and stderr only. The WARN that names a writer still running, and the survivor
stacks of a join expiry whose writer is stuck, are therefore not in the file: `qinternals.exe`,
whose log does not write to stderr, loses them with the process.

Call `WaitWritten`, which waits with a bound until the queue is written, before `WriteDiagnostics`
reads the file. Never call it on the UI thread.

## Debug log file

`AttachFile(settings_folder, program)` runs on a worker with the settings folder held
(`SettingsLocation::Hold`). It creates `logs` there and opens `<program>.log` in it. One attach runs
at a time; a concurrent one fails with `ERROR_BUSY`.

A `logs` folder QInternals made admits only the account that ran it: another account running the
same portable copy cannot write a debug log file or open the folder (not verified).

- `logs` is owner-only: a protected DACL with one entry for the token user, inherited by the files
  in it, set on the held handle and read back. A junction or symbolic link named `logs`, or a file,
  is refused and left unchanged. So is a folder whose owner is not this user, SYSTEM or the
  Administrators group (`ERROR_INVALID_OWNER`, or `ERROR_ACCESS_DENIED` when this user cannot read
  the owner). The owner of a log file already in the folder is not checked.
- `logs` stays held until the file detaches. The deletes, the open and the roll take the held folder
  and a name ([native](../native/docs/files.md)), so they work in it also when a path
  to it leads elsewhere by then.
- Setting the DACL changes the folder alone. A file already in it keeps its own list.
- A log file that is a symbolic link or has a second hard link is refused.
- The open shares read and delete access but not write, so a second process gets
  `ERROR_SHARING_VIOLATION` and takes `<program>-<pid>.log`. No two processes write or roll one
  file.
- Before the open, each `<name>-<pid>.log` and `<name>-<pid>.log.1` older than 7 days whose process
  has ended is deleted. A process this one cannot open counts as running.

## Command line

`ParseCommandLine` serves both programs: `-d error|warn|info|debug|trace` (ASCII case ignored) and
`-l`. `qi.exe` also takes `--version`, the `handles`, `modules`, `network` or `capture` command; the
arguments after the command are its options (`HandlesArguments`, `ModulesArguments`,
`NetworkArguments`, `CaptureArguments`), with `-d` and `-l` still taken, and for `handles` and
`modules` one pattern ([Command line](../../docs/command-line.md#usage)). `qinternals.exe` takes
`--restart-event <name>`, which an [elevated
restart](../services/docs/shell-services.md#elevated-restart) passes to the new instance and the
usage line leaves out. A repeated option takes its last value. Anything else, or an option without
its value, is refused: the program prints the refusal and its usage line to stderr and exits 2.
These refusals have a problem of their own:

| `UsageProblem` | Command line |
|---|---|
| `kMissingValue` | A command's option without its value |
| `kBadSeconds` | `capture --seconds` without a whole number from 1 to 4,294,967,295 |
| `kNotOutput` | `capture -o` with a name that ends in neither `.csv` nor `.qic`, in any case |
| `kNotQic` | `capture --load` with a name that does not end in `.qic` |
| `kNotCsv` | `capture --load` with an `-o` name that does not end in `.csv` |
| `kNotWithLoad` | `capture --load` with `--seconds`, `--costly` or `--no-stacks`, in any order |

## Diagnostics bundle

Check the zip before attaching it to a public issue. In installed mode the settings folder's path,
in `windows.txt` and `log.txt`, normally contains the Windows user name. The log goes into the zip
as written, with nothing removed from its lines.

The zip has the settings folder's permissions, not the owner-only ones of `logs`: in portable mode,
every account that can read the executable's folder can read the copy of the log in it. QInternals
never deletes a bundle, and sends it nowhere: delete it after use.

`WriteDiagnostics` writes `qinternals-diagnostics-<yyyyMMdd-HHmmss>-<pid>.zip` to the settings
folder, which the caller holds. With the process ID, two programs that save in the same second write two
files. It holds `logs` itself while it reads the log file, since the writer
releases its hold when the file detaches. A file that is a link is refused. The zip holds these
entries only, stored without compression:

| Entry | Content |
|---|---|
| `log.txt` | The debug log file's last 16 MiB, or the recent lines when no file is attached |
| `qinternals.conf` | The settings file; left out when missing. A line that has one of `DiagnosticsInput::withheld_keys` (`symbols.server`, from `settings::kWithheldFromDiagnostics`) anywhere, in any letter case, reads `<key>=<set>`, or is left out without a value. Any other line with `://`, and a file with a NUL, reads `<withheld>` |
| `windows.txt` | The [About facts](../startup/README.md#about-facts) |
| `probes.txt` | `native::FormatProbeReport` |
| `capture-statistics.txt` | `CaptureStatistics::Text`: counts, never captured event data; `no capture` in this version |

A part that cannot be read becomes an entry holding the error.

## Testing

`test/written_log.h` runs the writer on `Workers` as the programs do (`WrittenLog`) and holds
`FakeLogFiles`, the seam that fails, stalls or parks a write.

| Test | Guards |
|---|---|
| `LogTest` | Ring, levels, hidden characters and the WARN count; stderr in a child process |
| `LogFileTest` | Attach, roll, detach and pruning, with no handle leaked; the folder's hold is tested with fake files, so that no open file refuses the rename instead |
| `WriterTest` | A stuck writer blocks no logging thread, and ends the shutdown with exit code 70 within 6 s, also after a join expiry; in child processes |
| `LineFormatTest`, `CommandLineTest` | Line layout, level names and every refusal; replays the `cmdline` fuzz seeds |
| `DiagnosticsTest` | The zip and its entries, read back by the test's own reader; a link is not read |

The `cmdline` fuzz target (`fuzz/cmdline`) feeds NUL-separated UTF-16 arguments to the parser for
both programs.
