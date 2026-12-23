#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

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

// Names by kernel address (a file object, file key, key object or key control block), with the time
// each was learned. Bounded by entries and by text: past either, the entry unused longest is
// evicted and counted. Records come in time order but for late ones: Set replaces an older name
// only, and Erase keeps a newer one. Not thread-safe.
class NameTable {
 public:
  struct Found {
    Name name;
    std::int64_t time = kBeforeCapture;
  };

  explicit NameTable(const NameLimits& limits) : limits_(limits) {}

  // An empty name or a zero address sets nothing.
  void Set(std::uint64_t address, Name name, std::int64_t time);
  void Erase(std::uint64_t address, std::int64_t time);
  // The entry counts as used; a null name when there is none.
  [[nodiscard]] Found Find(std::uint64_t address);

  [[nodiscard]] std::size_t size() const noexcept { return index_.size(); }
  [[nodiscard]] std::uint64_t evicted() const noexcept { return evicted_; }
  // The entries, the index and each entry's text, counted per entry although entries share texts.
  [[nodiscard]] std::size_t RetainedBytes() const noexcept;

 private:
  static constexpr std::uint32_t kNone = ~std::uint32_t{0};

  // A list through the entries, most recently used first; free entries are chained by `next`.
  struct Entry {
    std::uint64_t address = 0;
    std::int64_t time = 0;
    Name name;
    std::uint32_t previous = kNone;
    std::uint32_t next = kNone;
  };

  [[nodiscard]] static std::size_t TextBytes(const Name& name) noexcept {
    return name->size() * sizeof(wchar_t);
  }
  // `at` when its name is not newer than `time`.
  [[nodiscard]] std::optional<std::uint32_t> NotAfter(std::optional<std::uint32_t> at,
                                                      std::int64_t time) const;
  void Unlink(std::uint32_t at);
  void LinkFirst(std::uint32_t at);
  void Remove(std::uint32_t at);

  NameLimits limits_;
  HashIndex<std::uint64_t> index_;
  std::vector<Entry> entries_;
  std::uint32_t first_ = kNone;
  std::uint32_t last_ = kNone;
  std::uint32_t free_ = kNone;
  std::size_t text_bytes_ = 0;
  std::uint64_t evicted_ = 0;
};

}  // namespace qi::capture::detail
