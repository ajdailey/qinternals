#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "qi/capture/event.h"
#include "qi/capture/hash_index.h"
#include "qi/capture/raw_record.h"
#include "qi/capture/record_channel.h"

namespace qi::capture::detail {

// The merge's order: time, then the kernel session's records first, then the order each channel
// delivered. It does not depend on how the two channels' arrivals interleave.
struct MergeOrder {
  std::int64_t time = 0;
  Channel channel = Channel::kKernel;
  std::uint64_t sequence = 0;

  friend auto operator<=>(const MergeOrder&, const MergeOrder&) = default;
};

inline constexpr std::uint32_t kNoSlot = ~std::uint32_t{0};

// A record held in the window.
struct HeldRecord {
  RawRecord record;
  std::vector<std::byte> bytes;  // Its parts, one after another.
  // What a joined record adds to it: a rename, link or delete path, or a whole command line.
  std::unique_ptr<std::wstring> joined;
  std::uint32_t previous = kNoSlot;  // Its chain, in merge order.
  std::uint32_t next = kNoSlot;
  Channel channel = Channel::kKernel;
  Operation joined_from = Operation::kNone;
  bool late = false;  // Older than a record already taken when it arrived.
  bool used = false;  // Joined to an earlier record: it has no row or effect of its own.

  [[nodiscard]] MergeOrder Order() const noexcept {
    return {.time = record.time, .channel = channel, .sequence = record.sequence};
  }
  [[nodiscard]] std::span<const std::byte> Bytes(Part part) const;
};

// The records of both channels held until their time leaves the reorder window, given out in
// MergeOrder. Records that belong together are chained in that order: an IRP's operations,
// completions and paths, and a process's start and exit records by PID. Not thread-safe.
class ReorderWindow {
 public:
  // Copies the record in; its slot stays valid until Release.
  std::uint32_t Add(Channel channel, const RawRecord& record, const PartReader& parts);
  // The first record in order, or kNoSlot.
  [[nodiscard]] std::uint32_t First() const;
  // First's record leaves the order and stays in its slot and its chain.
  void TakeFirst();
  // Frees a taken record's slot.
  void Release(std::uint32_t slot);

  [[nodiscard]] HeldRecord& At(std::uint32_t slot) { return slots_.at(slot); }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] std::size_t bytes() const noexcept { return bytes_; }

 private:
  struct Entry {
    MergeOrder order;
    std::uint32_t slot = kNoSlot;
  };

  [[nodiscard]] static std::uint64_t ChainOf(const RawRecord& record) noexcept;
  void Link(std::uint32_t slot);
  void Unlink(std::uint32_t slot);
  // Where First stands: a run's front, or the heap.
  [[nodiscard]] std::size_t FirstSource() const;

  std::deque<HeldRecord> slots_;
  std::vector<std::uint32_t> free_;
  // A channel's records that arrived in order, and a min-heap of the others.
  std::array<std::deque<Entry>, kChannels> runs_;
  std::vector<Entry> heap_;
  HashIndex<std::uint64_t> chains_;  // Each chain's last slot.
  std::optional<MergeOrder> taken_;  // The latest order given out.
  std::size_t size_ = 0;
  std::size_t bytes_ = 0;
};

}  // namespace qi::capture::detail
