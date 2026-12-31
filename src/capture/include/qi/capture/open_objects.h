#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stop_token>
#include <string>
#include <vector>

#include "qi/capture/known_process.h"
#include "qi/native/probes.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::workers {
class TerminableWorker;
}  // namespace qi::workers

namespace qi::capture {

// One kernel object and its NT name.
struct OpenObject {
  std::uint64_t object = 0;
  std::wstring name;

  friend bool operator==(const OpenObject&, const OpenObject&) = default;
};

// The file objects open when a capture starts, by kernel object address, so operations on handles
// opened before the capture have a path. Read before the sessions start: an object can be closed
// and its address used again before the first record.
struct OpenObjects {
  std::vector<OpenObject> files;  // By object; NT paths.
  std::size_t handles = 0;        // File handles in the handle table.
  std::size_t given_up = 0;       // Name queries that ran past kOpenObjectNameWait.
  // Handles left unnamed without a query: to an object whose query was given up, or of a process
  // with too many of those.
  std::size_t not_queried = 0;
  // The processes running once the objects were read. Empty when the list could not be read: the
  // kernel session's rundown then names them, without create times.
  std::vector<KnownProcess> processes{};
  // Why the table is empty or cut short (unelevated, a bound, a stop, a failed read); empty when
  // every handle was read.
  std::wstring incomplete{};
};

// The key objects open once the providers run. At `time` every object was at its address and had
// its name: a handle of QInternals' own held each of them.
struct OpenKeys {
  std::int64_t time = 0;         // Performance counter,
  std::int64_t end = 0;          // and when the read had closed its handles.
  std::vector<OpenObject> keys;  // By object; NT key names.
  // Keys still open at `time` that no handle gave a name for: none could be duplicated or named.
  std::size_t refused = 0;
  // Why keys are missing (unelevated, a bound, a stop, a failed read); empty when every handle was
  // looked at.
  std::wstring incomplete{};
};

// The thread that starts a capture and reads the open keys. Tid 0: none.
struct CaptureThread {
  std::uint32_t pid = 0;
  std::uint32_t tid = 0;
};

// The name of `object` in `objects` (sorted by object); null when it has none.
[[nodiscard]] const std::wstring* FindOpenObject(const std::vector<OpenObject>& objects,
                                                 std::uint64_t object);

// Where the open objects come from.
class OpenObjectSource {
 public:
  OpenObjectSource() = default;
  OpenObjectSource(const OpenObjectSource&) = delete;
  OpenObjectSource& operator=(const OpenObjectSource&) = delete;
  OpenObjectSource(OpenObjectSource&&) = delete;
  OpenObjectSource& operator=(OpenObjectSource&&) = delete;
  virtual ~OpenObjectSource() = default;

  // Blocks: call it from a worker. Returns what it named by the time `stop` is requested.
  [[nodiscard]] virtual OpenObjects ReadFiles(const std::stop_token& stop) = 0;
  // Blocks, as ReadFiles. Call it while the registry provider runs: its queries are the records
  // that show the provider ran before OpenKeys::time.
  [[nodiscard]] virtual OpenKeys ReadKeys(const std::stop_token& stop) = 0;
};

// At most this many objects are named by each read, within this time.
inline constexpr std::size_t kMaxOpenObjects = 262144;
inline constexpr std::chrono::seconds kOpenObjectsBound{10};
// The longest one object's name query runs. Handles with a synchronous read pending do not answer,
// and every start waits for each of them.
inline constexpr std::chrono::milliseconds kOpenObjectNameWait{50};

// The handle table (snapshot::HandleSnapshotter) named through names::NameResolver: each object
// once, its first handle's name. A key's address is that of the duplicate it was named through,
// from a second look at the handle table while the duplicates are open, so a handle value closed
// and used again cannot give another key's name. Elevated only: a standard user's table withholds
// object addresses, so the result is empty with that reason. Each file's name query runs on
// `names_worker` (the program's qi-names), which outlives the source.
[[nodiscard]] std::unique_ptr<OpenObjectSource> MakeSystemOpenObjects(
    workers::TerminableWorker& names_worker, native::ProbeReport report, LogSink& log);

}  // namespace qi::capture
