#include "operation_pairs.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <iterator>
#include <optional>

namespace qi::capture::detail {
namespace {

constexpr std::int64_t kMicrosecondsPerSecond = 1'000'000;

}  // namespace

OperationPairs::OperationPairs(std::int64_t frequency)
    : reach_(kReachMicroseconds * frequency / kMicrosecondsPerSecond) {}

std::uint64_t OperationPairs::LineOf(const Operation& operation, bool kernel) noexcept {
  constexpr unsigned kTidShift = 16;
  constexpr unsigned kOpcodeShift = 1;
  return (std::uint64_t{operation.tid} << kTidShift) |
         (std::uint64_t{operation.opcode} << kOpcodeShift) | (kernel ? 1U : 0U);
}

void OperationPairs::Add(std::uint64_t line, const Event& event) {
  std::deque<Event>& events = lines_[line];
  auto at = events.end();
  while (at != events.begin() && std::prev(at)->time > event.time) {
    --at;
  }
  events.insert(at, event);
  arrived_.push_back({.time = event.time, .line = line});
}

std::optional<OperationPairs::Alike> OperationPairs::AllAlike(std::uint64_t line,
                                                              const Range& range) const {
  const auto known = lines_.find(line);
  if (known == lines_.end()) {
    return std::nullopt;
  }
  const std::deque<Event>& events = known->second;
  Alike alike;
  for (auto at = std::ranges::lower_bound(events, range.from, {}, &Event::time);
       at != events.end() && at->time <= range.to; ++at) {
    alike.first = alike.first == nullptr ? &*at : alike.first;
    alike.last = &*at;
    if (at->key != alike.first->key || ++alike.count > kMostInReach) {
      return std::nullopt;
    }
  }
  return alike.count != 0 ? std::optional(alike) : std::nullopt;
}

std::optional<OperationPairs::Answer> OperationPairs::BlockOf(const Operation& operation) const {
  const std::optional<Alike> kernel = AllAlike(
      LineOf(operation, true), {.from = operation.time - reach_, .to = operation.time + reach_});
  if (!kernel) {
    return std::nullopt;
  }
  const std::optional<Alike> manifest =
      AllAlike(LineOf(operation, false),
               {.from = kernel->first->time - reach_, .to = kernel->last->time + reach_});
  if (!manifest || (kernel->count > 1 && manifest->count == 1)) {
    return std::nullopt;
  }
  return Answer{.block = kernel->first->key, .several = manifest->count > 1};
}

void OperationPairs::Prune(std::int64_t time) {
  // An operation asked for reaches its kernel event, and that one an operation again.
  const std::int64_t keep = time - span();
  for (; !arrived_.empty() && arrived_.front().time < keep; arrived_.pop_front()) {
    const auto line = lines_.find(arrived_.front().line);
    if (line == lines_.end()) {
      continue;
    }
    std::deque<Event>& events = line->second;
    while (!events.empty() && events.front().time < keep) {
      events.pop_front();
    }
    if (events.empty()) {
      lines_.erase(line);
    }
  }
}

void OperationPairs::Clear() {
  lines_ = {};
  arrived_ = {};
}

std::size_t OperationPairs::RetainedBytes() const noexcept {
  constexpr std::size_t kLine = 640;  // A deque's first block, its map and the table's node.
  return (lines_.size() * kLine) + (arrived_.size() * (sizeof(Event) + sizeof(Arrival)));
}

}  // namespace qi::capture::detail
