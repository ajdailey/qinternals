#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <utility>
#include <vector>

#include "qi/capture/known_process.h"

namespace qi::capture::detail {

// The whole command lines the merge asks for. A process can hold the read of its own up, so
// another thread reads them (Drain) and the merge takes what is there. Held by a shared pointer,
// which a Drain in progress keeps. Thread-safe.
class CommandLineReads : public std::enable_shared_from_this<CommandLineReads> {
 public:
  // CaptureEnvironment::read_command_line.
  using Read = std::function<std::optional<RunningCommandLine>(std::uint32_t pid)>;
  struct Answer {
    std::uint64_t ticket = 0;
    std::optional<RunningCommandLine> line;
  };

  // What waits for its read at most: the merge holds some thousand starts in its window only when
  // that many processes with a cut command line start within 2 s.
  static constexpr std::size_t kMostAsked = 4096;

  // `start` has Drain run on another thread. Called by Ask when none runs.
  using Start = std::function<void(const std::shared_ptr<CommandLineReads>&)>;
  CommandLineReads(Read read, Start start) : read_(std::move(read)), start_(std::move(start)) {}

  // Asks for the command line of the process that has `pid` now; false when kMostAsked wait.
  [[nodiscard]] bool Ask(std::uint64_t ticket, std::uint32_t pid);
  // The answers since the last call.
  [[nodiscard]] std::vector<Answer> Take();
  // Reads what waits until nothing does or `stop` is requested.
  void Drain(const std::stop_token& stop);
  // Waits until every read asked for has its answer, at most `bound` or until `stop`.
  void Wait(std::chrono::milliseconds bound, const std::stop_token& stop);

 private:
  class Reading;
  struct Asked {
    std::uint64_t ticket = 0;
    std::uint32_t pid = 0;
  };

  Read read_;
  Start start_;
  std::mutex mutex_;
  std::condition_variable_any changed_;
  std::deque<Asked> asked_;  // A read that runs is its first.
  std::vector<Answer> answers_;
  bool draining_ = false;
};

}  // namespace qi::capture::detail
