#include "unconfirmed_renames.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace qi::capture::detail {

void UnconfirmedRenames::Add(FileRename rename) {
  if (rename.key == 0) {
    return;
  }
  Erase(rename.key);
  renames_.push_back(std::move(rename));
  if (renames_.size() > kMost) {
    renames_.pop_front();
    ++evicted_;
  }
}

const FileRename* UnconfirmedRenames::Find(std::uint64_t key) const {
  const auto found = std::ranges::find(renames_, key, &FileRename::key);
  return found != renames_.end() ? &*found : nullptr;
}

std::optional<FileRename> UnconfirmedRenames::Take(std::uint64_t key) {
  const auto found = std::ranges::find(renames_, key, &FileRename::key);
  if (found == renames_.end()) {
    return std::nullopt;
  }
  std::optional<FileRename> taken(std::move(*found));
  renames_.erase(found);
  return taken;
}

std::size_t UnconfirmedRenames::RetainedBytes() const noexcept {
  std::size_t bytes = renames_.size() * sizeof(FileRename);
  for (const FileRename& rename : renames_) {
    for (const Name& name : {rename.from, rename.to}) {
      bytes += name ? name->size() * sizeof(wchar_t) : 0;
    }
  }
  return bytes;
}

}  // namespace qi::capture::detail
