#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>

#include "file_renames.h"

namespace qi::capture::detail {

// The renames whose completion was lost, one per file key, until the key's next name event tells
// whether each happened. Bounded: past kMost the oldest goes, counted. Not thread-safe.
class UnconfirmedRenames {
 public:
  static constexpr std::size_t kMost = 256;

  // In place of the key's earlier one.
  void Add(FileRename rename);
  // The key's, or null.
  [[nodiscard]] const FileRename* Find(std::uint64_t key) const;
  // The key's, which leaves the list.
  [[nodiscard]] std::optional<FileRename> Take(std::uint64_t key);
  void Erase(std::uint64_t key) { static_cast<void>(Take(key)); }

  [[nodiscard]] std::uint64_t evicted() const noexcept { return evicted_; }
  [[nodiscard]] std::size_t RetainedBytes() const noexcept;

 private:
  std::deque<FileRename> renames_;  // The oldest first.
  std::uint64_t evicted_ = 0;
};

}  // namespace qi::capture::detail
