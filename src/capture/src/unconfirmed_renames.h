#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string_view>

#include "file_renames.h"

namespace qi::capture::detail {

// The renames whose completion was lost, one per file key, until the key's next name event tells
// whether each happened. Bounded: past kMost the oldest goes, counted. Not thread-safe.
class UnconfirmedRenames {
 public:
  static constexpr std::size_t kMost = 256;

  struct Entry {
    FileRename rename;
    bool deleted = false;  // Its own delete of the old name has come.
  };

  // In place of the key's earlier one.
  void Add(FileRename rename);
  // Whether the delete of the key's name `name` is the rename's own: the first of its old name.
  // A second one shows that the rename failed: the file is gone, and the rename leaves the list.
  [[nodiscard]] bool TakeDelete(std::uint64_t key, std::wstring_view name);
  // The key's, which leaves the list.
  [[nodiscard]] std::optional<FileRename> Take(std::uint64_t key);
  void Erase(std::uint64_t key) { static_cast<void>(Take(key)); }

  [[nodiscard]] std::uint64_t evicted() const noexcept { return evicted_; }
  [[nodiscard]] std::size_t RetainedBytes() const noexcept;

 private:
  [[nodiscard]] static std::uint64_t KeyOf(const Entry& entry) noexcept { return entry.rename.key; }

  std::deque<Entry> renames_;  // The oldest first.
  std::uint64_t evicted_ = 0;
};

}  // namespace qi::capture::detail
