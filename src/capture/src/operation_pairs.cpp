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

void OperationPairs::Add(const Operation& operation, std::uint64_t block) {
  const std::uint64_t line = LineOf(operation, block != kNoBlock);
  std::deque<Event>& events = lines_[line];
  auto at = events.end();
  while (at != events.begin() && std::prev(at)->time > operation.time) {
    --at;
  }
  events.insert(at, {.time = operation.time, .block = block});
  arrived_.push_back({.time = operation.time, .line = line});
}

const OperationPairs::Event* OperationPairs::OnlyOne(const Operation& operation,
                                                     bool kernel) const {
  const auto line = lines_.find(LineOf(operation, kernel));
  if (line == lines_.end()) {
    return nullptr;
  }
  const std::deque<Event>& events = line->second;
  const auto near = [&](const std::deque<Event>::const_iterator& at) {
    return at != events.end() && at->time <= operation.time + reach_;
  };
  const auto first = std::ranges::lower_bound(events, operation.time - reach_, {}, &Event::time);
  return near(first) && !near(std::next(first)) ? &*first : nullptr;
}

std::optional<std::uint64_t> OperationPairs::BlockOf(const Operation& operation) const {
  const Event* kernel = OnlyOne(operation, true);
  if (kernel == nullptr) {
    return std::nullopt;
  }
  Operation back = operation;
  back.time = kernel->time;
  return OnlyOne(back, false) != nullptr ? std::optional<std::uint64_t>(kernel->block)
                                         : std::nullopt;
}

void OperationPairs::Prune(std::int64_t time) {
  // An operation asked for reaches its kernel event, and that one an operation again.
  const std::int64_t keep = time - (2 * reach_);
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
