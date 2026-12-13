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

## Testing

| Test | Covers |
|---|---|
| `HandlesOutputTest` | Text and CSV rows, CSV quoting, reasons in the name column, the refusal and failure lines |
| `HandlesCommandTest` | The arguments reaching the query, the exit codes, a failed write canceling the search, and, in a child process, Ctrl+C through the console handler stopping the controller on the dispatcher thread |

`cmake/QiCheckHandles.cmake` (ctest `qi_handles`) runs `qi.exe` itself: its own handles as CSV, a
refused pattern and an option without its value.
