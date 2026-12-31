# Tests and fuzz targets

The tests, the fuzz targets and the benchmark of [`capture`](../README.md).

## Fuzz targets

`fuzz/etw_payload` describes a source, a layout and a payload in its input (`etw_payload_input.h`)
and runs `etw::PayloadReader`, `etw::ReadMapFile`, `etw::ReadFileName`, `etw::ReadImage`, the
Kernel-Network and Kernel-Disk counters decoders and the source's capture decoder over them. The
committed corpus holds the eight Kernel-Network data events and the two Kernel-Disk transfers;
`FuzzCorpusTest` generates one seed per classic event shape the kernel decoder reads into
`fuzz-seeds/etw_payload` under the preset's build directory; the gate's fuzz step adds each preset's
seeds to the corpus.

`fuzz/qic_load` loads its input with `QicReader`, as it is and with the hashes corrected
(`Resealed`), so that a changed byte also reaches the checks behind the hashes, and writes what
loads as CSV with the names in the file. It checks that each row names only what its segment has and
that each line starts with a time from 1601 on. The committed corpus holds a file with one row of
each kind and what the fuzzer found; `QicFuzzTest` replays it and generates compressed files, one of
several segments and an empty one into `fuzz-seeds/qic_load`.

## Testing

| Tests | Guard |
|---|---|
| `SpscQueueTest`, `RecordChannelTest`, `LossWarningsTest`, `LossCountsTest`, `CaptureSinkTest`, `HeaderProcessesTest` | The channels under a producer and a consumer thread, and the count of every loss |
| `ManifestDecodersTest`, `KernelDecoderTest`, `KernelLayoutsTest` | Synthetic events for every operation each decoder reads; cut payloads and missing fields fail. `ManifestDecodersTest` holds the table of [records.md](records.md) |
| `CaptureSessionsTest`, `CaptureStopTest`, `CaptureTest`, `CaptureStoreTest`, `CaptureOpenKeysTest`, `KeyRundownTest` | Over a fake backend: the order of a start and a stop, a stop, quit, `Clear` or failure at each stage, every bound, and no thread left |
| `Merge*Test`, `FileRenamesTest`, `UnconfirmedRenamesTest`, `NameTableTest`, `ProcessTrackerTest`, `ModuleListTest` | The merge over synthetic records ([merge.md](merge.md)): each join in both arrival orders, late records, gaps, reused IRPs, objects and PIDs, and the bounds |
| `KeyBlocksTest`, `OperationPairsTest`, `KeyEvidenceTest`, `BlockNamesTest`, `KeyBlocksRetainedTest`, `FrontListTest`, `OwnHandlesTest`, `ReadBoundsTest`, `CommandLineReadsTest` | Names from control blocks and from the start's reads |
| `EventStoreTest`, `StringPoolTest`, `StackIndexTest`, `HashIndexTest`, `SlotPoolTest`, `LruSlotsTest` | The store's ring and views, its memory, and keys chosen for one slot of an index |
| `EventTextTest`, `CsvExporterTest`, `CsvRowsTest`, `CsvSpaceTest`, `TextCacheTest` | The words of a row, and the CSV byte for byte against one built field by field (`csv_reference.h`); a canceled, failed or refused export leaves the target as it was |
| `QicWriterTest`, `QicReaderTest`, `QicFormatTest`, `QicFuzzTest`, `FuzzCorpusTest` | A save loaded again; a file cut at every byte, with every byte changed and with each field outside its limit; [qic-format.md](qic-format.md) against the code; the corpora |
| `CaptureAdminTest`, `CaptureRowsAdminTest`, `KeyNamesAdminTest` (`admin`, `qi_capture_admin_test`) | On this system: file, registry, process and network events with paths, results and stacks, names of objects opened before the start, and no session, thread or handle left. `CaptureAdminTest` prints the handles its first capture leaves by object type, whose cause is not known, and expects none from later ones |

`qi_capture_bench [records per second] [seconds]` (`test/bench/`), built and not run by the tests,
merges and stores synthetic records with `MergePump`: as fast as one thread can, then at the rate
given (323,000 a second for 20 s by default) from two producer threads. The operations have 16,384
different 28-frame stacks, two in 17 of them in two parts, over 4,200 loaded modules. It prints the
records per second, the merge's share of a core and its longest turn in wall and processor time,
each channel's deepest queue, what was dropped, and the bytes of the store and the merge.
