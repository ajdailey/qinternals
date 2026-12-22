#pragma once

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
#include "qi/native/etw_calls.h"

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

// The rundown session: kind "rundown", system logger, IMAGE_LOAD, VAMAP and FILE_IO_INIT (the flags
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

// The file views of every process, from a map-file rundown on qi-etw-rundown: the session starts
// (MapFileDCStart for each view), its consumer opens, the session stops (the file names), and the
// views are read once the consumer has drained it, within 10 s. Fails with ERROR_ACCESS_DENIED
// unelevated, ERROR_CANCELLED on `stop`, ERROR_TIMEOUT when the drain does not end. Blocks: call it
// from a worker.
[[nodiscard]] Result<std::vector<MappedView>> RunMapFileRundown(workers::Workers& workers,
                                                                const std::stop_token& stop);

// Runs one rundown at a time: a caller that arrives while one runs waits for it and shares its
// result. Thread-safe.
class MapFileRundown {
 public:
  using Run = std::function<Result<std::vector<MappedView>>(const std::stop_token& stop)>;

  // `run` is RunMapFileRundown outside tests.
  explicit MapFileRundown(Run run) : run_(std::move(run)) {}

  // The views of the running rundown, or of one this call starts. ERROR_CANCELLED when `stop`
  // comes first, or when the run this call shares was canceled.
  [[nodiscard]] Result<std::vector<MappedView>> Views(const std::stop_token& stop);
  // Callers waiting for the running rundown.
  [[nodiscard]] std::size_t waiting();

 private:
  struct Pending {
    std::optional<Result<std::vector<MappedView>>> result;
  };

  Run run_;
  std::mutex mutex_;  // Guards running_, waiting_ and each Pending's result; held for no call.
  std::condition_variable_any changed_;
  std::shared_ptr<Pending> running_;
  std::size_t waiting_ = 0;
};

}  // namespace qi::etw
