#include "qi/workers/console_dispatcher.h"

#include <utility>

namespace qi::workers {

void ConsoleDispatcher::Post(TaskName /*name*/, DispatchTask task) {
  {
    const std::scoped_lock lock(mutex_);
    if (closed_) {
      return;
    }
    tasks_.push_back(std::move(task));
  }
  posted_.notify_one();
}

void ConsoleDispatcher::Close() {
  std::deque<DispatchTask> dropped;
  {
    const std::scoped_lock lock(mutex_);
    closed_ = true;
    dropped.swap(tasks_);
  }
  posted_.notify_all();
}

void ConsoleDispatcher::Run() {
  std::unique_lock lock(mutex_);
  for (;;) {
    posted_.wait(lock, [this] { return closed_ || !tasks_.empty(); });
    if (closed_) {
      return;
    }
    DispatchTask task = std::move(tasks_.front());
    tasks_.pop_front();
    lock.unlock();
    task();
    task = nullptr;  // Releases the task's captures off the lock.
    lock.lock();
  }
}

}  // namespace qi::workers
