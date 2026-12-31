# cli

The console presentation of `qi.exe`: each command's view over its controller. A core library over
`controllers`, `log` (the parsed arguments) and `native` (the string table).

## qi handles

`HandlesCommand` runs `qi handles` over a `controllers::HandlesController` on the dispatcher thread:
it applies the arguments, starts one search, and prints each row as its batch arrives, as text or as
CSV after a header line. A `-p` value of decimal digits is a PID; anything else is a prefix of the
process name. The words come from `qi.exe`'s string table (`cli_resource_ids.h`, `LoadHandleTexts`):
the row layout, the CSV header, the failure lines and one text per `names::NameReason` and
`query::RegexProblem`.

| Outcome | Exit code | Output |
|---|---|---|
| The search ends | 0 | The rows |
| A refused regular expression | 2 | The problem and its character on stderr; no search |
| The search fails, a write to stdout fails (the search is then canceled), or Ctrl+C | 1 | The failure on stderr, except after Ctrl+C and a failed write |

`qi.exe` runs `Finish` on the dispatcher thread once the dispatcher stops, after the search or when
a console event's shutdown closed it in step 1: the controller stops on its own thread, never on
the console handler's.

## qi modules

`ModulesCommand` runs `qi modules` over a `controllers::ModulesController` the same way: it applies
the arguments (`-p` as for `qi handles`), runs one search, and prints every row once the search
completes, then each process whose regions could not be read on stderr. The exit codes are those of
`qi handles`. The path is `FoundModule::path` ([services
README](../services/README.md#moduleservice)), and a text row has no load count. Its words are in
the same string table (`LoadModuleTexts`): the row layout, the CSV header, the kinds, architectures,
relocations, loader lists, loader reasons, load reasons and verdicts. What the rows leave out of
System's mapped files (`SystemViewsLine`) follows the failures on stderr and changes no exit code.

`-s` and `-u` give the query a `services::ModuleCheck`, `-c` its cache-only mode. Each row then ends
with the facts of its file (`WithModuleFacts`, `WithModuleFactsCsv`): verdict, signer, company,
description and file version. A row without a file says so, and a version that could not be read
prints as none. A `|` separates the fields in text, so one in the row or in a fact is `kHiddenMark`.
The words of a verdict are `services::VerdictText`'s, which the GUI uses too. The problem
of an untrusted signature shows Windows' code, or `chain` and the chain's error bits where they are the
reason (`Signature::chain_errors`). Without `-s` or `-u` the output has no trace of the facts.

A row whose path names another file than the mapped one has the mapped file after the path in text
(`services::ModulePathText`), and in the last column of `-s` CSV, where the path stays alone.

## qi network

`NetworkCommand` runs `qi network` over a `controllers::NetworkController` that never shows, so it
never watches and starts no counters session: it sets the filter from `-p` (as for `qi handles`), takes one snapshot (Refresh Now)
and, unless `-n`, looks up the remote address of every row (`LookupScope::kAllRows`). The rows print
once the lookup has answered (`NetworkState::resolving` false), at most `enrich::kNameWaitBound`
(5 s) after it starts. Then each table that could not be read goes to stderr, once.

| Outcome | Exit code | Output |
|---|---|---|
| Every table read | 0 | The rows |
| A table could not be read | 1 | The rows, then the table and its error on stderr |
| The snapshot or its arrangement fails, a write to stdout fails, or Ctrl+C | 1 | The failure on stderr, except after Ctrl+C and a failed write; no rows after Ctrl+C |

A text row (`FormatNetworkRow`) shows each end as `address:port`, an IPv6 address in brackets, the
remote one with its host name in parentheses after it, and names the ports from the snapshot's
`port_names` unless `-n`; a UDP row's remote end is `*:*`. The CSV row (`NetworkCsvRow`) has the
addresses as numbers, the ports in columns of their own, in decimal, the creation time in UTC and the
remote host name last.
The endpoint, process and creation-time text is `services` `network_text.h`, which the Network tab
shares; `network_output.h` holds only the line and CSV forms. Its words are in the string table
(`LoadNetworkTexts`): the row layout, the CSV header, the failure lines, the process words, the
protocols and the TCP states.

## qi capture

`CaptureCommand` runs `qi capture` over a `controllers::CaptureController`: it starts the capture,
stops it after `--seconds` of recording or at Ctrl+C, and then exports it to the `-o` file. It
prints to stderr only: a line once recording has started, a progress line every 10 s, and at the end
the counts, what was discarded, the events lost with each reason that lost any, and the file. Its
words are in the string table (`LoadCaptureTexts`).

With `--load` it loads the capture file in place of recording: a line that it reads the file, then
the same lines from the counts on and the CSV file. In an elevated process a line before them says
that a load needs no administrator rights. `apps/qi/capture_run.cpp` then runs no probe,
enables no privilege and leaves ETW sessions alone.

| Event | Effect |
|---|---|
| Ctrl+C or Ctrl+Break before recording has started, or during a load | The start or the load is canceled; exit code 1 |
| The load fails | A line with the reason; exit code 1. For another format, another version, damage, size, memory, a missing or open file and denied access it says what to do (`CaptureLoadFailure`); the section and the offset are in the log. The `-o` file is checked first, and its problem is told as for a start |
| The first one while recording | The recording stops and the file is written |
| One during the write, the first | A line states that another one cancels the write |
| A second one; the console closes | `Workers::Shutdown`: the sessions end, no file is written. Exit code 1; at a console close Windows sets 0xC000013A. One that comes after the finished file has its name, but before the result is shown, still prints that nothing was written: the `-o` file has been replaced, or a file such as `mock (2).csv` or `mock.csv.<8 digits>.tmp` stays, which no line names |
| Logoff, system shutdown | Windows ends `qi.exe` without an event (Documented, `HandlerRoutine`: only services receive one). The sessions outlive it until the next `etw::CleanStale` |
| The existing `-o` file cannot be replaced | A line that names the file written beside it; exit code 0 |
| Another program holds the finished file for 5 s, or no name beside the `-o` file can be had | A line that names it by its temporary name, `<file>.<8 digits>.tmp`, and says that it is complete; exit code 0 |
| The start or the write fails | A line with the reason; exit code 1. For a missing folder, a file that is read-only or open, denied access, a full disk or one that allows no file this large, and a CSV file of a loaded capture that would leave too little space free (with the sizes) it says what is wrong with the `-o` file and what to do |
| The capture ends by itself, or its stop is incomplete | A line with the reason; the file is written; exit code 0 |
| The stop fails | A line with the error; the file is written; exit code 0 |

`qi.exe` takes the first Ctrl+C from the console handler (`CaptureRun::TakeEvent`,
`apps/qi/capture_run.h`) and posts it to the dispatcher; every other event starts the shutdown.

## Output text

The commands form exact text. `apps/qi/console_lines.h` writes it through `native::WriteStandardLine`
([native](../native/README.md#standard-streams)): a text row and every message with hidden characters
as marks, a CSV row exact unless stdout is a console. CSV fields go through `CsvField` (`common`
`csv.h`), which keeps a spreadsheet from reading one as a formula and quotes it where needed.

## Testing

| Test | Covers |
|---|---|
| `HandlesOutputTest` | Text and CSV rows, an escaped formula name, reasons in the name column, the refusal and failure lines |
| `ModulesOutputTest` | Text and CSV rows, the loader reasons in the load count and load reason columns, an unknown load reason, the load count of a module never unloaded, the facts and the words of each verdict, a `\|` in a field, a mapped file of another name, the failure lines, the line of each state of System's mapped files |
| `ModulesCommandTest` | The arguments reaching the query, the signature options among them, rows then process failures then System's missing files, the exit codes |
| `CaptureOutputTest`, `CaptureCommandTest` | Each line's numbers and singular form, the loss reasons, each file and load problem; over a fake service: `--seconds`, Ctrl+C before, during and after recording, a shutdown during the write, the capture's own end, a failed start, stop and write, the costly option's reason, a load with and without a file, failed, canceled and elevated, the exit codes |
| `CaptureProcessTest` (`admin`) | `qi.exe` as a process, elevated: `--seconds` writes this process's file, registry and UDP actions; one Ctrl+C writes the file, a second one and a closed console leave none; no session is left, and the next run stops those of a killed one |
| `NetworkOutputTest` | Text and CSV rows with the remote name beside its address and port names, numeric under `-n`, the local address without its name, IPv6 in brackets, a UDP row, an escaped field, the creation time, the process column for PID 0 and an exited owner, the failure lines |
| `NetworkCommandTest` | Over a fake service: the `-p` filter, no watch, rows printed once every name has its answer, `-n` with no lookup, an abandoned lookup printing the address, a failed snapshot, a failed arrangement, a table that could not be read, a stop before the snapshot; in a child process, Ctrl+C through the console handler stopping the controller on the dispatcher thread |
| `HandlesCommandTest` | The arguments reaching the query, the exit codes, a failed write canceling the search, and, in a child process, Ctrl+C through the console handler stopping the controller on the dispatcher thread |

Four ctest scripts run `qi.exe` itself:

- `cmake/QiCheckHandles.cmake` (`qi_handles`): its own handles as CSV, a refused pattern and an
  option without its value.
- `cmake/QiCheckModules.cmake` (`qi_modules`): its own modules as CSV, `ntdll.dll` among them from
  the loader list, the same with `-s -c`, where `ntdll.dll` is verified and `qi.exe` unsigned, and a
  refused pattern. `qi.exe` may read `image in memory differs` instead under
  `scripts\coverage.ps1`, which sets `QI_UNDER_COVERAGE` (the coverage tool writes breakpoints into
  its code), and in the `asan` build (the ASan runtime patches the statically linked CRT functions
  it intercepts).
- `cmake/QiCheckNetwork.cmake` (`qi_network`): `qi network -n -v -p <PID>` run by a PowerShell child
  lists that child's loopback listener after the header line, and `-p` without its value is
  refused.
- `cmake/QiCheckCapture.cmake` (`qi_capture`): the refused values of `-o`, `--seconds` and
  `--load`, `-o` without its value, and `--load` of a file that does not exist, without administrator
  rights.
