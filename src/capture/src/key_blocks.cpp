#include "key_blocks.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container_processes.h"
#include "event_names.h"
#include "operation_pairs.h"
#include "qi/capture/key_block_names.h"
#include "qi/capture/raw_record.h"
#include "record_text.h"
#include "registry_records.h"
#include "reorder_window.h"

namespace qi::capture::detail {
namespace {

[[nodiscard]] bool Opens(const RawRecord& record) noexcept {
  return record.operation == Operation::kRegCreateKey || record.operation == Operation::kRegOpenKey;
}

[[nodiscard]] OperationPairs::Operation OperationOf(const RawRecord& record,
                                                    std::uint8_t opcode) noexcept {
  return {.time = record.time, .tid = record.tid, .opcode = opcode};
}

// Whether `path` is the host's name of a key: what a process in a container asks for.
[[nodiscard]] bool IsHostKey(std::wstring_view path) {
  return IsWholeKey(path) && !IsContainerKey(path);
}

}  // namespace

bool IsBlockRecord(Operation operation) noexcept {
  return operation == Operation::kKcbName || operation == Operation::kKcbNameDelete ||
         operation == Operation::kKcbOperation;
}

KeyBlocks::KeyBlocks(const Options& options)
    : window_(options.window),
      most_objects_(options.most_objects),
      pairs_(options.frequency),
      blocks_(options.names, pairs_.reach(), options.awaits_rundown) {}

void KeyBlocks::ArrivedBlock(const RawRecord& record, std::wstring name) {
  newest_ = std::max(newest_, record.time);
  switch (record.operation) {
    case Operation::kKcbName:
      blocks_.Created({.block = record.object, .time = record.time}, std::move(name));
      return;
    case Operation::kKcbNameDelete:
      blocks_.Deleted({.block = record.object, .time = record.time});
      return;
    default:
      break;
  }
  if (record.object != 0) {
    pairs_.AddKernel(OperationOf(record, static_cast<std::uint8_t>(record.info)), record.object);
    if (pairs_.Full()) {
      StartOver();
    }
  }
}

void KeyBlocks::Arrived(Channel channel, HeldRecord& held) {
  const RawRecord& record = held.record;
  newest_ = std::max(newest_, record.time);
  if (record.dropped_before != 0) {
    // Those dropped can be newer than the record behind them, by what a buffer comes late at most.
    Restart(channel, newest_ + window_);
  }
  if (record.source != Source::kRegistry) {
    return;
  }
  const std::uint8_t opcode = ClassicOpcode(record.operation);
  if (ChangesKey(record)) {
    Changed(held);
  }
  // An open by a whole name has no base: its kernel event has another key's block.
  const bool open = Opens(record);
  const std::uint64_t object = open ? record.key : record.object;
  const bool whole = open && IsWholeKey(Utf16Text(held.Bytes(Part::kName)));
  if (opcode != 0) {
    pairs_.AddManifest(OperationOf(record, opcode), whole ? 0 : object);
  }
  if (opcode != 0 && object != 0 && !held.late && !whole) {
    uses_.push_back({.order = held.Order(),
                     .object = object,
                     .operation = OperationOf(record, opcode),
                     .open = open});
    held.key_use = first_use_ + uses_.size() - 1;
  }
  if (pairs_.Full() || objects_.size() > most_objects_) {
    StartOver();
  }
}

void KeyBlocks::Changed(const HeldRecord& held) {
  const RawRecord& record = held.record;
  if (held.late) {
    // Operations after it can have been counted for the key before it.
    if (const auto known = objects_.find(record.object); known != objects_.end()) {
      known->second.front() = StartingAt(known->second.front().from);
    }
    return;
  }
  Epochs& epochs = EpochsOf(record.object);
  const MergeOrder order = held.Order();
  Epoch* before = At(epochs, order);
  if (before == nullptr) {
    return;
  }
  if (before->evidence.last() >= order.time) {
    before->evidence = {};
    before->name.reset();
    before->named_by = 0;
  }
  Epoch next = StartingAt(order);
  if (Opens(record) && IsHostKey(Utf16Text(held.Bytes(Part::kName)))) {
    next.opener.pid = record.pid;
  }
  epochs.Insert(std::next(epochs.begin(), std::distance(&epochs.front(), before) + 1),
                std::move(next));
  ++epochs_;
}

KeyBlocks::Epochs& KeyBlocks::EpochsOf(std::uint64_t object) {
  const auto [known, added] = objects_.try_emplace(object, Epochs(1));
  epochs_ += added ? 1U : 0U;
  return known->second;
}

KeyBlocks::Epoch KeyBlocks::StartingAt(const MergeOrder& order) {
  Epoch epoch;
  epoch.from = order;
  return epoch;
}

KeyBlocks::Epoch* KeyBlocks::At(Epochs& epochs, const MergeOrder& order) {
  // The record that begins an epoch belongs to the one before it: a close still has its key.
  const auto next = std::ranges::lower_bound(epochs, order, {}, &Epoch::from);
  return next == epochs.begin() ? nullptr : &*std::prev(next);
}

void KeyBlocks::Resolve(Epoch& epoch) const {
  const std::optional<KeyEvidence::Block> block = epoch.evidence.Certain();
  if (block && epoch.name && epoch.named_by == block->address) {
    return;
  }
  epoch.name.reset();
  if (!block) {
    return;
  }
  if (const std::optional<BlockNames::Life> life =
          blocks_.At({.block = block->address, .time = block->time})) {
    epoch.name = life->name;
    epoch.created = life->created;
    epoch.named_by = block->address;
  }
}

void KeyBlocks::Pair(Use& use, ContainerProcesses& containers) {
  if (use.paired || use.order.time < from_) {
    return;
  }
  const std::optional<OperationPairs::Answer> answer = pairs_.BlockOf(use.operation);
  if (!answer) {
    return;
  }
  use.paired = true;
  Epochs& epochs = EpochsOf(use.object);
  Epoch* epoch = At(epochs, use.order);
  if (epoch == nullptr) {
    return;
  }
  const std::int64_t span = answer->several ? pairs_.span() : 0;
  if (span != 0) {
    // One of the operations alike can be on another key that had the address.
    const Epoch* next = epoch == &*std::prev(epochs.end()) ? nullptr : std::next(epoch);
    if (epoch->from.time >= use.order.time - span ||
        (next != nullptr && next->from.time <= use.order.time + span)) {
      return;
    }
  }
  epoch->evidence.Add(use.open, {.address = answer->block, .time = use.order.time}, span);
  if (epoch->evidence.TwoBlocks()) {
    counts_.two_blocks += epoch->counted ? 0U : 1U;
    epoch->counted = true;
    return;
  }
  Resolve(*epoch);
  if (epoch->name && epoch->opener.pid != 0 && IsContainerKey(*epoch->name)) {
    use.container_pid = epoch->opener.pid;
    containers.Expect(use.container_pid);
  }
}

void KeyBlocks::LookAhead(std::int64_t now, ContainerProcesses& containers) {
  const std::int64_t until = now - (window_ / kSettle);
  ahead_ = std::max(ahead_, first_use_);
  for (; ahead_ < first_use_ + uses_.size(); ++ahead_) {
    Use& use = uses_.at(ahead_ - first_use_);
    if (use.order.time > until) {
      return;
    }
    if (!use.taken) {
      Pair(use, containers);
    }
  }
}

void KeyBlocks::LookAheadToEnd(ContainerProcesses& containers) {
  LookAhead(std::numeric_limits<std::int64_t>::max(), containers);
}

void KeyBlocks::Restart(Channel channel, std::int64_t time) {
  from_ = std::max(from_, time);
  if (channel == Channel::kKernel) {
    blocks_.Restart(time);
  } else {
    objects_ = {};
    epochs_ = 0;
    names_from_ = std::max(names_from_, time);
  }
}

void KeyBlocks::StartOver() {
  ++counts_.dropped;
  pairs_.Clear();
  Restart(Channel::kManifest, newest_ + window_);
}

void KeyBlocks::SetRundown(const KeyBlockNames& read, bool certain) {
  counts_.rundown = blocks_.SetRundown(certain ? read.names : std::vector<KeyBlockName>());
}

KeyBlocks::Use* KeyBlocks::UseOf(const HeldRecord& held) {
  return held.key_use >= first_use_ && held.key_use - first_use_ < uses_.size()
             ? &uses_.at(held.key_use - first_use_)
             : nullptr;
}

KeyBlocks::Answer KeyBlocks::KeyOf(const HeldRecord& held, ContainerProcesses& containers) {
  Use* use = UseOf(held);
  if (use == nullptr || use->order.time < from_) {
    return {};  // Evidence from after missing records tells nothing of the key before them.
  }
  Pair(*use, containers);
  const auto known = objects_.find(use->object);
  Epoch* epoch = known != objects_.end() ? At(known->second, use->order) : nullptr;
  if (epoch == nullptr) {
    return {};
  }
  Resolve(*epoch);
  Answer answer{.name = epoch->created <= held.record.time ? epoch->name : nullptr,
                .given = epoch->given};
  if (answer.name) {
    epoch->given = answer.name;
    answer.container = IsContainerKey(*answer.name) ? epoch->opener.id : 0;
  }
  return answer;
}

void KeyBlocks::Opened(const HeldRecord& held, std::wstring_view path, const Opener& opener) {
  const auto known = objects_.find(held.record.object);
  if (known == objects_.end()) {
    return;
  }
  const MergeOrder order = held.Order();
  const auto epoch = std::ranges::find(known->second, order, &Epoch::from);
  if (epoch != known->second.end()) {
    epoch->opener = IsHostKey(path) ? opener : Opener();
  }
}

void KeyBlocks::Taken(const HeldRecord& held, ContainerProcesses& containers) {
  if (Use* use = UseOf(held)) {
    use->taken = true;
    if (use->container_pid != 0) {
      containers.Passed(use->container_pid);
    }
    for (; !uses_.empty() && uses_.front().taken; uses_.pop_front()) {
      ++first_use_;
    }
  }
  if (held.record.source == Source::kRegistry && ChangesKey(held.record) && !held.late) {
    if (const auto known = objects_.find(held.record.object); known != objects_.end()) {
      Epochs& epochs = known->second;
      const auto begun = std::ranges::find(epochs, held.Order(), &Epoch::from);
      if (begun != epochs.end()) {
        epochs_ -= static_cast<std::size_t>(std::distance(epochs.begin(), begun));
        epochs.DropBefore(begun);
      }
      if (IsIdle(epochs)) {
        idle_.push_back({.object = held.record.object, .time = held.record.time});
      }
    }
  }
  // Until then Pair needs the time of the change.
  for (; !idle_.empty() && idle_.front().time < held.record.time - pairs_.span();
       idle_.pop_front()) {
    if (const auto known = objects_.find(idle_.front().object);
        known != objects_.end() && IsIdle(known->second)) {
      objects_.erase(known);
      --epochs_;  // An idle object has one.
    }
  }
  pairs_.Prune(held.record.time);
  blocks_.Prune(held.record.time);
}

bool KeyBlocks::IsIdle(const Epochs& epochs) noexcept {
  return epochs.size() == 1 && epochs.front().opener.id == 0 && epochs.front().evidence.empty();
}

std::size_t KeyBlocks::RetainedBytes() const noexcept {
  constexpr std::size_t kNode = 48;
  return pairs_.RetainedBytes() + blocks_.RetainedBytes() + (uses_.size() * sizeof(Use)) +
         (idle_.size() * sizeof(Change)) + (objects_.size() * (kNode + sizeof(Epochs))) +
         (epochs_ * sizeof(Epoch));
}

}  // namespace qi::capture::detail
