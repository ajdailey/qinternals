#include "qi/test_support/manual_dispatcher.h"

#include <stdexcept>
#include <utility>

namespace qi::test_support {

void ManualDispatcher::Post(workers::TaskName /*name*/, workers::DispatchTask task) {
  {
    const std::scoped_lock lock(mutex_);
    if (closed_) {
      return;
    }
    tasks_.push_back(std::move(task));
  }
  posted_.notify_all();
}

void ManualDispatcher::Close() {
  std::deque<workers::DispatchTask> dropped;
  const std::scoped_lock lock(mutex_);
  closed_ = true;
  dropped.swap(tasks_);
}

std::size_t ManualDispatcher::Drain() {
  std::deque<workers::DispatchTask> tasks;
  {
    const std::scoped_lock lock(mutex_);
    const std::thread::id self = std::this_thread::get_id();
    if (!drainer_) {
      drainer_ = self;
    } else if (*drainer_ != self) {
      throw std::logic_error("ManualDispatcher drained off the controller thread");
    }
    tasks.swap(tasks_);
  }
  std::size_t ran = 0;
  for (workers::DispatchTask& task : tasks) {
    {
      const std::scoped_lock lock(mutex_);
      if (closed_) {
        break;  // A task closed the dispatcher: the rest are dropped, as Close drops a queue.
      }
    }
    task();
    ++ran;
  }
  return ran;
}

bool ManualDispatcher::WaitForPost(std::chrono::milliseconds bound) {
  std::unique_lock lock(mutex_);
  return posted_.wait_for(lock, bound, [this] { return !tasks_.empty(); });
}

std::size_t ManualDispatcher::queued() {
  const std::scoped_lock lock(mutex_);
  return tasks_.size();
}

}  // namespace qi::test_support
