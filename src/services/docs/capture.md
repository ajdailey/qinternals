# CaptureService

`MakeCaptureService` builds the one `CaptureService` of a program over
[`capture::Capture`](../../capture/README.md#capture): this system's sessions, a store of
`capture::DefaultStoreLimits` and the path map. It reads the drive letters, which blocks, so a
program calls it from a worker. It asks `Workers` for two terminable threads:
`qi-capture-names`, which the start names the open files on, and `qi-capture-reads`, which reads the
command lines of processes. Each start adds the capture's own threads
([capture README](../../capture/README.md)).

| Method | Pool | Busy | Delivers |
|---|---|---|---|
| `Start` | I/O | Busy | `CaptureUpdate` once events are recorded; before it and until the stop's result, the state every 100 ms, coalesced |
| `Stop` | I/O | Busy for a user's stop (`capture stop`), continuous for a capture that ended by itself (`capture end`) | The final state |
| `Current`, `Clear` | The caller's thread | - | The state; `Clear` also drops the rows recorded so far |
| `Export` | I/O | Busy | The rows written and the file's path (`ExportedFile`); before it, the progress at most every 100 ms |
| `Load` | I/O | Busy | The loaded capture's state |

The caller runs one of `Start`, `Stop` and `Load` at a time, starts and loads only when stopped, and
exports only while neither runs: a start empties the store. `CaptureController` keeps this order.

## Start

- A process without administrator rights gets `kErrorElevationRequired`, before the file is looked
  at. A failure of one session stops the other.
- `CaptureStart::file` is where the capture is to be exported. The start fails before any session
  when the path is a folder (`kErrorDirectoryNotSupported`), when the file there is read-only
  (`kErrorFileReadOnly`) or open in another program, whatever it shares (`kErrorSharingViolation`
  after about 280 ms of tries, `native::ReplacingFile::CheckTarget`), or when no temporary file can be
  created in its folder. A program that opens the file later makes the export take another name.
- The start keeps that temporary file, empty, with its folder held, and the export to the same path
  writes it: the folder cannot be renamed meanwhile, and nothing done to the path changes where the
  capture goes while that file can be written. A start or load that fails, the next one, and the
  shutdown (release work, `qi-capture-file`) delete a file that no export took.
- A merge that fails before the start's end fails the start with the merge's error; the capture is
  then stopped.
- `Ticket::Cancel` reaches the reads of the open files and keys between two names. A cancel that
  comes after both loses: the completion then has a running capture, which the controller stops.
- The first rows come about 2 s after the start's end, when the names of the open keys are settled,
  and at most 6 s after it when no newer event comes.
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
| `ended` | The capture ended by itself, for `reason`; stays true after its stop and in a loaded capture |
| `complete` | False when the stop reached its 10 s bound or was cut by the shutdown: the last events are missing, for `reason` |
| `file_refused` | The last start failed at `CaptureStart::file`, or the last load at `CaptureLoad::output`, with that error |
| `reason` | The first cause: a stop that is cut short does not replace why the capture ended |

A `Stop` that fails (out of memory) and leaves the capture running ends no update.

## Export

`Export` writes the store view taken when it is called, as a [capture
file](../../capture/docs/qic-format.md) when the name ends in `.qic`, in any case, and as
[CSV](../../capture/README.md#csv-export) otherwise. So a running capture, a clear and a stop leave
its rows as they were. When the target cannot be replaced, the file is kept beside it as
`<name> (2).csv` or the next free name, and `ExportedFile::path` has that name. When another program holds
the finished file for 5 s, or no name up to `<name> (999).csv` can be had, it stays under its temporary
name, `<file>.<8 digits>.tmp`, with `ExportedFile::held` set.

This user, the Administrators group and SYSTEM can open the file, whatever its folder allows, since it
holds the activity of all users. A file that replaces one whose list admits only some of them, but
lets this user read, takes over that list. A volume without access lists (FAT, exFAT, some shares)
restricts nobody.

When a write to the start's file or its rename fails, but for a cancel, a full disk or a used-up quota, `Export` logs a
WARN and writes the rows once more, from the first, to a new file at the same path with the same
access list. The handles of the start's file can be dead by then: a server's connection was lost, or a
USB drive was taken out and put back. The progress begins again. When the new file fails too, the
export fails with `ERROR_WRITE_FAULT` and names both errors, unless the second is a cancel, a full
disk or a used-up quota, which is then the error. An error of the rows is not tried again.

A canceled or failed export leaves the target as it was and deletes the temporary file. A process
that Windows ends first leaves that file; so does another program that keeps it open, which is logged
([native](../../native/README.md#files-and-folders)).

A capture file also gets the program's version, the Windows version, the architecture, the zone
offset of the capture's start and, of the path map's names, those its paths use.

## Load

`Load` reads a capture file with `capture::QicReader` and shows it in place of the last capture. It
needs no administrator rights and starts no session, probe or snapshot. `CaptureLoad::output`, the
file to export to, is checked first, as a start checks `CaptureStart::file`.

- `Current`, `Clear` and `Export` are then the loaded capture's. `status` is `kStopped`; the counts,
  losses, `elapsed`, `ended`, `complete` and `reason` are those of the recording. A CSV file of it has the
  drive letters and the zone of the PC that captured.
- The recorded rows are freed once the file is loaded. A failed or canceled load keeps them, or the
  capture loaded before. A failure is one WARN with the section and the offset.
- The next `Start` that succeeds frees the loaded capture. After one that fails, `Current` shows it
  again.
- `Clear` leaves the loaded capture without rows and frees them on the I/O pool
  (`loaded capture release`).

`ProbeReport{}` is enough as `CaptureContext::report` for a program that only loads.

## Shutdown

`Workers`' shutdown stops a running capture ([capture README](../../capture/README.md#capture)) and
cancels a start, an export and a load through their stop tokens; no completion runs then. The tasks hold the
capture, so it lives until they are joined.
