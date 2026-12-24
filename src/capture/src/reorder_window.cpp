#include "reorder_window.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "qi/etw/classic_events.h"

namespace qi::capture::detail {
namespace {

// The heap keeps room for this many entries; past it, room for more than four times its entries is
// given back.
constexpr std::size_t kKeptHeap = 4096;
constexpr std::size_t kSparse = 4;
constexpr std::uint64_t kNoChain = 0;

// Kernel addresses are aligned, so these chains and an IRP's never share an id.
[[nodiscard]] constexpr std::uint64_t KeyChain(std::uint64_t key) noexcept {
  return key != 0 ? key + 1 : kNoChain;
}
[[nodiscard]] constexpr std::uint64_t ObjectChain(std::uint64_t object) noexcept {
  return object != 0 ? object + 2 : kNoChain;
}

[[nodiscard]] bool IsChange(const RawRecord& record) noexcept {
  return record.operation == Operation::kKernelFileCreate ||
         (record.operation == Operation::kKernelFileOperation &&
          record.info == etw::file_io::kClose);
}

// Moves the match id in front of the record's stack to its field. Returns the bytes taken out.
[[nodiscard]] std::size_t TakeStackMatch(HeldRecord& held) {
  std::uint32_t& size = held.record.part_size.at(PartIndex(Part::kStack));
  if (size < sizeof(held.stack_match)) {
    return 0;
  }
  const auto stack = held.bytes.end() - static_cast<std::ptrdiff_t>(size);
  std::memcpy(&held.stack_match, std::to_address(stack), sizeof(held.stack_match));
  held.bytes.erase(stack, stack + sizeof(held.stack_match));
  size -= sizeof(held.stack_match);
  return sizeof(held.stack_match);
}

}  // namespace

std::span<const std::byte> HeldRecord::Bytes(Part part) const {
  std::size_t offset = 0;
  for (std::size_t i = 0; i < PartIndex(part); ++i) {
    offset += record.part_size.at(i);
  }
  return std::span(bytes).subspan(offset, record.part_size.at(PartIndex(part)));
}

std::uint64_t ReorderWindow::ChainOf(const RawRecord& record) noexcept {
  // An IRP is a kernel address, so a PID, plus one for PID 0, never equals one.
  switch (record.operation) {
    case Operation::kProcessStart:
    case Operation::kProcessStop:
    case Operation::kKernelProcessStart:
      return std::uint64_t{record.pid} + 1;
    case Operation::kMapFile:
    case Operation::kUnmapFile:
      return KeyChain(record.key);
    case Operation::kKernelFileName:
    case Operation::kKernelFileNameDelete:
      return KeyChain(record.object);
    case Operation::kKernelFileCreate:
    case Operation::kKernelFileOperation:
      return IsChange(record) ? ObjectChain(record.object) : KeyChain(record.key);
    default:
      return record.source == Source::kFile ? record.irp : kNoChain;
  }
}

std::uint32_t ReorderWindow::Add(Channel channel, const RawRecord& record,
                                 const PartReader& parts) {
  const std::uint32_t slot = slots_.Acquire();
  HeldRecord& held = slots_.At(slot);
  held.record = record;
  held.channel = channel;
  std::size_t size = 0;
  for (const std::uint32_t part : record.part_size) {
    size += part;
  }
  held.bytes.resize(size);
  std::size_t offset = 0;
  for (const Part part : {Part::kName, Part::kDetail, Part::kStack}) {
    if (const std::size_t length = parts.Size(part); length != 0) {
      parts.CopyTo(part, std::span(held.bytes).subspan(offset, length));
      offset += length;
    }
  }
  if ((record.flags & record_flag::kStackMatch) != 0) {
    size -= TakeStackMatch(held);
  }
  const auto from = static_cast<std::size_t>(channel);
  gaps_.at(from) += record.dropped_before != 0 ? 1U : 0U;
  held.gap = gaps_.at(from);
  held_gaps_ += record.dropped_before != 0 ? 1U : 0U;
  const Entry entry{.order = held.Order(), .slot = slot};
  held.late = taken_ && entry.order < *taken_;
  Run& run = runs_.at(from);
  if (run.first == kNoSlot) {
    run = {.first = slot, .last = slot};
  } else if (slots_.At(run.last).Order() < entry.order) {
    slots_.At(run.last).queued = slot;
    run.last = slot;
  } else {
    heap_.push_back(entry);
    std::ranges::push_heap(heap_, std::ranges::greater{}, &Entry::order);
  }
  Link(slot);
  ++size_;
  bytes_ += size;
  return slot;
}

std::size_t ReorderWindow::FirstSource() const {
  std::size_t first = kChannels + 1;
  std::optional<MergeOrder> lowest;
  for (std::size_t i = 0; i < kChannels; ++i) {
    if (const std::uint32_t slot = runs_.at(i).first; slot != kNoSlot) {
      const MergeOrder order = slots_.At(slot).Order();
      if (!lowest || order < *lowest) {
        first = i;
        lowest = order;
      }
    }
  }
  return !heap_.empty() && (!lowest || heap_.front().order < *lowest) ? kChannels : first;
}

std::uint32_t ReorderWindow::First() const {
  const std::size_t source = FirstSource();
  if (source < kChannels) {
    return runs_.at(source).first;
  }
  return source == kChannels ? heap_.front().slot : kNoSlot;
}

void ReorderWindow::TakeFirst() {
  const std::size_t source = FirstSource();
  std::uint32_t slot = kNoSlot;
  if (source < kChannels) {
    slot = runs_.at(source).first;
    runs_.at(source).first = slots_.At(slot).queued;
  } else if (source == kChannels) {
    std::ranges::pop_heap(heap_, std::ranges::greater{}, &Entry::order);
    slot = heap_.back().slot;
    heap_.pop_back();
    if (heap_.capacity() > kKeptHeap && heap_.size() * kSparse < heap_.capacity()) {
      heap_.shrink_to_fit();
    }
  } else {
    return;
  }
  const MergeOrder order = slots_.At(slot).Order();
  taken_ = taken_ ? std::max(*taken_, order) : order;
}

void ReorderWindow::Release(std::uint32_t slot) {
  Unlink(slot);
  if (const std::uint64_t match = slots_.At(slot).stack_match;
      match != 0 && stacks_.Find(match) == slot) {
    stacks_.Erase(match);
  }
  bytes_ -= slots_.At(slot).TextBytes();
  held_gaps_ -= slots_.At(slot).record.dropped_before != 0 ? 1U : 0U;
  slots_.Release(slot);
  --size_;
}

void ReorderWindow::SetJoined(HeldRecord& held, std::wstring text) {
  bytes_ -= held.TextBytes();
  held.joined = std::make_unique<const std::wstring>(std::move(text));
  bytes_ += held.TextBytes();
}

void ReorderWindow::JoinStacks(std::uint32_t slot) {
  const std::uint64_t match = slots_.At(slot).stack_match;
  if (match == 0) {
    return;
  }
  const std::optional<std::uint32_t> other = stacks_.Find(match);
  const auto is_user = [this](std::uint32_t at) {
    return slots_.At(at).record.operation == Operation::kUserStack;
  };
  if (!other || is_user(*other) == is_user(slot)) {
    stacks_.Set(match, slot);
    return;
  }
  stacks_.Erase(match);
  HeldRecord& user = slots_.At(is_user(slot) ? slot : *other);
  HeldRecord& kernel = slots_.At(is_user(slot) ? *other : slot);
  const std::span<const std::byte> added = user.Bytes(Part::kStack);
  // The stack is the last part.
  kernel.bytes.insert(kernel.bytes.end(), added.begin(), added.end());
  kernel.record.part_size.at(PartIndex(Part::kStack)) += static_cast<std::uint32_t>(added.size());
  user.bytes = std::vector<std::byte>();
  user.record.part_size.at(PartIndex(Part::kStack)) = 0;
  user.used = true;
  user.stack_match = 0;
  kernel.stack_match = 0;
}

std::uint32_t ReorderWindow::FirstChange(std::uint64_t object) const {
  return changes_.Find(ObjectChain(object)).value_or(kNoSlot);
}

void ReorderWindow::Link(std::uint32_t slot) {
  HeldRecord& held = slots_.At(slot);
  const std::uint64_t chain = ChainOf(held.record);
  if (chain == kNoChain) {
    return;
  }
  // Records of one chain arrive in order but for a few, so the place is near the end.
  std::uint32_t before = chains_.Find(chain).value_or(kNoSlot);
  std::uint32_t after = kNoSlot;
  while (before != kNoSlot && held.Order() < slots_.At(before).Order()) {
    after = before;
    before = slots_.At(before).previous;
  }
  held.previous = before;
  held.next = after;
  if (before != kNoSlot) {
    slots_.At(before).next = slot;
  } else if (IsChange(held.record)) {
    changes_.Set(chain, slot);
  }
  if (after != kNoSlot) {
    slots_.At(after).previous = slot;
  } else {
    chains_.Set(chain, slot);
  }
}

void ReorderWindow::Unlink(std::uint32_t slot) {
  HeldRecord& held = slots_.At(slot);
  const std::uint64_t chain = ChainOf(held.record);
  if (chain == kNoChain) {
    return;
  }
  if (held.previous != kNoSlot) {
    slots_.At(held.previous).next = held.next;
  } else if (IsChange(held.record)) {
    if (held.next != kNoSlot) {
      changes_.Set(chain, held.next);
    } else {
      changes_.Erase(chain);
    }
  }
  if (held.next != kNoSlot) {
    slots_.At(held.next).previous = held.previous;
  } else if (held.previous != kNoSlot) {
    chains_.Set(chain, held.previous);
  } else {
    chains_.Erase(chain);
  }
  held.previous = kNoSlot;
  held.next = kNoSlot;
}

}  // namespace qi::capture::detail
