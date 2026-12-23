#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <type_traits>
#include <vector>

namespace qi::capture {

// Rows of T one thread appends while others read, without a lock. A row never moves and never
// changes once added. A reader reaches a row only through an index the appender published after
// adding it (EventChunk's length), which orders the two. Rows live in blocks of `BlockRows`, at
// most `MaxBlocks` of them.
template <typename T, std::size_t BlockRows, std::size_t MaxBlocks>
class AppendTable {
  static_assert(std::is_trivially_copyable_v<T>);

 public:
  static constexpr std::size_t kMaxRows = BlockRows * MaxBlocks;
  static constexpr std::size_t kBlockBytes = BlockRows * sizeof(T);

  AppendTable() = default;
  AppendTable(const AppendTable&) = delete;
  AppendTable& operator=(const AppendTable&) = delete;
  AppendTable(AppendTable&&) = delete;
  AppendTable& operator=(AppendTable&&) = delete;
  ~AppendTable() = default;

  // Appender: the new row's index, or nullopt when the table is full.
  [[nodiscard]] std::optional<std::uint32_t> Add(const T& row) {
    const std::size_t block = size_ / BlockRows;
    if (block >= MaxBlocks) {
      return std::nullopt;
    }
    if (block == blocks_.size()) {
      blocks_.push_back(std::make_unique<std::vector<T>>(BlockRows));
      published_.at(block).store(blocks_.back().get(), std::memory_order_release);
    }
    blocks_.at(block)->at(size_ % BlockRows) = row;
    return static_cast<std::uint32_t>(size_++);
  }

  // Any thread: row `index`; null when no block holds it.
  [[nodiscard]] const T* Find(std::uint32_t index) const {
    const std::size_t block = index / BlockRows;
    if (block >= MaxBlocks) {
      return nullptr;
    }
    const std::vector<T>* rows = published_.at(block).load(std::memory_order_acquire);
    return rows != nullptr ? &rows->at(index % BlockRows) : nullptr;
  }

  // Appender.
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  // Appender: the blocks' bytes.
  [[nodiscard]] std::size_t RetainedBytes() const noexcept { return blocks_.size() * kBlockBytes; }

 private:
  std::size_t size_ = 0;
  std::vector<std::unique_ptr<std::vector<T>>> blocks_;  // The appender's.
  std::array<std::atomic<const std::vector<T>*>, MaxBlocks> published_{};
};

}  // namespace qi::capture
