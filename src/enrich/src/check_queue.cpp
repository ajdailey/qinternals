#include "check_queue.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace qi::enrich::detail {

void CheckQueue::Add(const std::wstring& path, const Wanted& wanted, bool lazy, Waiter waiter) {
  auto entry = waiting_.find({wanted.mode, path});
  if (entry == waiting_.end()) {
    // In the queue first: out of memory after it, the check runs for nobody.
    const auto check = std::make_shared<Check>(Check{.path = path, .wanted = wanted, .lazy = lazy});
    (lazy ? lazy_ : normal_).push_back(check);
    entry = waiting_.emplace(KeyOf(*check), check).first;
  }
  Check& check = *entry->second;
  check.wanted.signature = check.wanted.signature || wanted.signature;
  check.wanted.version = check.wanted.version || wanted.version;
  if (check.lazy && !lazy) {
    check.lazy = false;
    std::erase(lazy_, entry->second);
    normal_.push_back(entry->second);
  }
  check.waiters.push_back(std::move(waiter));
}

bool CheckQueue::CanStart() const noexcept {
  const auto lazy = std::ranges::count_if(running_, [](const auto& check) { return check->lazy; });
  return !normal_.empty() || (!lazy_.empty() && std::cmp_less(lazy, most_lazy_));
}

std::shared_ptr<Check> CheckQueue::Start() {
  std::deque<std::shared_ptr<Check>>& queue = normal_.empty() ? lazy_ : normal_;
  running_.push_back(queue.front());
  queue.pop_front();
  waiting_.erase(KeyOf(*running_.back()));
  return running_.back();
}

bool CheckQueue::Join(Check& opened, const paths::FileIdentity& file) {
  const auto found = std::ranges::find_if(running_, [&opened, &file](const auto& check) {
    return check.get() != &opened && check->file == file && (opened.lazy || !check->lazy) &&
           check->wanted.Covers(opened.wanted);
  });
  if (found == running_.end()) {
    opened.file = file;
    return false;
  }
  std::ranges::move(opened.waiters, std::back_inserter((*found)->waiters));
  opened.waiters.clear();
  return true;
}

std::vector<Waiter> CheckQueue::Finish(const std::shared_ptr<Check>& check) {
  std::erase(running_, check);
  return std::exchange(check->waiters, {});
}

std::optional<Waiter> CheckQueue::Drop(std::uint64_t id) {
  const auto take = [id](Check& check) -> std::optional<Waiter> {
    const auto found = std::ranges::find(check.waiters, id, &Waiter::id);
    if (found == check.waiters.end()) {
      return std::nullopt;
    }
    Waiter waiter = std::move(*found);
    check.waiters.erase(found);
    return waiter;
  };
  for (const std::shared_ptr<Check>& check : running_) {
    if (std::optional<Waiter> waiter = take(*check)) {
      return waiter;
    }
  }
  for (auto entry = waiting_.begin(); entry != waiting_.end(); ++entry) {
    std::optional<Waiter> waiter = take(*entry->second);
    if (!waiter) {
      continue;
    }
    if (entry->second->waiters.empty()) {
      std::erase(entry->second->lazy ? lazy_ : normal_, entry->second);
      waiting_.erase(entry);
    }
    return waiter;
  }
  return std::nullopt;
}

std::vector<Waiter> CheckQueue::Clear() {
  std::vector<Waiter> waiters;
  const auto take = [&waiters](Check& check) {
    std::ranges::move(check.waiters, std::back_inserter(waiters));
    check.waiters.clear();
  };
  for (const std::shared_ptr<Check>& check : running_) {
    take(*check);
  }
  for (const auto& entry : waiting_) {
    take(*entry.second);
  }
  normal_.clear();
  lazy_.clear();
  waiting_.clear();
  return waiters;
}

}  // namespace qi::enrich::detail
