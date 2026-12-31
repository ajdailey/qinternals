# CSV export and capture files

The files [`capture`](../README.md) writes and reads.

## CSV export

`CsvExporter::Write` writes a `StoreView`, taken when the export starts, on a worker: the capture
goes on, and the view keeps the chunks it reads while the ring releases them. The file is UTF-8
without a byte order mark, with CRLF lines and each field through `AppendCsvField`
([common](../../common/include/qi/common/csv.h)). `csv_exporter.h` lists the columns; their words
are fixed data, as `event_text.h`'s are.

- Every row's local time uses the one UTC offset the header states, so a change to or from daylight
  saving time during a capture does not repeat or skip an hour.
- NT paths and key names go through `CsvFormat::path_text`, `paths::PathMap::ToDisplay` in the
  programs. It is called once in a segment of the store for a path of the Path column, and again after
  the cache of paths was full, but for each row for a path in Detail. So after a drive letter
  changes during an export, a row can have the old letter in Path and the new one in Detail.
- `CsvRows` builds the text of a frame, a path and a process once for a segment, and a row from
  them.
- The rows go to a `native::ReplacingFile` in the target's folder, which replaces the target last. A
  target that cannot be replaced stays, and the file takes a free name beside it (`CsvFile::path`,
  [native](../../native/docs/files.md)). When another program holds the finished file for
  5 s, or no name beside the target can be had, it keeps its temporary name (`CsvFile::held`).
  `Write` takes the file from its caller, or makes it at a path for this user, administrators and SYSTEM alone
  (`native::Readers::kUserAndAdministrators`). A stop request, looked at every 1,024 rows,
  before each MiB and before each try of a move, or a failed write leaves the target as it was and
  deletes the new file.
- For a loaded capture, `Write` keeps space free on the volume (`CsvSpaceLimits`, `csv_space.h`): 1 GiB,
  or 5% of a volume under 20 GiB. A file of up to 256 MiB is limited by the disk alone. A recording is
  written without these limits: its rows are in memory alone, and a refusal would lose them. The size has no limit of its own, since a full store with stacks can give a CSV
  file of many GiB. Both refusals are `ERROR_FILE_TOO_LARGE` with the sizes:
  - before the first byte, when half the estimated size does not fit. `EstimatedCsvBytes` builds the
    lines of at most 1,024 rows spread over the view, or 64 MiB of lines;
  - before each part, from the space free then (`native::ReplacingFile::Space`).

## Capture files

`QicWriter::Write` saves a `StoreView` as a `.qic` file, `QicReader::Load` reads one into a new
`StoreView` ([qic-format.md](qic-format.md)). `CsvExporter` and a view work on a loaded
capture as on a recorded one, and its CSV has the same bytes.

- The writer runs on a worker over a view taken when the save starts, as an export does, and puts the
  file in place in the same way (`QicFile::path`, `held`). It walks the rows once. A segment's tables
  hold what the rows of the view name, not what released rows named.
- The writer asks `PathNameSource` for the PC's path names at the start, and again for a device path
  that no drive covers, other than a network path (`\Device\Mup`, `\Device\LanmanRedirector`).
- The reader treats a file as hostile: it checks each offset, length, count, number and enumeration
  before use, allocates nothing by an unchecked length, and gives rows that name only what their
  segment has. It opens the file with `Sharing::kRead`.
- `HashIndex` mixes a random number of the process into each hash, so a file cannot choose keys that
  share a slot and make an export of it slow.
- `CaptureFacts::ended` tells a capture that ended by itself from one that was stopped, as
  `CaptureView::ended` does for a recording.
- Both look at their stop before each section, 1 MiB of content at most.
