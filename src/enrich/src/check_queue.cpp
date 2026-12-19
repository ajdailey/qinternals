#include "check_queue.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace qi::enrich::detail {

void CheckQueue::Add(const FileTarget& target, const Wanted& wanted, bool lazy, Waiter waiter) {
  auto entry = waiting_.find({wanted.mode, target});
  if (entry == waiting_.end()) {
    // In the queue first: out of memory after it, the check runs for nobody.
    const auto check =
        std::make_shared<Check>(Check{.target = target, .wanted = wanted, .lazy = lazy});
    (lazy ? lazy_ : normal_).push_back(check);
    entry = waiting_.emplace(KeyOf(*check), check).first;
  }
  Check& check = *entry->second;
  check.wanted.signature = check.wanted.signature || wanted.signature;
  check.wanted.version = check.wanted.version || wanted.version;
  check.wanted.packed = check.wanted.packed || wanted.packed;
  if (check.lazy && !lazy) {
    check.lazy = false;
    std::erase(lazy_, entry->second);
    normal_.push_back(entry->second);
  }
  check.waiters.push_back(std::move(waiter));
}

std::deque<std::shared_ptr<Check>>::const_iterator CheckQueue::NextLazy() const {
  const auto lazy = std::ranges::count_if(running_, [](const auto& check) { return check->lazy; });
  if (std::cmp_greater_equal(lazy, limits_.lazy)) {
    return lazy_.end();
  }
  const auto signatures = std::ranges::count_if(
      running_, [](const auto& check) { return check->lazy && check->wanted.signature; });
  const bool full = std::cmp_greater_equal(signatures, limits_.lazy_signatures);
  return std::ranges::find_if(
      lazy_, [full](const auto& check) { return !full || !check->wanted.signature; });
}

std::shared_ptr<Check> CheckQueue::Start() {
  if (normal_.empty()) {
    const auto next = NextLazy();
    running_.push_back(*next);
    lazy_.erase(next);
  } else {
    running_.push_back(normal_.front());
    normal_.pop_front();
  }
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
