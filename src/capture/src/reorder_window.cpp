#include "reorder_window.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace qi::capture::detail {
namespace {

// An emptied window frees its slots past this many, so a burst's memory does not stay.
constexpr std::size_t kKeptSlots = 65536;
constexpr std::uint64_t kNoChain = 0;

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
    default:
      return record.source == Source::kFile ? record.irp : kNoChain;
  }
}

std::uint32_t ReorderWindow::Add(Channel channel, const RawRecord& record,
                                 const PartReader& parts) {
  if (free_.empty()) {
    slots_.emplace_back();
    free_.push_back(static_cast<std::uint32_t>(slots_.size() - 1));
  }
  const std::uint32_t slot = free_.back();
  HeldRecord& held = slots_.at(slot);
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
  const Entry entry{.order = held.Order(), .slot = slot};
  held.late = taken_ && entry.order < *taken_;
  std::deque<Entry>& run = runs_.at(static_cast<std::size_t>(channel));
  if (run.empty() || run.back().order < entry.order) {
    run.push_back(entry);
  } else {
    heap_.push_back(entry);
    std::ranges::push_heap(heap_, std::ranges::greater{}, &Entry::order);
  }
  free_.pop_back();
  Link(slot);
  ++size_;
  bytes_ += size;
  return slot;
}

std::size_t ReorderWindow::FirstSource() const {
  std::size_t first = kChannels + 1;
  std::optional<MergeOrder> lowest;
  for (std::size_t i = 0; i < kChannels; ++i) {
    if (!runs_.at(i).empty() && (!lowest || runs_.at(i).front().order < *lowest)) {
      first = i;
      lowest = runs_.at(i).front().order;
    }
  }
  return !heap_.empty() && (!lowest || heap_.front().order < *lowest) ? kChannels : first;
}

std::uint32_t ReorderWindow::First() const {
  const std::size_t source = FirstSource();
  if (source < kChannels) {
    return runs_.at(source).front().slot;
  }
  return source == kChannels ? heap_.front().slot : kNoSlot;
}

void ReorderWindow::TakeFirst() {
  const std::size_t source = FirstSource();
  Entry entry;
  if (source < kChannels) {
    entry = runs_.at(source).front();
    runs_.at(source).pop_front();
  } else if (source == kChannels) {
    std::ranges::pop_heap(heap_, std::ranges::greater{}, &Entry::order);
    entry = heap_.back();
    heap_.pop_back();
  } else {
    return;
  }
  taken_ = taken_ ? std::max(*taken_, entry.order) : entry.order;
}

void ReorderWindow::Release(std::uint32_t slot) {
  Unlink(slot);
  HeldRecord& held = slots_.at(slot);
  bytes_ -= held.bytes.size();
  held = HeldRecord{};
  free_.push_back(slot);
  --size_;
  if (size_ == 0 && slots_.size() > kKeptSlots) {
    slots_.clear();
    free_ = {};
    heap_ = {};
    chains_.Clear();
  }
}

void ReorderWindow::Link(std::uint32_t slot) {
  HeldRecord& held = slots_.at(slot);
  const std::uint64_t chain = ChainOf(held.record);
  if (chain == kNoChain) {
    return;
  }
  // Records of one chain arrive in order but for a few, so the place is near the end.
  std::uint32_t before = chains_.Find(chain).value_or(kNoSlot);
  std::uint32_t after = kNoSlot;
  while (before != kNoSlot && held.Order() < slots_.at(before).Order()) {
    after = before;
    before = slots_.at(before).previous;
  }
  held.previous = before;
  held.next = after;
  if (before != kNoSlot) {
    slots_.at(before).next = slot;
  }
  if (after != kNoSlot) {
    slots_.at(after).previous = slot;
  } else {
    chains_.Set(chain, slot);
  }
}

void ReorderWindow::Unlink(std::uint32_t slot) {
  HeldRecord& held = slots_.at(slot);
  const std::uint64_t chain = ChainOf(held.record);
  if (chain == kNoChain) {
    return;
  }
  if (held.previous != kNoSlot) {
    slots_.at(held.previous).next = held.next;
  }
  if (held.next != kNoSlot) {
    slots_.at(held.next).previous = held.previous;
  } else if (held.previous != kNoSlot) {
    chains_.Set(chain, held.previous);
  } else {
    chains_.Erase(chain);
  }
  held.previous = kNoSlot;
  held.next = kNoSlot;
}

}  // namespace qi::capture::detail
