#include "facts_cache.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>

#include "qi/enrich/verdict.h"

namespace qi::enrich::detail {

std::size_t FactsCache::Hash::operator()(const paths::FileIdentity& file) const noexcept {
  constexpr std::size_t kFactor = 31;
  std::size_t hash = std::hash<std::uint64_t>()(file.volume_serial);
  for (const std::uint8_t part : file.file_id) {
    hash = (hash * kFactor) + part;
  }
  return (hash * kFactor) + std::hash<std::uint64_t>()(file.last_write);
}

FileFacts FactsCache::Find(const paths::FileIdentity& file, const Wanted& wanted) {
  FileFacts facts;
  const auto found = by_file_.find(file);
  if (found == by_file_.end()) {
    return facts;
  }
  entries_.splice(entries_.begin(), entries_, found->second);
  const Entry& entry = *found->second;
  if (wanted.signature) {
    const bool online = wanted.mode == native::RevocationMode::kOnline;
    facts.signature = online || entry.online ? entry.online : entry.cache_only;
  }
  if (wanted.version && entry.version) {
    facts.version = *entry.version;
  }
  if (wanted.packed && entry.packed) {
    facts.packed = *entry.packed;
  }
  return facts;
}

void FactsCache::Keep(const paths::FileIdentity& file, const FileFacts& facts) {
  const bool signature = facts.signature && CanKeep(*facts.signature);
  const bool version = facts.version && facts.version->has_value();
  const bool packed = facts.packed && facts.packed->has_value();
  if (!signature && !version && !packed) {
    return;
  }
  auto found = by_file_.find(file);
  if (found == by_file_.end()) {
    entries_.push_front({.file = file});
    found = by_file_.emplace(file, entries_.begin()).first;
  }
  Entry& entry = *found->second;
  if (signature) {
    (facts.signature->mode == native::RevocationMode::kOnline ? entry.online : entry.cache_only) =
        facts.signature;
  }
  if (version) {
    entry.version = **facts.version;
  }
  if (packed) {
    entry.packed = **facts.packed;
  }
  if (entries_.size() > capacity_) {
    by_file_.erase(entries_.back().file);
    entries_.pop_back();
  }
}

}  // namespace qi::enrich::detail
