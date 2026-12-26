# CaptureService

`MakeCaptureService` builds the one `CaptureService` of a program over
[`capture::Capture`](../../capture/README.md#capture): this system's sessions, a store of
`capture::DefaultStoreLimits` and the path map. It reads the drive letters, which blocks, so a
program calls it from a worker. It asks `Workers` for the terminable `qi-capture-names` thread,
which the open-handle snapshot names files on; each start adds the capture's own threads
([capture README](../../capture/README.md)).

| Method | Pool | Busy | Delivers |
|---|---|---|---|
| `Start` | I/O | Busy | `CaptureUpdate` once events are recorded; before it and until the stop's result, the state every 100 ms, coalesced |
| `Stop` | I/O | Busy for a user's stop (`capture stop`), continuous for a capture that ended by itself (`capture end`) | The final state |
| `Current`, `Clear` | The caller's thread | - | The state; `Clear` also drops the rows recorded so far |
| `Export` | I/O | Busy | The rows written and the file's path (`ExportedFile`); before it, the progress at most every 100 ms |

The caller runs one of `Start` and `Stop` at a time, starts only when stopped, and exports only
while no start runs: a start empties the store. `CaptureController` keeps this order.

## Start

- A process without administrator rights gets `kErrorElevationRequired`, before the file is looked
  at. A failure of one session stops the other.
- `CaptureStart::file` is where the capture is to be exported. The start fails before any session
  when the path is a folder (`kErrorDirectoryNotSupported`), when the file there is read-only
  (`kErrorFileReadOnly`) or open in another program, whatever it shares (`kErrorSharingViolation`
  after 250 ms of tries, `native::CheckReplaceable`), or when no temporary file can be created in its
  folder. A program that opens the file later makes the export take another name.
- A merge that fails before the start's end fails the start with the merge's error; the capture is
  then stopped.
- `Ticket::Cancel` reaches the open-handle snapshot between two names. A cancel that comes after the
  snapshot loses: the completion then has a running capture, which the controller stops.
- A failed or canceled start delivers no update after its completion.

## State

`CaptureUpdate` is built from `Capture::view`, which the merge publishes every 100 ms.

| Field | Meaning |
|---|---|
| `status` | `kEnded`: the capture stopped recording by itself, for `reason`. It keeps its sessions until `Stop`, which stores the last events |
| `clearing` | A `Clear` of a running capture is still to take effect: `events` and an export have the old rows. Never set on a stopped capture |
| `events`, `discarded` | The rows stored since the start or the last clear, and the oldest of them released to make room |
| `losses` | Events with no row: `dropped` (QInternals' buffers full), `unreadable` (not decoded), `events_lost` and `buffers_lost` (reported by Windows) |
| `elapsed` | From the start's end to the stop's begin |
| `costly` | Whether volume query and device control rows are recorded; `kUnavailable` with `costly_reason` |
| `complete` | False when the stop reached its 10 s bound or was cut by the shutdown: the last events are missing, for `reason` |
| `file_refused` | The last start failed at `CaptureStart::file`, with that error |
| `reason` | The first cause: a stop that is cut short does not replace why the capture ended |

A `Stop` that fails (out of memory) and leaves the capture running ends no update.

## Export

An export writes the store view taken when it is called ([CSV
export](../../capture/README.md#csv-export)), so a running capture, a clear and a stop leave its
rows as they were. When the target cannot be replaced, the file is kept beside it as `<name>
(2).csv` or the next free name, and `ExportedFile::path` has that name. When another program holds
the finished file for 5 s, it stays under its temporary name, `<file>.<pid>.tmp`, with
`ExportedFile::held` set.

A canceled or failed export leaves the target as it was and deletes the temporary file. A process
that Windows ends first leaves that file; so does another program that keeps it open, which is logged
([native](../../native/README.md#files-and-folders)).

## Shutdown

`Workers`' shutdown stops a running capture ([capture README](../../capture/README.md#capture)) and
cancels a start and an export through their stop tokens; no completion runs then. The tasks hold the
capture, so it lives until they are joined.
