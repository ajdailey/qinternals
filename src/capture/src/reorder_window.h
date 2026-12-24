#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "qi/capture/event.h"
#include "qi/capture/hash_index.h"
#include "qi/capture/raw_record.h"
#include "qi/capture/record_channel.h"
#include "slot_pool.h"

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
  // What a joined record or a read adds to it (SetJoined): a rename, link or delete path, or a
  // whole command line, with the create time of the process that was read.
  std::unique_ptr<const std::wstring> joined;
  std::uint64_t joined_create_time = 0;
  std::uint32_t previous = kNoSlot;  // Its chain, in merge order.
  std::uint32_t next = kNoSlot;
  std::uint32_t queued = kNoSlot;  // The record after it in its channel's run.
  std::uint32_t gap = 0;           // Its channel's gaps before it: a join ends where this changes.
  Channel channel = Channel::kKernel;
  Operation joined_from = Operation::kNone;
  bool late = false;  // Older than a record already taken when it arrived.
  bool used = false;  // Joined to an earlier record: it has no row or effect of its own.
  bool cut = false;   // Its command line is cut, and the whole one not read yet.
  std::uint64_t stack_match = 0;  // The other part of its stack has this id and has not come.

  [[nodiscard]] MergeOrder Order() const noexcept {
    return {.time = record.time, .channel = channel, .sequence = record.sequence};
  }
  [[nodiscard]] std::span<const std::byte> Bytes(Part part) const;
  // Its parts and joined text.
  [[nodiscard]] std::size_t TextBytes() const noexcept {
    return bytes.size() + (joined ? joined->size() * sizeof(wchar_t) : 0);
  }
};

// The records of both channels held until their time leaves the reorder window, given out in
// MergeOrder. Records that belong together are chained in that order: an IRP's operations,
// completions and paths; a process's start and exit records by PID; and of the kernel session, a
// file key's maps, names and operations, and a file object's changes (creates and closes). After a
// burst the slots are given back while records stay held (SlotPool). Not thread-safe.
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
  void SetJoined(HeldRecord& held, std::wstring text);
  // Puts the two parts of a stack together, when `slot` has one and the other is held: the user
  // part's addresses go behind the kernel part's, and its record is used.
  void JoinStacks(std::uint32_t slot);
  // The file object's first held change, or kNoSlot.
  [[nodiscard]] std::uint32_t FirstChange(std::uint64_t object) const;
  // Whether either channel dropped records right before one that is held.
  [[nodiscard]] bool HoldsGap() const noexcept { return held_gaps_ != 0; }

  [[nodiscard]] HeldRecord& At(std::uint32_t slot) { return slots_.At(slot); }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  // The held records' parts and joined texts.
  [[nodiscard]] std::size_t bytes() const noexcept { return bytes_; }
  [[nodiscard]] std::size_t RetainedBytes() const noexcept {
    return slots_.RetainedBytes() + bytes_ + (heap_.capacity() * sizeof(Entry)) +
           chains_.RetainedBytes() + changes_.RetainedBytes() + stacks_.RetainedBytes();
  }

 private:
  struct Entry {
    MergeOrder order;
    std::uint32_t slot = kNoSlot;
  };

  // A channel's records that arrived in order, linked by `queued`.
  struct Run {
    std::uint32_t first = kNoSlot;
    std::uint32_t last = kNoSlot;
  };

  [[nodiscard]] static std::uint64_t ChainOf(const RawRecord& record) noexcept;
  void Link(std::uint32_t slot);
  void Unlink(std::uint32_t slot);
  // Where First stands: a run's front, or the heap.
  [[nodiscard]] std::size_t FirstSource() const;

  SlotPool<HeldRecord> slots_;
  std::array<Run, kChannels> runs_;
  std::vector<Entry> heap_;                      // The records of no run, the first on top.
  std::array<std::uint32_t, kChannels> gaps_{};  // Gaps met so far.
  HashIndex<std::uint64_t> chains_;              // Each chain's last slot.
  HashIndex<std::uint64_t> changes_;             // The first slot of each file object's chain.
  HashIndex<std::uint64_t> stacks_;              // By stack_match, the parts not joined.
  std::optional<MergeOrder> taken_;              // The latest order given out.
  std::size_t size_ = 0;
  std::size_t bytes_ = 0;
  std::size_t held_gaps_ = 0;  // Held records with dropped_before.
};

}  // namespace qi::capture::detail
