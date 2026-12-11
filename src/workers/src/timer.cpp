#include "timer.h"

#include <algorithm>
#include <format>
#include <utility>
#include <vector>

#include "qi/common/exception_text.h"
#include "task_wrapper.h"

namespace qi::workers::detail {

std::uint64_t Timer::Add(std::chrono::milliseconds period, Fire fire) {
  const std::scoped_lock lock(mutex_);
  if (stopped_) {
    return 0;
  }
  if (!started_) {
    if (registry_->Start(L"qi-timer", [this](ThreadEntry& /*self*/, const std::stop_token& stop) {
          Run(stop);
        }) == nullptr) {
      return 0;
    }
    started_ = true;
  }
  const std::uint64_t id = next_id_++;
  entries_.emplace(id, Entry{.period = period,
                             .due = std::chrono::steady_clock::now() + period,
                             .fire = std::make_shared<Fire>(std::move(fire))});
  woken_ = true;
  changed_.notify_all();
  return id;
}

void Timer::Remove(std::uint64_t id) {
  const std::scoped_lock lock(mutex_);
  entries_.erase(id);
  woken_ = true;
  changed_.notify_all();
}

void Timer::Stop() {
  const std::scoped_lock lock(mutex_);
  stopped_ = true;
  entries_.clear();
  woken_ = true;
  changed_.notify_all();
}

void Timer::Run(const std::stop_token& stop) {
  std::unique_lock lock(mutex_);
  while (!stopped_ && !stop.stop_requested()) {
    const auto now = std::chrono::steady_clock::now();
    std::vector<std::shared_ptr<Fire>> due;
    auto next = std::chrono::steady_clock::time_point::max();
    for (auto& [id, entry] : entries_) {
      if (entry.due <= now) {
        due.push_back(entry.fire);
        entry.due = now + entry.period;
      }
      next = std::min(next, entry.due);
    }
    if (!due.empty()) {
      lock.unlock();
      for (const std::shared_ptr<Fire>& fire : due) {
        try {
          (*fire)();
        } catch (...) {
          if (log_->Enabled(LogLevel::kError)) {
            log_->Write(LogLevel::kError, kLogComponent,
                        std::format(L"timer entry failed: {}", CurrentExceptionText()));
          }
        }
      }
      lock.lock();
      continue;
    }
    const auto woken = [this] { return woken_; };
    if (next == std::chrono::steady_clock::time_point::max()) {
      changed_.wait(lock, stop, woken);
    } else {
      changed_.wait_until(lock, stop, next, woken);
    }
    woken_ = false;
  }
}

}  // namespace qi::workers::detail
