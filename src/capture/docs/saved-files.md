# CSV export and capture files

The files [`capture`](../README.md) writes and reads.

## CSV export

`CsvExporter::Write` writes a `StoreView`, taken when the export starts, on a worker, while the
capture goes on. `csv_exporter.h` lists the columns; their words are fixed data, as `event_text.h`'s
are.

- Every row's local time uses the one UTC offset the header states, so a change to or from daylight
  saving time during a capture does not repeat or skip an hour.
- NT paths and key names go through `CsvFormat::path_text`, `paths::PathMap::ToDisplay` in the
  programs.
- The rows go to a `native::ReplacingFile` in the target's folder, which replaces the target last.
  `Write` takes the file from its caller, or makes it at a path for this user, administrators and
  SYSTEM alone (`native::Readers::kUserAndAdministrators`).
- A target that cannot be replaced stays, and the file takes a free name beside it
  (`CsvFile::path`), or keeps its temporary name (`CsvFile::held`)
  ([native](../../native/docs/files.md)). A stop request or a failed write leaves the target as it
  was and deletes the new file.
- For a loaded capture, `Write` keeps space free on the volume (`CsvSpaceLimits`, `csv_space.h`): 1
  GiB, or 5% of a volume under 20 GiB. A file of up to 256 MiB is limited by the disk alone. `Write`
  fails with `ERROR_FILE_TOO_LARGE` before the first byte when half the estimated size does not fit,
  and before each part from the space free then. A recording is written without these limits: its
  rows are in memory alone, and a refusal would lose them.

## Capture files

`QicWriter::Write` saves a `StoreView` as a `.qic` file, `QicReader::Load` reads one into a new
`StoreView` ([qic-format.md](qic-format.md)). `CsvExporter` and a view work on a loaded
capture as on a recorded one, and its CSV has the same bytes.

- The writer runs on a worker over a view taken when the save starts and puts the file in place as
  an export does. A segment's tables hold what the rows of the view name, not what released rows
  named.
- The writer asks `PathNameSource` for the PC's path names at the start, and again for a device path
  that no drive covers.
- The reader treats a file as hostile: it checks each offset, length, count, number and enumeration
  before use, allocates nothing by an unchecked length, and gives rows that name only what their
  segment has. It opens the file with `Sharing::kRead`.
- `HashIndex` mixes a random number of the process into each hash, so a file cannot choose keys that
  share a slot and make an export of it slow.
- `CaptureFacts::ended` tells a capture that ended by itself from one that was stopped, as
  `CaptureView::ended` does for a recording.
- Both look at their stop before each section, 1 MiB of content at most.
