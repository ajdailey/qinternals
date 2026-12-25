#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "lru_slots.h"
#include "qi/capture/hash_index.h"

namespace qi::capture::detail {

using Name = std::shared_ptr<const std::wstring>;

// When a name set before the capture began was learned.
inline constexpr std::int64_t kBeforeCapture = std::numeric_limits<std::int64_t>::min();

// One table's bounds.
struct NameLimits {
  static constexpr std::size_t kEntries = 524288;
  static constexpr std::size_t kBytes = std::size_t{64} << 20;

  std::size_t entries = kEntries;
  std::size_t bytes = kBytes;  // Of the names' text.
};

// Names by kernel address (a file object, file key or key object), with the time each was
// learned. Bounded by entries and by text: past either, the entry unused longest is evicted and
// counted. Records come in time order but for late ones: Set replaces an older name
// only, and Erase keeps a newer one. Not thread-safe.
class NameTable {
 public:
  struct Found {
    Name name;
    std::int64_t time = kBeforeCapture;
    std::uint32_t opener = 0;
  };

  explicit NameTable(const NameLimits& limits) : limits_(limits) {}

  // An empty name or a zero address sets nothing. `opener`: the id of the process whose open by a
  // whole name the name rests on; 0 for another source.
  void Set(std::uint64_t address, Name name, std::int64_t time, std::uint32_t opener = 0);
  void Erase(std::uint64_t address, std::int64_t time);
  // The entry counts as used; a null name when there is none.
  [[nodiscard]] Found Find(std::uint64_t address);

  [[nodiscard]] std::size_t size() const noexcept { return index_.size(); }
  [[nodiscard]] std::uint64_t evicted() const noexcept { return evicted_; }
  // The entries, the index and each entry's text, counted per entry although entries share texts.
  [[nodiscard]] std::size_t RetainedBytes() const noexcept;

 private:
  struct Entry {
    std::uint64_t address = 0;
    std::int64_t time = 0;
    Name name;
    std::uint32_t opener = 0;
  };

  [[nodiscard]] static std::size_t TextBytes(const Name& name) noexcept {
    return name->size() * sizeof(wchar_t);
  }
  // `at` when its name is not newer than `time`.
  [[nodiscard]] std::optional<std::uint32_t> NotAfter(std::optional<std::uint32_t> at,
                                                      std::int64_t time) const;
  void Remove(std::uint32_t at);

  NameLimits limits_;
  HashIndex<std::uint64_t> index_;
  LruSlots slots_;
  std::vector<Entry> entries_;  // By slot.
  std::size_t text_bytes_ = 0;
  std::uint64_t evicted_ = 0;
};

}  // namespace qi::capture::detail
