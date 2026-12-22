#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/native/etw_calls.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::etw {

// A file view mapped in a process when the rundown ran.
struct MappedView {
  std::uint32_t pid = 0;
  std::uint64_t base = 0;
  std::uint64_t size = 0;
  std::wstring nt_path{};  // The NT path from the session's file names; empty when none named it.

  friend bool operator==(const MappedView&, const MappedView&) = default;
};

// The rundown session: kind "rundown", system logger, IMAGE_LOAD, VAMAP and FILE_IO_INIT for the
// views, FILE_IO and DISK_FILE_IO for their file names (without them no name event arrives;
// measured on 26300), 256 KiB buffers, 64 to 256 of them.
[[nodiscard]] SessionSpec MapFileRundownSession();

// Collects one rundown's events on its consumer thread: MapFileDCStart (FileIo opcode 39) views,
// and the FileIo name events, whose file object is the views' file key. Not thread-safe.
class RundownCollector {
 public:
  void Add(const native::EtwEvent& event);
  // Every view, named where a name event gave its file key a name.
  [[nodiscard]] std::vector<MappedView> Views() const;
  // Map and name events whose payload did not decode.
  [[nodiscard]] std::uint64_t failures() const noexcept { return failures_; }

 private:
  struct View {
    std::uint32_t pid;
    std::uint64_t base;
    std::uint64_t size;
    std::uint64_t file_key;
  };

  std::vector<View> views_;
  std::map<std::uint64_t, std::wstring> names_;
  std::uint64_t failures_ = 0;
};

// How long MapFileRundown keeps a result for later callers, at most.
inline constexpr std::chrono::seconds kMaxRundownReuse{60};

// Runs one rundown at a time: a caller that arrives while one runs waits for it and shares its
// result, and a caller that accepts a result `reuse` old gets the last one while it is.
// Thread-safe.
class MapFileRundown {
 public:
  using Run = std::function<Result<std::vector<MappedView>>(const std::stop_token& stop)>;
  using Clock = std::function<std::chrono::steady_clock::time_point()>;

  // `run` is MakeMapFileRundownRun's outside tests; `now` is steady_clock's when empty.
  explicit MapFileRundown(Run run, Clock now = {});

  // The views of the running rundown, of the last one when it ended less than `reuse` ago (capped
  // at kMaxRundownReuse; an older result is discarded), or of one this call starts.
  // ERROR_CANCELLED when `stop` comes first, or when the run this call shares was canceled.
  [[nodiscard]] Result<std::vector<MappedView>> Views(const std::stop_token& stop,
                                                      std::chrono::milliseconds reuse = {});
  // Callers waiting for the running rundown.
  [[nodiscard]] std::size_t waiting();

 private:
  struct Pending {
    std::optional<Result<std::vector<MappedView>>> result;
  };
  struct Kept {
    std::vector<MappedView> views;
    std::chrono::steady_clock::time_point ended;
  };

  Run run_;
  Clock now_;
  std::mutex
      mutex_;  // Guards running_, waiting_, kept_ and each Pending's result; held for no call.
  std::condition_variable_any changed_;
  std::shared_ptr<Pending> running_;
  std::size_t waiting_ = 0;
  std::optional<Kept> kept_;  // The last successful result.
};

// A map-file rundown on `backend`'s sessions, for MapFileRundown: the session starts
// (MapFileDCStart for each view), its consumer opens on qi-etw-rundown, the first event arrives,
// the session stops (the file names), and the views are read once the consumer has drained it.
// Each wait is bounded at 10 s. The session calls run under a SessionLock, never the waits;
// shutdown step 4 stops the session (1 s, then by name). Fails with ERROR_ACCESS_DENIED unelevated,
// ERROR_CANCELLED on `stop`, ERROR_TIMEOUT when a wait does not end, or the consumer's error when
// it ends other than by the session's stop; a failed run returns no views. The run blocks: call it
// from a worker.
[[nodiscard]] MapFileRundown::Run MakeMapFileRundownRun(workers::Workers& workers, LogSink& log,
                                                        std::unique_ptr<SessionBackend> backend);

}  // namespace qi::etw
