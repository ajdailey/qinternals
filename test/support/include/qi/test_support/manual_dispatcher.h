#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>

#include "qi/workers/dispatcher.h"

namespace qi::test_support {

// A Dispatcher a test drains by hand; task names are not used. The first thread that drains is the
// controller thread; a drain from another thread throws std::logic_error.
class ManualDispatcher final : public workers::Dispatcher {
 public:
  ManualDispatcher() = default;

  void Post(workers::TaskName name, workers::DispatchTask task) override;
  void Close() override;

  // Runs every task queued now, in order, on the calling thread, stopping when one of them
  // closes the dispatcher; tasks they post wait for the next drain. Returns how many ran.
  std::size_t Drain();
  // Waits up to `bound` until a task is queued; true when one is.
  [[nodiscard]] bool WaitForPost(std::chrono::milliseconds bound);
  [[nodiscard]] std::size_t queued();

 private:
  std::mutex mutex_;
  std::condition_variable posted_;
  std::deque<workers::DispatchTask> tasks_;
  std::optional<std::thread::id> drainer_;
  bool closed_ = false;
};

}  // namespace qi::test_support
