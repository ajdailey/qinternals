#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace qi::capture {

// A string of a StringPool; 0 is the empty string, which stands for "none".
using StringId = std::uint32_t;

// Strings one thread appends while others read, without a lock, as in AppendTable: a reader has an
// id only from a row published after the string was added. Each string is its length, then its
// characters, in a block of kBlockChars; the id is its position.
class StringPool {
 public:
  static constexpr std::size_t kBlockChars = std::size_t{1} << 17;
  // Twice what a segment of the largest default store fills, so its strings also fit in another
  // order: a loaded capture's.
  static constexpr std::size_t kMaxBlocks = 2048;
  // The longest string: a longer one is cut here. The length fits one wchar_t.
  static constexpr std::size_t kMaxChars = 0xFFFF;
  static constexpr std::size_t kBlockBytes = kBlockChars * sizeof(wchar_t);

  StringPool() = default;
  StringPool(const StringPool&) = delete;
  StringPool& operator=(const StringPool&) = delete;
  StringPool(StringPool&&) = delete;
  StringPool& operator=(StringPool&&) = delete;
  ~StringPool() = default;

  // Appender: a new string; 0 for an empty one, or when every block is full.
  [[nodiscard]] StringId Add(std::wstring_view text);
  // Any thread: the string, valid while the pool is; empty for an id the pool does not have.
  [[nodiscard]] std::wstring_view Text(StringId id) const;
  // Appender: the blocks' bytes.
  [[nodiscard]] std::size_t RetainedBytes() const noexcept { return blocks_.size() * kBlockBytes; }

 private:
  std::size_t used_ = kBlockChars;                             // Characters used in the last block.
  std::vector<std::unique_ptr<std::vector<wchar_t>>> blocks_;  // The appender's.
  std::array<std::atomic<const std::vector<wchar_t>*>, kMaxBlocks> published_{};
};

// The appender's index over one StringPool: a text added twice has one id. Not thread-safe.
class StringInterner {
 public:
  explicit StringInterner(StringPool& pool) noexcept : pool_(&pool) {}

  [[nodiscard]] StringId Intern(std::wstring_view text);
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] std::size_t RetainedBytes() const noexcept { return slots_.size() * sizeof(Slot); }

 private:
  struct Slot {
    std::uint32_t hash = 0;
    StringId id = 0;  // 0: empty.
  };
  static constexpr std::size_t kFirstSlots = 1024;

  void Grow();

  StringPool* pool_;
  std::vector<Slot> slots_;  // Open addressing; a power of two.
  std::size_t size_ = 0;
};

}  // namespace qi::capture
