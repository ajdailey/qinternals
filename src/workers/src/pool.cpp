#include "pool.h"

#include <deque>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "qi/common/exception_text.h"

namespace qi::workers::detail {
namespace {

// In a catch block: the exception's text; empty when out of memory.
[[nodiscard]] std::wstring FailureText() noexcept {
  try {
    return CurrentExceptionText();
  } catch (...) {
    return {};
  }
}

}  // namespace

Pool::Pool(ThreadRegistry& registry, std::wstring prefix, std::size_t size, LogSink& log)
    : registry_(&registry), prefix_(std::move(prefix)), size_(size), log_(&log) {}

bool Pool::Enqueue(QueuedTask task) {
  std::optional<std::wstring> failure;
  {
    const std::scoped_lock lock(mutex_);
    if (registry_->token().stop_requested()) {
      return false;
    }
    tasks_.push_back(std::move(task));
    // A woken thread stays counted in idle_ until it takes the mutex, so the queue length, not a
    // zero idle count, decides whether a burst of submissions needs another thread.
    if (tasks_.size() > idle_ + starting_ && threads_ < size_) {
      ThreadEntry* entry = nullptr;
      try {
        entry = registry_->Start(
            std::format(L"{}-{}", prefix_, next_number_),
            [this](ThreadEntry& self, const std::stop_token& stop) { Run(self, stop); });
      } catch (...) {
        if (threads_ == 0) {
          tasks_.pop_back();  // Else a later submission's thread would run the refused task.
          throw;
        }
        failure = FailureText();  // A thread that runs takes the task.
      }
      if (entry != nullptr) {
        ++threads_;
        ++starting_;
        ++next_number_;
      } else if (threads_ == 0) {
        tasks_.pop_back();
        return false;
      }
    }
  }
  queued_.notify_one();
  if (failure) {
    LogNotStarted(*failure);
  }
  return true;
}

void Pool::LogNotStarted(std::wstring_view failure) const noexcept {
  try {
    if (log_->Enabled(LogLevel::kWarn)) {
      log_->Write(LogLevel::kWarn, kLogComponent,
                  std::format(L"another {} thread did not start: {}", prefix_, failure));
    }
  } catch (...) {
    return;  // Out of memory formatting the line.
  }
}

void Pool::Run(ThreadEntry& self, const std::stop_token& stop) {
  std::unique_lock lock(mutex_);
  --starting_;
  for (;;) {
    ++idle_;
    const bool has_task = queued_.wait(lock, stop, [this] { return !tasks_.empty(); });
    --idle_;
    if (!has_task || stop.stop_requested()) {
      break;
    }
    QueuedTask task = std::move(tasks_.front());
    tasks_.pop_front();
    lock.unlock();
    registry_->SetTask(&self, task.operation->name);
    RunTask(*task.operation, task.body, task.background, StoppedBefore::kSkip, *log_);
    registry_->SetTask(&self, {});
    task = {};  // Releases the body's captures before the next wait.
    lock.lock();
  }
  // Stopped: queued tasks end without running, except the runs_at_stop ones.
  std::deque<QueuedTask> left;
  left.swap(tasks_);
  --threads_;
  lock.unlock();
  std::erase_if(left, [](const QueuedTask& task) {
    if (!task.runs_at_stop) {
      task.operation->status.store(OperationStatus::kCanceled);
    }
    return !task.runs_at_stop;
  });
  for (QueuedTask& task : left) {
    registry_->SetTask(&self, task.operation->name);
    // The shutdown waits for it: never in background mode.
    RunTask(*task.operation, task.body, false, StoppedBefore::kSkip, *log_);
  }
}

}  // namespace qi::workers::detail
