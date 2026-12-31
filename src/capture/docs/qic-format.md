# Capture file format (.qic)

A `.qic` file holds the rows of one `StoreView` with their strings, processes, modules and stacks.
`QicWriter` writes it, `QicReader` reads it into a new `StoreView`. A capture saved and loaded gives
the same CSV, byte for byte, as an export of the view it was saved from, on any PC. The constants
are in `src/qic_format.h`.

`QicReader` reads the format version it was built for and refuses every other one.

## Conventions

- Integers are little-endian. A record is written field by field at the offsets below, never as the
  memory of a structure.
- Text is a `u16` count of UTF-16 code units, then the units, as Windows gave them: an unpaired
  surrogate is kept.
- The file is a run of sections without a gap, then the index, then the trailer. Each byte is in one
  of them.
- `ordinal` is a row's place in its segment's table, from 0. String ordinals start at 1; 0 is "no
  text".
- A field with "any" is shown or kept and selects nothing. Any other value outside its limit is
  refused.

## File

| Part | Size | Content |
|---|---|---|
| Sections | Index entry | Header, counts, the segments, names |
| Index | 64 bytes an entry | One entry a section, in file order |
| Trailer | 56 bytes | Where the index is |

The order of the sections is fixed:

1. one header (kind 1), then one counts (2);
2. for each segment, numbered from 0: chunks (3), frames (4), modules (5), processes (6), strings
   (7), each kind in one or more parts. A segment starts with a chunk;
3. one names (8).

A segment is one `EventSegment` of the store. A row names only what is in the tables of its own
segment.

## Header

Stored as it is, never compressed, at offset 0.

| Offset | Type | Field | Limit |
|---|---|---|---|
| 0 | 8 bytes | Magic: `QICAP`, 0D, 0A, 1A | Exact |
| 8 | `u32` | Format version | 1 |
| 12 | `u32` | Header size | 96 |
| 16 | 3 `u32` | QInternals version that wrote the file: major, minor, patch | Any |
| 28 | 3 `u32` | Windows version of the capture: major, minor, build | Any |
| 40 | `u32` | Architecture of that Windows: 0 other, 1 x64, 2 ARM64 | At most 2 |
| 44 | `i32` | Local time of the capture's start, minutes east of UTC | -1440 to 1440 |
| 48 | `i64` | Counts of the performance counter a second | 1 to 100,000,000,000 |
| 56 | `i64` | Counter at the start | 0 to 2^62 |
| 64 | `u64` | System time at that counter, FILETIME | At most 2,300,000,000,000,000,000 (year 8889) |
| 72 | `u32` | Stacks recorded | 0 or 1 |
| 76 | `u32` | Volume queries and device control: 0 off, 1 recorded, 2 not available | At most 2 |
| 80 | 4 `u32` | Session buffer size in KiB, minimum and maximum buffers, flush timer in seconds | Any |

## Counts

| Type | Field | Limit |
|---|---|---|
| `u64` | Number of the first row since the capture's start | At most 2^62 |
| `u64` | Rows in the file | The sum of the chunks' rows |
| `u64` | Events discarded before the first row | At most the first row's number |
| 7 `u64` | Losses: dropped, gaps, decode failed, oversized, decoder threw, events lost, buffers lost (`LossCounts`) | At most 2^60 |
| `u64` | Recording time in milliseconds | At most 10^13 |
| `u32` | The last stop stored every event delivered | 0 or 1 |
| `u32` | The capture ended by itself; 0 when it was stopped | 0 or 1 |
| Text | Why the capture ended by itself or is incomplete | 4,096 units |
| Text | Why volume queries and device control are not available | 4,096 units |

The writer cuts a longer reason. The reader gives both as saved: the output that shows one marks its
hidden characters. A file without rows has the number that the next row would have had.

## Tables

| Kind | Record | Fields | Limit |
|---|---|---|---|
| Frames | 12 bytes | `u64` address, `u32` module | Module ordinal, or FFFFFFFF for none; 1,048,576 a segment |
| Modules | 20 bytes | `u64` base, `u64` size, `u32` path | String ordinal; 262,144 a segment |
| Processes | 24 bytes | `u64` creation time, `u32` PID, `u32` parent PID, `u32` image, `u32` command line | String ordinals; 65,536 a segment |
| Strings | Text | 1 to 65,535 units | 2,048 blocks of 131,072 units a segment |

In file order, each string takes one unit before its text and does not cross from one block into the
next; one that does not fit starts a new block.

## Chunks

The rows, 68 bytes each, then the `u32` frame ordinals of their stacks, row after row, innermost
frame first. The count in the index entry is that of the rows, at least 1. Rows are in the order they
were stored: a row's time can be before that of the row above it, with or without `kLate`.

| Offset | Type | Field | Limit |
|---|---|---|---|
| 0 | `i64` | Time, counter | 0 to 2^62, within 10^10 seconds of the start, and by the header's clock not before 1601-01-02 UTC, so that no local time is before 1601 |
| 8 | `i64` | Duration, counts; -1 for none | -1 to 10^10 seconds |
| 16 | 2 `u64` | `value`, `value2` ([merge.md](merge.md)) | Any |
| 32 | `u32` | Process | Process ordinal; 0 for a gap marker |
| 36 | `u32` | Thread ID | Any |
| 40 | `u32` | Path | String ordinal or 0 |
| 44 | `u32` | Detail | String ordinal or 0 |
| 48 | 4 `u32` | `status`, `size`, `info`, `info2` | Any |
| 64 | `u16` | Frames | At most 256; their sum is the number of frame ordinals |
| 66 | `u8` | `EventKind` | Below 57 |
| 67 | `u8` | `event_flag` bits | Any |

A gap marker (kind 0) has the number of dropped events in `value`, and no process, path, detail,
duration or frames.

Another value of a kind or a flag, and a new kind, need a new format version.

| Kind | Operation | `EventKind` |
|---|---|---|
| 0 | Gap marker | `kDropped` |
| 1 | CreateFile | `kFileCreate` |
| 2 | Cleanup | `kFileCleanup` |
| 3 | CloseFile | `kFileClose` |
| 4 | ReadFile | `kFileRead` |
| 5 | WriteFile | `kFileWrite` |
| 6 | SetInformationFile | `kFileSetInformation` |
| 7 | DeleteFile | `kFileDelete` |
| 8 | RenameFile | `kFileRename` |
| 9 | CreateLink | `kFileSetLink` |
| 10 | QueryDirectory | `kFileDirectory` |
| 11 | NotifyChangeDirectory | `kFileDirectoryNotify` |
| 12 | FlushBuffersFile | `kFileFlush` |
| 13 | QueryInformationFile | `kFileQueryInformation` |
| 14 | FileSystemControl | `kFileControl` |
| 15 | SetSecurityFile | `kFileSetSecurity` |
| 16 | QuerySecurityFile | `kFileQuerySecurity` |
| 17 | QueryEaFile | `kFileQueryEa` |
| 18 | SetEaFile | `kFileSetEa` |
| 19 | MapFile | `kFileMap` |
| 20 | UnmapFile | `kFileUnmap` |
| 21 | QueryVolumeInformation | `kVolumeQuery` |
| 22 | SetVolumeInformation | `kVolumeSet` |
| 23 | DeviceIoControl | `kDeviceControl` |
| 24 | InternalDeviceIoControl | `kInternalDeviceControl` |
| 25 | RegCreateKey | `kRegCreateKey` |
| 26 | RegOpenKey | `kRegOpenKey` |
| 27 | RegDeleteKey | `kRegDeleteKey` |
| 28 | RegQueryKey | `kRegQueryKey` |
| 29 | RegSetValue | `kRegSetValue` |
| 30 | RegDeleteValue | `kRegDeleteValue` |
| 31 | RegQueryValue | `kRegQueryValue` |
| 32 | RegEnumKey | `kRegEnumKey` |
| 33 | RegEnumValue | `kRegEnumValue` |
| 34 | RegQueryMultipleValueKey | `kRegQueryMultipleValue` |
| 35 | RegSetInfoKey | `kRegSetInfoKey` |
| 36 | RegFlushKey | `kRegFlushKey` |
| 37 | RegCloseKey | `kRegCloseKey` |
| 38 | RegQueryKeySecurity | `kRegQuerySecurity` |
| 39 | RegSetKeySecurity | `kRegSetSecurity` |
| 40 | Process Create | `kProcessCreate` |
| 41 | Process Start | `kProcessStart` |
| 42 | Process Exit | `kProcessExit` |
| 43 | Thread Create | `kThreadCreate` |
| 44 | Thread Exit | `kThreadExit` |
| 45 | Load Image | `kImageLoad` |
| 46 | Unload Image | `kImageUnload` |
| 47 | TCP Send | `kTcpSend` |
| 48 | TCP Receive | `kTcpReceive` |
| 49 | TCP Connect | `kTcpConnect` |
| 50 | TCP Disconnect | `kTcpDisconnect` |
| 51 | TCP Retransmit | `kTcpRetransmit` |
| 52 | TCP Accept | `kTcpAccept` |
| 53 | TCP Reconnect | `kTcpReconnect` |
| 54 | TCP Copy | `kTcpCopy` |
| 55 | UDP Send | `kUdpSend` |
| 56 | UDP Receive | `kUdpReceive` |

The flags, in hexadecimal:

| Flag | `event_flag` | Meaning |
|---|---|---|
| 01 | `kHasStatus` | `status` is the operation's result |
| 02 | `kUnpaired` | No completion came within the reorder window, or the source has none |
| 04 | `kLate` | The record came after the reorder window |
| 08 | `kNameBeforeGap` | The path or process name is from before a gap |
| 10 | `kPartialPath` | Registry path with an unknown key: only the end of the name |
| 20 | `kCutCommandLine` | The command line of the row's process can be cut |
| 40 | `kCutDetail` | The command line in the detail can be cut |
| 80 | `kHalfStack` | Only the kernel part of the stack came |

## Names

What turns the NT paths of the rows into the paths the CSV shows. Only entries that a string of the
file starts with are written, and none that is over its limit.

| Type | Field | Limit |
|---|---|---|
| `u32` | Drives | 64 |
| `u16`, text | Each drive: its letter, its device (`\Device\HarddiskVolume3`) | `A` to `Z`; 1,024 units |
| Text | The folder `\SystemRoot` stands for | 32,767 units |
| Text | The SID that HKCU stands for | 256 units |

The file has no computer name, user name or folder of the PC in any other field. The rows themselves
hold paths, command lines and addresses.

## Index entry

| Offset | Type | Field | Limit |
|---|---|---|---|
| 0 | `u32` | Kind | The order above |
| 4 | `u32` | Coding: 0 stored, 1 compressed | At most 1; 0 for the header |
| 8 | `u32` | Segment; 0 outside the segments | The order above |
| 12 | `u32` | Records in the section; 1 for header, counts and names | Matches the uncompressed size |
| 16 | `u64` | Offset | The end of the section before |
| 24 | `u32` | Size in the file | Stored: the uncompressed size; compressed: below it |
| 28 | `u32` | Uncompressed size | 1 to 1,048,576 |
| 32 | 32 bytes | SHA-256 of the bytes in the file | Exact |

Compressed is XPRESS with Huffman coding in the buffer mode of the Windows Compression API
(`COMPRESS_ALGORITHM_XPRESS_HUFF`). Its bytes are in the API's own container, which this document
does not describe: read them with `Decompress`. The writer stores a section that compression does
not shrink.

## Trailer

| Offset | Type | Field | Limit |
|---|---|---|---|
| 0 | `u64` | Offset of the index | The end of the last section |
| 8 | `u32` | Entries | 3 to 65,536; index and trailer end the file |
| 12 | `u32` | Reserved | 0 |
| 16 | 32 bytes | SHA-256 of the index | Exact |
| 48 | 8 bytes | Magic: `QICEND`, 0D, 0A | Exact |

## Reading

`QicReader` checks in this order: magic, version, trailer, index hash, every index entry, the sum of
the uncompressed sizes. No section is read before that. Each section is then read once, its hash
compared, and only then decompressed, into a buffer of the index's size; another result size is
refused. Tables are checked record by record before a row can name them.

| Error | When |
|---|---|
| `ERROR_BAD_FORMAT` | The file does not start with the magic |
| `ERROR_UNKNOWN_REVISION` | Another format version. The first 16 bytes alone are read |
| `ERROR_FILE_CORRUPT` | Everything else that is outside its limit. The text names a section by its kind, segment and offset in the file, with the row or record. For the header, the index and the trailer it names the part and an offset |
| `ERROR_FILE_TOO_LARGE` | More than `QicLimits::content_bytes` uncompressed, or `retained_bytes` in memory (2 GiB each) |
| `ERROR_OUTOFMEMORY` | An allocation failed |
| `ERROR_CANCELLED` | The stop, looked at before each section |

The hashes find damage. They do not prove who wrote the file: a file made by hand passes them, so
the reader relies on its other checks alone.

A small file can name long texts many times, so its CSV can be far larger than the file.
`CsvExporter` looks at its stop before each part it writes and keeps space free on the volume for a loaded capture
([CSV export](saved-files.md#csv-export)).

## Classes

| Class | Part |
|---|---|
| `QicWriter` (`qic_writer.h`) | Takes the view, walks its rows, moves the file into place |
| `QicSegmentWriter` | One segment: gives ordinals in the order the rows name things, encodes chunks and tables |
| `QicSections` | Compresses, hashes and writes a section, keeps its index entry, writes index and trailer |
| `PathNameUse` | Which drives, `\SystemRoot` and SID the strings use |
| `QicReader` (`qic_reader.h`) | Reads a file or a buffer into a `LoadedCapture` |
| `ReadIndex` (`qic_index.h`) | Reads and checks trailer and index |
| `SectionLoader` | Reads, checks and decompresses one section |
| `QicSegmentReader` | One segment: tables, then chunks |
| `qic_records.h` | The encoding of each record, for both sides |
| `ByteWriter`, `ByteReader` (`byte_fields.h`) | Fields in little-endian; a read past the end fails |
