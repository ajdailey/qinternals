#pragma once

#include <condition_variable>
#include <deque>
#include <mutex>

#include "qi/workers/dispatcher.h"

namespace qi::workers {

// The Dispatcher of qi.exe: tasks run on the thread that calls Run. Task names are not used.
class ConsoleDispatcher final : public Dispatcher {
 public:
  ConsoleDispatcher() = default;

  void Post(TaskName name, DispatchTask task) override;
  void Close() override;

  // Runs posted tasks in order on the calling thread until Close; returns at once after it.
  void Run();

 private:
  std::mutex mutex_;
  std::condition_variable posted_;
  std::deque<DispatchTask> tasks_;
  bool closed_ = false;
};

}  // namespace qi::workers
