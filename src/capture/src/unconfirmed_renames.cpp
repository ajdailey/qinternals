#include "unconfirmed_renames.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

#include "qi/native/text.h"

namespace qi::capture::detail {

void UnconfirmedRenames::Add(FileRename rename) {
  if (rename.key == 0) {
    return;
  }
  Erase(rename.key);
  renames_.push_back({.rename = std::move(rename)});
  if (renames_.size() > kMost) {
    renames_.pop_front();
    ++evicted_;
  }
}

bool UnconfirmedRenames::TakeDelete(std::uint64_t key, std::wstring_view name) {
  const auto found = std::ranges::find(renames_, key, KeyOf);
  if (found == renames_.end() || !found->rename.from ||
      !native::EqualsIgnoringCase(*found->rename.from, name)) {
    return false;
  }
  if (std::exchange(found->deleted, true)) {
    renames_.erase(found);
    return false;
  }
  return true;
}

std::optional<FileRename> UnconfirmedRenames::Take(std::uint64_t key) {
  const auto found = std::ranges::find(renames_, key, KeyOf);
  if (found == renames_.end()) {
    return std::nullopt;
  }
  std::optional<FileRename> taken(std::move(found->rename));
  renames_.erase(found);
  return taken;
}

std::size_t UnconfirmedRenames::RetainedBytes() const noexcept {
  std::size_t bytes = renames_.size() * sizeof(Entry);
  for (const Entry& entry : renames_) {
    for (const Name& name : {entry.rename.from, entry.rename.to}) {
      bytes += name ? name->size() * sizeof(wchar_t) : 0;
    }
  }
  return bytes;
}

}  // namespace qi::capture::detail
