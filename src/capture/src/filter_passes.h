#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "lru_slots.h"
#include "qi/capture/hash_index.h"
#include "qi/capture/raw_record.h"

namespace qi::capture::detail {

// Tells the first report of an operation from its repeats: every attached filter reports it in
// turn, on the operation's thread, and the routine that began the pass comes again only with the
// thread's next operation. Keeps one pass per thread; past `threads` the one unused longest goes,
// counted, and that thread's pass in progress can then give a second row. Not thread-safe.
class FilterPasses {
 public:
  explicit FilterPasses(std::size_t threads) noexcept : threads_(threads != 0 ? threads : 1) {}

  // Whether `record`, a kFilterOperation, reports an operation an earlier one did.
  [[nodiscard]] bool Repeats(const RawRecord& record);

  [[nodiscard]] std::uint64_t evicted() const noexcept { return evicted_; }
  [[nodiscard]] std::size_t RetainedBytes() const noexcept {
    return index_.RetainedBytes() + slots_.RetainedBytes() + (passes_.capacity() * sizeof(Pass));
  }

 private:
  struct Pass {
    std::uint64_t irp = 0;
    std::uint64_t object = 0;
    std::uint64_t first_routine = 0;
    std::uint32_t major = 0;
    std::uint32_t tid = 0;
  };

  std::size_t threads_;
  HashIndex<std::uint64_t> index_;  // By thread ID.
  LruSlots slots_;
  std::vector<Pass> passes_;
  std::uint64_t evicted_ = 0;
};

}  // namespace qi::capture::detail
