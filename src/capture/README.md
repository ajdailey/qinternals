# capture

The activity capture: both capture sessions and their consumers, the open files read before them and
the open registry keys read once they run, one decoder per source into fixed-size `RawRecord`s, one
bounded single-producer queue per consumer, the merge of both queues into displayed rows, the store
that holds them, the files it is saved to and read from, and the loss accounting. The merge and the
store are in [docs/merge.md](docs/merge.md). A core library over [`etw`](../etw/README.md),
[`snapshot`](../snapshot/README.md) and [`names`](../names/README.md).

## Public interface

| Header | Contents |
|---|---|
| `capture.h` | `Capture`, `CapturePhase`, `CaptureView`, `CaptureEnvironment`: the whole capture |
| `event_store.h`, `event.h` | `EventStore`, `StoreView`, `EventRow`, `StoreLimits`; `StoredEvent`, `EventKind`, `event_flag` |
| `event_text.h` | `OperationName`, `ResultText`, `PathText`, `DetailFields`, `MarkerText`: one list of words for the window, `qi` and CSV files, not localized |
| `csv_exporter.h` | `CsvExporter`, `CsvFormat`: a store view as a CSV file ([CSV export](docs/saved-files.md#csv-export)) |
| `qic_writer.h`, `qic_reader.h`, `capture_file.h` | `QicWriter`, `QicReader`; `LoadedCapture`, `CaptureFacts`, `PathNames`: a store view as a capture file and back ([Capture files](docs/saved-files.md#capture-files)) |
| `merge_counters.h` | `MergeCounters`, `MergeBytes` |
| `capture_sessions.h` | `CaptureSessions`, `CaptureState`, `CaptureBackend` (an `etw::SessionBackend` with the open files, keys and layouts; the key rundown starts its session through it), `MakeSystemCaptureBackend` |
| `capture_specs.h` | `CaptureOptions`, `ManifestSessionSpec`, `KernelSessionSpec`, the keywords and classic flags |
| `open_objects.h`, `known_process.h` | `OpenObjects`, `OpenKeys`, `KnownProcess`, `RunningCommandLine`, `OpenObjectSource`, `MakeSystemOpenObjects` |
| `key_block_names.h` | `KeyBlockNames`: the names a key rundown gives |
| `decoders.h` | `Decoder`, `ManifestDecoders`, `KernelDecoders`, the manifest provider GUIDs |
| `capture_sink.h`, `header_processes.h` | `CaptureSink`, the consumer callback; `HeaderProcesses`, its count of the processes that log the events |
| `raw_record.h` | `RawRecord`, `Draft`, `Source`, `Operation`, `Part`, `record_flag` |
| `record_channel.h` | `RecordChannel`, `PartReader`, `ChannelLimits` |
| `spsc_queue.h`, `byte_ring.h`, `unset_buffer.h` | `SpscQueue<T>`, `ByteRing`, `UnsetBuffer<T>` |
| `string_pool.h`, `append_table.h`, `hash_index.h`, `event_chunk.h`, `event_segment.h`, `stack_index.h` | The store's parts |
| `losses.h` | `LossCounts`, `LossTexts`, `LossWarnings` |

## Topics

| Document | Contents |
|---|---|
| [Sessions](docs/sessions.md) | Both ETW sessions: sources, options, start and stop sequences, states |
| [Open files, open keys and the key rundown](docs/open-files-and-keys.md) | The names of objects opened before the start |
| [Records](docs/records.md) | Each operation's `RawRecord` fields, and which events carry a stack |
| [Merge and event store](docs/merge.md) | Joins, names from open keys and control blocks, row fields, the store |
| [Bounds](docs/bounds.md) | Every limit and what happens past it; the memory in use |
| [CSV export and capture files](docs/saved-files.md) | `CsvExporter`, `QicWriter`, `QicReader` |
| [Capture file format](docs/qic-format.md) | The bytes of a `.qic` file |
| [Tests and fuzz targets](docs/testing.md) | What each test covers, `etw_payload`, `qic_load` and `qi_capture_bench` |

## Capture

`Capture` owns `CaptureSessions` and two `Dedicated` threads. `Start` and `Stop` block: call them
from a worker.

| Thread | Work | Ends |
|---|---|---|
| `qi-capture-merge` | Runs `detail::MergePump` turns, publishes a `CaptureView` every 100 ms; waits 25 ms when a turn leaves nothing to do | `Stop`, once everything is stored or its bound passed; shutdown step 2; the destructor |
| `qi-capture-flush` | `CaptureSessions::TryFlush` every 250 ms, `TryPollLosses` every fourth time | `Stop`; shutdown step 2; the destructor |

- `Stop` ends the flush, stops the sessions and waits for both consumers, then has the merge take
  what the channels hold, store the whole window and add the trailing gaps. `stop_bound` (10 s)
  covers all of it: the sessions get it less 2.5 s, and the merge stops storing 500 ms (at most a
  tenth of the bound) before its end, so that its thread ends in time. It returns true when every
  record delivered is stored; otherwise `CaptureView::reason` says what is missing, unless it has
  the reason the capture ended before the stop.
- `CaptureView::losses` has the losses polled while running, then those the stop returned.
- `Start` waits up to 1 s for the last run's threads to end, then fails with `ERROR_INVALID_STATE`.
- `Start` takes the [key rundown](docs/open-files-and-keys.md#key-rundown) and reads the open
  registry keys after both threads run, so that the merge empties the
  channels meanwhile, and without a lock. The merge stores no row until 2 s after the read, at most
  6 s when no newer manifest record comes, and then polls the losses itself, or until a stop has
  drained ([docs/merge.md](docs/merge.md#names-of-the-open-keys)). A stop during the read ends it
  between two names and fails the start with `ERROR_CANCELLED`.
- `Stop` during a start cancels the start. A second `Stop` waits for the first and has its result.
- `TryFlush` and `TryPollLosses` take the session lock only when no call holds it, and skip that turn
  otherwise, so they never queue before a stop. A stop, `PollLosses` or shutdown step 4 can wait for
  one flush of both sessions in progress. A flush that fails logs one WARN per capture.
- A merge that throws (out of memory) logs an ERROR, stops the sessions and leaves `kFailed`. One
  that throws before `Start` returns ends the read of the open keys, fails that start with
  `ERROR_OUTOFMEMORY` (`ERROR_INTERNAL_ERROR` for another exception) and leaves `kStopped`.
- `Clear` puts an empty store in place at the merge's next turn and advances the generation;
  `CaptureView::clearing` is set until then. Names, processes and `dropped` stay; rows of events
  before the call are left out. A `Clear` after the merge's last turn takes effect when its thread
  ends. A stop whose merge does not end in time does a pending `Clear` itself, and a `Clear` of a
  stopped capture is done at once.
- The store that a start or a `Clear` replaces is freed on the I/O pool (`capture release`), outside
  the capture's lock. A `CaptureView` or `StoreView` holds its store too: the last holder frees up
  to the store's limit, so release an old one on a worker.
- The channels and the open objects are freed when the merge's thread ends, or when a start fails.
  Their losses stay in the sessions and the view.
- `CaptureView::retained` has the store's bytes, `merge_bytes` the capture's others
  ([Bounds](docs/bounds.md)).

| `CapturePhase` | When |
|---|---|
| `kStopped` | Before a start, after a stop, a failed start or the shutdown |
| `kStarting`, `kRunning`, `kStopping` | During `Start`; after it; during `Stop` |
| `kEnded` | A session ended by itself. `Stop` leaves it |
| `kFailed` | The merge failed. `Stop` or `Start` leaves it |

One `MergePump` turn takes at most 8,192 records from each channel, takes the command lines read
since the last turn and stores at most 32,768 records, so the merge looks at the queues, the orders
and the clock between short pieces of work. While a channel is not empty, a turn stores nothing newer than the
last record taken from it.

A command line the kernel cut is read from its process, which can hold the read up. The merge
therefore asks `CommandLineReads` for it, an I/O task reads one after the other, each with 250 ms,
and a record that leaves the window before its answer keeps the cut one. A stop waits at most 500 ms
for the reads still out.

`CaptureView` is immutable. `view()` and `phase()` do not wait for either thread.

| Lock | Guards | Held across |
|---|---|---|
| `Capture::Shared::mutex` | The next view, the orders to the merge, the thread marks | No session call, store call or wait |
| `etw::SessionLock` | The session calls | One flush of both sessions, besides the calls below |

No thread takes one of the two while it holds the other. The store has no lock.

## Channels and losses

A `RecordChannel` is one consumer's records on their way to the merge: a `SpscQueue<RawRecord>`
beside a `ByteRing` of their parts. The consumer thread produces; the merge consumes through
`TryPop`, which frees a record's parts once its visit returns. Records leave in the order the
consumer decoded them. The consumer never waits: a record with no queue slot or no room for its
parts is counted Dropped, and the next record stored carries the run's count in `dropped_before`,
one marker per gap at its position; a run past `UINT32_MAX` saturates the marker while `dropped`
stays exact. `TrailingGap` holds a run no record ended.

Both buffers are allocated whole at the start and written first by the records that reach them, so a
page takes physical memory only then: an idle capture's channels stay small, and a busy one's fill
as its records pass, up to their whole size.

| Reason | Counter | Marker |
|---|---|---|
| Queue or byte ring full | `dropped`, `gaps` | `dropped_before` on the next record stored |
| Decoder refused the event | `decode_failed`, first error kept | - |
| Parts past `max_record_bytes` | `oversized` | - |
| A decoder threw | `decoder_threw`, first text kept | - |
| The session lost events or buffers | `events_lost`, `buffers_lost` (`ControlTraceW` query, then the stop) | - |

`CaptureSessions::PollLosses` sums both channels and both sessions and logs one WARN per reason per
capture (`LossWarnings`), the first time its count is above 0. `Stop` reports once more after its
consumer wait, with the losses the stop calls returned, which include what was lost after the last
query; the shutdown's stop does not report. `PollLosses` returns those counts until the next start.
No line is logged per event.

Windows sets the process and thread in an event's header; a provider writes those in its data.
`HeaderProcesses` compares them for the manifest session and drops nothing: a kernel provider can log
one process's event in another's context. `Stop` logs the counts at INFO, for each kind of event the
number logged by the process it names, by System or at idle, and by another. A process start names its
parent, a file operation its thread; registry events and names carry no process and are not counted.
