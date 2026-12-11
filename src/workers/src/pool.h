#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>

#include "operation.h"
#include "qi/common/log_sink.h"
#include "task_wrapper.h"
#include "thread_registry.h"

namespace qi::workers::detail {

struct QueuedTask {
  std::shared_ptr<Operation> operation;
  TaskBody body;
  bool background = false;
  bool runs_at_stop = false;  // AtStop::kRun.
};

// A bounded pool. A thread starts when the queued tasks outnumber the idle and starting threads,
// up to the size; threads run until the Workers stop request, after which queued tasks end
// canceled without running, except the runs_at_stop ones: the first thread to stop runs them. Lock
// order: mutex_, then the registry's.
class Pool {
 public:
  Pool(ThreadRegistry& registry, std::wstring prefix, std::size_t size, LogSink& log);
  Pool(const Pool&) = delete;
  Pool& operator=(const Pool&) = delete;
  Pool(Pool&&) = delete;
  Pool& operator=(Pool&&) = delete;
  ~Pool() = default;

  // False once the registry is closed and no thread runs to take the task.
  [[nodiscard]] bool Enqueue(QueuedTask task);

 private:
  // WARN: the exception text of a thread start that failed while other threads run.
  void LogNotStarted(std::wstring_view failure) const noexcept;
  void Run(ThreadEntry& self, const std::stop_token& stop);

  ThreadRegistry* registry_;
  std::wstring prefix_;
  std::size_t size_;
  LogSink* log_;
  std::mutex mutex_;
  std::condition_variable_any queued_;
  std::deque<QueuedTask> tasks_;
  std::size_t threads_ = 0;
  std::size_t idle_ = 0;
  std::size_t starting_ = 0;  // Started threads that have not yet taken the mutex.
  std::size_t next_number_ = 1;
};

}  // namespace qi::workers::detail
