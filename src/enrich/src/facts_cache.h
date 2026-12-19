#pragma once

#include <cstddef>
#include <list>
#include <optional>
#include <unordered_map>

#include "qi/enrich/file_facts.h"
#include "qi/native/values.h"
#include "qi/paths/file_identity.h"

namespace qi::enrich::detail {

// The facts a request asks for.
struct Wanted {
  bool signature = false;
  bool version = false;
  native::RevocationMode mode = native::RevocationMode::kCacheOnly;  // Of the signature.
  bool packed = false;

  // Whether an answer to this one answers `other`.
  [[nodiscard]] bool Covers(const Wanted& other) const noexcept {
    return (signature || !other.signature) && (version || !other.version) &&
           (packed || !other.packed) && (!other.signature || mode == other.mode);
  }
};

// The facts of at most `capacity` files, by identity: a file written or replaced has another one.
// The file used longest ago makes room. Not thread-safe.
class FactsCache {
 public:
  explicit FactsCache(std::size_t capacity) : capacity_(capacity) {}

  // Those of the wanted facts it holds. An online verdict answers a cache-only request; a
  // cache-only verdict answers no online one.
  [[nodiscard]] FileFacts Find(const paths::FileIdentity& file, const Wanted& wanted);
  // Keeps a verdict CanKeep allows, and the version and packer sign that were read.
  void Keep(const paths::FileIdentity& file, const FileFacts& facts);

  [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }

 private:
  struct Entry {
    paths::FileIdentity file;
    std::optional<Signature> online{};
    std::optional<Signature> cache_only{};
    std::optional<VersionFacts> version{};
    std::optional<std::optional<PackedSign>> packed{};
  };
  struct Hash {
    [[nodiscard]] std::size_t operator()(const paths::FileIdentity& file) const noexcept;
  };

  std::size_t capacity_;
  std::list<Entry> entries_;  // The file used last comes first.
  std::unordered_map<paths::FileIdentity, std::list<Entry>::iterator, Hash> by_file_;
};

}  // namespace qi::enrich::detail
