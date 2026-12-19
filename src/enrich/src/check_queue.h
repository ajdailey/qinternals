#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "facts_cache.h"
#include "qi/enrich/enricher.h"
#include "qi/native/values.h"
#include "qi/paths/file_identity.h"

namespace qi::enrich::detail {

// One request waiting for a check.
struct Waiter {
  std::uint64_t id = 0;
  FileFactsDone done;
};

// The check of one file, for every request that waits for it.
struct Check {
  FileTarget target;
  Wanted wanted;
  bool lazy = true;
  std::optional<paths::FileIdentity> file{};  // Once a thread has opened it.
  std::vector<Waiter> waiters{};
};

// The checks that wait for a thread and those that run. Not thread-safe. Waiters it gives back are
// for the caller to destroy without a lock: their `done` can own anything.
class CheckQueue {
 public:
  // How many lazy checks run at once, and how many of those check a signature.
  struct Limits {
    std::size_t lazy = 1;
    std::size_t lazy_signatures = 1;
  };
  explicit CheckQueue(const Limits& limits) : limits_(limits) {}

  // Adds a request to the waiting check of the same target and mode, or as a check of its own. A
  // normal request makes a waiting lazy check a normal one.
  void Add(const FileTarget& target, const Wanted& wanted, bool lazy, Waiter waiter);
  // Whether a check can start: a lazy one only within the limits.
  [[nodiscard]] bool CanStart() const { return !normal_.empty() || NextLazy() != lazy_.end(); }
  // Checks that have not started.
  [[nodiscard]] std::size_t waiting() const noexcept { return waiting_.size(); }
  // The next check, normal ones first, now running. Needs CanStart. A lazy check past the signature
  // limit lets the later ones without a signature go first.
  [[nodiscard]] std::shared_ptr<Check> Start();
  // The running check, `opened` left out, whose answer covers `opened` for the same file. Its
  // waiters then get those of `opened`. A normal check joins no lazy one, whose background mode can
  // hold it up without end. False without one; `opened` is then found by later checks.
  [[nodiscard]] bool Join(Check& opened, const paths::FileIdentity& file);
  // Ends a running check and returns its waiters.
  [[nodiscard]] std::vector<Waiter> Finish(const std::shared_ptr<Check>& check);
  // Takes out the request `id`, and its check when nothing else waits for it and it has not
  // started.
  [[nodiscard]] std::optional<Waiter> Drop(std::uint64_t id);
  // Takes out every waiter and every check that has not started.
  [[nodiscard]] std::vector<Waiter> Clear();

 private:
  using Key = std::pair<native::RevocationMode, FileTarget>;
  [[nodiscard]] static Key KeyOf(const Check& check) { return {check.wanted.mode, check.target}; }

  // The first lazy check that can start; the end for none.
  [[nodiscard]] std::deque<std::shared_ptr<Check>>::const_iterator NextLazy() const;

  Limits limits_;
  std::deque<std::shared_ptr<Check>> normal_;
  std::deque<std::shared_ptr<Check>> lazy_;
  std::map<Key, std::shared_ptr<Check>> waiting_;  // Those of both queues.
  std::vector<std::shared_ptr<Check>> running_;
};

}  // namespace qi::enrich::detail
