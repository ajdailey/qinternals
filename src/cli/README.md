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
relocations, loader lists, loader reasons, load reasons and verdicts.

`-s` and `-u` give the query a `services::ModuleCheck`, `-c` its cache-only mode. Each row then ends
with the facts of its file (`WithModuleFacts`, `WithModuleFactsCsv`): verdict, signer, company,
description and file version. A row without a file says so, and a version that could not be read
prints as none. The words of a verdict are `services::VerdictText`'s, which the GUI uses too. The problem
of an untrusted signature shows Windows' code, or `chain` and the chain's error bits where they are the
reason (`Signature::chain_errors`). Without `-s` or `-u` the output has no trace of the facts.

A row whose path names another file than the mapped one has the mapped file after the path in text
(`services::ModulePathText`), and in the last column of `-s` CSV, where the path stays alone.

Both commands write CSV fields through `CsvField` (`csv.h`), which puts a `'` before a field that
starts with `=`, `+`, `-`, `@`, a tab or a carriage return, then quotes a field holding a comma,
quote or line break.

## Testing

| Test | Covers |
|---|---|
| `CsvTest` | Quoting and the formula escape |
| `HandlesOutputTest` | Text and CSV rows, an escaped formula name, reasons in the name column, the refusal and failure lines |
| `ModulesOutputTest` | Text and CSV rows, the loader reasons in the load count and load reason columns, an unknown load reason, the load count of a module never unloaded, the facts and the words of each verdict, a mapped file of another name, the failure lines |
| `ModulesCommandTest` | The arguments reaching the query, the signature options among them, rows then process failures, the exit codes |
| `HandlesCommandTest` | The arguments reaching the query, the exit codes, a failed write canceling the search, and, in a child process, Ctrl+C through the console handler stopping the controller on the dispatcher thread |

`cmake/QiCheckHandles.cmake` (ctest `qi_handles`) runs `qi.exe` itself: its own handles as CSV, a
refused pattern and an option without its value. `cmake/QiCheckModules.cmake` (ctest `qi_modules`):
its own modules as CSV, `ntdll.dll` among them from the loader list, the same with `-s -c`, where
`ntdll.dll` is verified and `qi.exe` unsigned, and a refused pattern. `qi.exe` may read `image in
memory differs` instead under `scripts\coverage.ps1`, which sets `QI_UNDER_COVERAGE` (the coverage
tool writes breakpoints into its code), and in the `asan` build (the ASan runtime patches the
statically linked CRT functions it intercepts).
