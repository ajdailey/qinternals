#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "qi/services/busy.h"
#include "qi/services/operation.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::native {
struct ProbeReport;
}  // namespace qi::native

namespace qi::workers {
class Dispatcher;
class Workers;
}  // namespace qi::workers

namespace qi::services {

// The errors of a capture's start that a caller tells apart.
inline constexpr std::uint32_t kErrorElevationRequired = 740;      // Not an administrator.
inline constexpr std::uint32_t kErrorDirectoryNotSupported = 336;  // The file is a folder,
inline constexpr std::uint32_t kErrorFileReadOnly = 6009;          // read-only,
inline constexpr std::uint32_t kErrorSharingViolation = 32;        // or open in another program.
// The errors of a load that a caller tells apart, besides those of an open.
inline constexpr std::uint32_t kErrorBadFormat = 11;  // Not a capture file.
inline constexpr std::uint32_t kErrorOutOfMemory = 14;
inline constexpr std::uint32_t kErrorFileTooLarge = 223;      // Also of an Export.
inline constexpr std::uint32_t kErrorUnknownRevision = 1305;  // Of another version's format.
inline constexpr std::uint32_t kErrorFileCorrupt = 1392;

enum class CaptureStatus : std::uint8_t {
  kStopped,   // Also a loaded capture.
  kStarting,  // The open handles are read: no event is recorded yet.
  kRunning,
  kStopping,  // The last events are stored.
  kEnded,     // It ended by itself, for CaptureUpdate::reason. A Stop stores its last events.
};

// What a capture did not record, by reason, since its start.
struct CaptureLosses {
  std::uint64_t dropped = 0;       // No room in QInternals' buffers.
  std::uint64_t unreadable = 0;    // Not decoded.
  std::uint64_t events_lost = 0;   // By Windows' event sessions,
  std::uint64_t buffers_lost = 0;  // and the buffers they lost whole.

  friend bool operator==(const CaptureLosses&, const CaptureLosses&) = default;
};

// The rows of volume queries and device I/O control, the costly option.
enum class CostlyRows : std::uint8_t { kOff, kOn, kUnavailable };

struct CaptureUpdate {
  CaptureStatus status = CaptureStatus::kStopped;
  std::uint64_t events = 0;     // Rows stored since the start or the last clear,
  std::uint64_t discarded = 0;  // and the oldest of them released to make room.
  bool clearing = false;        // A Clear is still to take effect: an export has the old rows.
  CaptureLosses losses{};
  std::chrono::milliseconds elapsed{0};  // While recording; it stands from the stop on.
  std::chrono::milliseconds lag{0};      // How far the last row is behind.
  CostlyRows costly = CostlyRows::kOff;
  std::wstring costly_reason{};  // Of kUnavailable.
  std::wstring reason{};         // Why it ended by itself, or what the last stop left out.
  bool ended = false;            // It ended by itself: of kEnded, and after its stop or load.
  bool complete = true;          // The last stop stored every event delivered.
  // The last start or load failed at the file it is to be exported to, with that file's error.
  bool file_refused = false;

  friend bool operator==(const CaptureUpdate&, const CaptureUpdate&) = default;
};

struct CaptureStart {
  bool stacks = true;   // Stacks on file and registry events.
  bool costly = false;  // CostlyRows: many more events.
  // Where the capture is to be exported: the start fails when no file can be written there, or the
  // one there cannot be replaced, now.
  std::wstring file{};

  friend bool operator==(const CaptureStart&, const CaptureStart&) = default;
};

struct CaptureLoad {
  std::wstring file{};    // The capture file.
  std::wstring output{};  // As CaptureStart::file: the load fails before `file` is read.

  friend bool operator==(const CaptureLoad&, const CaptureLoad&) = default;
};

struct ExportProgress {
  std::uint64_t written = 0;
  std::uint64_t total = 0;

  friend bool operator==(const ExportProgress&, const ExportProgress&) = default;
};

struct ExportedFile {
  std::uint64_t rows = 0;
  std::wstring path{};  // Another than the one asked for when that name could not be had.
  bool held = false;  // Another program has the file open: it is complete, under a temporary name.

  friend bool operator==(const ExportedFile&, const ExportedFile&) = default;
};

// The activity capture, one per process, for the controllers. Called on the controller thread;
// every result arrives there through the Dispatcher. The caller keeps the order: one
// operation at a time of Start, Stop and Load, a Start and a Load when stopped, and an Export while
// neither runs.
class CaptureService {
 public:
  CaptureService() = default;
  CaptureService(const CaptureService&) = delete;
  CaptureService& operator=(const CaptureService&) = delete;
  CaptureService(CaptureService&&) = delete;
  CaptureService& operator=(CaptureService&&) = delete;
  virtual ~CaptureService() = default;

  // Busy: starts a capture into an empty store, on the I/O pool. `updates` receives the state every
  // 100 ms, coalesced, until the completion of a Start that failed or of a Stop, and nothing after
  // it; a failed Stop that leaves the capture running leaves them too. Fails with
  // kErrorElevationRequired, kErrorDirectoryNotSupported, kErrorFileReadOnly, ERROR_CANCELLED after
  // Cancel, or the first failed call; nothing then runs, and Current has what is left of the last
  // capture.
  [[nodiscard]] virtual Ticket Start(CaptureStart start, std::uint64_t generation, BusyGuard busy,
                                     Updates<CaptureUpdate> updates,
                                     Completion<CaptureUpdate> done) = 0;
  // Stops the capture and stores what was recorded, on the I/O pool; busy when `busy` raises the
  // busy count (the user's stop), continuous otherwise (a capture that ended by itself). Not
  // canceled: the result is the final state, `complete` false when events are missing. A shutdown
  // ends it within its own bound.
  virtual void Stop(std::uint64_t generation, BusyGuard busy, Completion<CaptureUpdate> done) = 0;
  // The state now. Does not block.
  [[nodiscard]] virtual CaptureUpdate Current() const = 0;
  // Drops the rows, those of events before the call that are still on their way included, and
  // returns the state. A running capture does so at its next turn: `clearing` until an update shows
  // it. Does not block.
  [[nodiscard]] virtual CaptureUpdate Clear() = 0;
  // Busy: writes the rows stored by now to a file at `path`, on the I/O pool: a capture file
  // (capture::QicWriter) when its name ends in .qic, CSV (capture::CsvExporter) otherwise. The
  // capture runs on. `progress` at most every 100 ms, before `done`. A file at `path`
  // that cannot be replaced stays, and the rows go to a free name beside it. When the file made at
  // the start fails, but for a full disk, a new one is written and the progress begins again. Fails
  // with ERROR_CANCELLED after Cancel, with kErrorFileTooLarge when the CSV file of a loaded
  // capture would leave too little space free (capture::CsvSpaceLimits), or with the file's error;
  // `path` then has what it had.
  [[nodiscard]] virtual Ticket Export(std::wstring path, std::uint64_t generation, BusyGuard busy,
                                      Updates<ExportProgress> progress,
                                      Completion<ExportedFile> done) = 0;
  // Busy: loads a capture file (capture::QicReader) in place of the last capture, on the I/O pool;
  // starts no session. Current, Clear and Export are then those of the loaded capture until the
  // next Start that succeeds. The status is kStopped; `ended`, `complete` and `reason` are those of
  // its recording. Fails with ERROR_CANCELLED after Cancel, with the reader's error, or as a Start
  // does for CaptureLoad::output; the last capture then stays. As a Start, only when stopped.
  [[nodiscard]] virtual Ticket Load(CaptureLoad load, std::uint64_t generation, BusyGuard busy,
                                    Completion<CaptureUpdate> done) = 0;
};

// What the capture service uses; each pointer outlives the service.
struct CaptureContext {
  workers::Workers* workers = nullptr;
  workers::Dispatcher* dispatcher = nullptr;
  LogSink* log = nullptr;
  const native::ProbeReport* report = nullptr;  // A default one will do where nothing starts.
};

// The CaptureService over this system. Reads the drive letters, which blocks: call it from a
// worker. The service stays until Workers' shutdown has joined its threads, since a queued task
// uses it, and goes before the Workers object.
[[nodiscard]] std::unique_ptr<CaptureService> MakeCaptureService(const CaptureContext& context);

}  // namespace qi::services
