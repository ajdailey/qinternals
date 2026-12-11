#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stop_token>

#include "qi/common/log_sink.h"
#include "thread_registry.h"

namespace qi::workers::detail {

// The qi-timer thread, started with the first entry: calls each entry's function every period,
// on the timer thread. A function only submits work; it never runs it. Lock order: mutex_, then
// the registry's.
class Timer {
 public:
  using Fire = std::move_only_function<void()>;

  Timer(ThreadRegistry& registry, LogSink& log) : registry_(&registry), log_(&log) {}
  Timer(const Timer&) = delete;
  Timer& operator=(const Timer&) = delete;
  Timer(Timer&&) = delete;
  Timer& operator=(Timer&&) = delete;
  ~Timer() = default;

  // The entry's id, first due one period from now; 0 once Stop ran or the thread cannot start.
  [[nodiscard]] std::uint64_t Add(std::chrono::milliseconds period, Fire fire);
  void Remove(std::uint64_t id);
  // Ends the thread and refuses new entries.
  void Stop();

 private:
  struct Entry {
    std::chrono::milliseconds period;
    std::chrono::steady_clock::time_point due;
    std::shared_ptr<Fire> fire;
  };

  void Run(const std::stop_token& stop);

  ThreadRegistry* registry_;
  LogSink* log_;
  std::mutex mutex_;
  std::condition_variable_any changed_;
  std::map<std::uint64_t, Entry> entries_;
  std::uint64_t next_id_ = 1;
  bool started_ = false;
  bool stopped_ = false;
  bool woken_ = false;  // Set by Add, Remove and Stop: the loop recomputes its next due time.
};

}  // namespace qi::workers::detail
