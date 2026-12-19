// FactsCache: the key, the bound, and the two revocation modes side by side.

#include "facts_cache.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <expected>
#include <optional>

#include "enricher_fakes.h"
#include "qi/common/error.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/values.h"
#include "qi/paths/file_identity.h"

namespace qi::enrich::detail {
namespace {

using native::RevocationMode;

constexpr Wanted kCacheOnly{.signature = true, .version = true, .mode = RevocationMode::kCacheOnly};
constexpr Wanted kOnline{.signature = true, .version = false, .mode = RevocationMode::kOnline};

[[nodiscard]] paths::FileIdentity FileOf(std::uint64_t last_write) {
  return {.volume_serial = 1, .file_id = {}, .last_write = last_write, .size = 1};
}

[[nodiscard]] FileFacts FactsOf(Verdict verdict, RevocationMode mode) {
  return {.signature = Signature{.verdict = verdict, .mode = mode}, .version = {}};
}

TEST(FactsCacheTest, TheFileUsedLongestAgoMakesRoom) {
  FactsCache cache(2);
  cache.Keep(FileOf(1), FactsOf(Verdict::kVerified, RevocationMode::kCacheOnly));
  cache.Keep(FileOf(2), FactsOf(Verdict::kUnsigned, RevocationMode::kCacheOnly));
  EXPECT_TRUE(cache.Find(FileOf(1), kCacheOnly).signature);
  cache.Keep(FileOf(3), FactsOf(Verdict::kUnsigned, RevocationMode::kCacheOnly));
  EXPECT_EQ(cache.size(), 2U);
  EXPECT_TRUE(cache.Find(FileOf(1), kCacheOnly).signature);
  EXPECT_FALSE(cache.Find(FileOf(2), kCacheOnly).signature);
  EXPECT_TRUE(cache.Find(FileOf(3), kCacheOnly).signature);
  EXPECT_FALSE(cache.Find(FileOf(4), kCacheOnly).signature);
}

// A file patched at the same size with its last write time set back.
TEST(FactsCacheTest, AnotherChangeTimeIsAnotherContent) {
  FactsCache cache(1);
  cache.Keep(FileOf(1), FactsOf(Verdict::kVerified, RevocationMode::kCacheOnly));
  paths::FileIdentity patched = FileOf(1);
  ++patched.change_time;
  EXPECT_FALSE(cache.Find(patched, kCacheOnly).signature);
}

TEST(FactsCacheTest, AnOnlineVerdictAnswersBothModes) {
  FactsCache cache(1);
  cache.Keep(FileOf(1), FactsOf(Verdict::kRevocationUnknown, RevocationMode::kCacheOnly));
  EXPECT_FALSE(cache.Find(FileOf(1), kOnline).signature);
  cache.Keep(FileOf(1), FactsOf(Verdict::kVerified, RevocationMode::kOnline));
  EXPECT_EQ(test::SignatureIn(cache.Find(FileOf(1), kCacheOnly)).verdict, Verdict::kVerified);
  EXPECT_EQ(cache.size(), 1U);
}

TEST(FactsCacheTest, KeepsTheVersionBesideAVerdictThatIsNotKept) {
  FactsCache cache(1);
  FileFacts facts = FactsOf(Verdict::kRevocationUnknown, RevocationMode::kOnline);
  facts.version = VersionFacts{.company = L"Mock Company"};
  cache.Keep(FileOf(1), facts);
  const FileFacts found = cache.Find(FileOf(1), kCacheOnly);
  EXPECT_FALSE(found.signature);
  EXPECT_EQ(test::VersionIn(found).company, L"Mock Company");
  EXPECT_FALSE(cache.Find(FileOf(1), kOnline).version) << "not asked for";
}

// The packer sign is kept, and so is that there is none.
TEST(FactsCacheTest, KeepsThePackerSignAndItsAbsence) {
  constexpr Wanted kPacked{.packed = true};
  FactsCache cache(2);
  FileFacts facts;
  facts.packed = std::optional(PackedSign{.section = L"UPX0"});
  cache.Keep(FileOf(1), facts);
  facts.packed = std::optional<PackedSign>();
  cache.Keep(FileOf(2), facts);
  using Sign = std::optional<PackedSign>;
  EXPECT_EQ(cache.Find(FileOf(1), kPacked).packed, Result<Sign>(PackedSign{.section = L"UPX0"}));
  EXPECT_EQ(cache.Find(FileOf(2), kPacked).packed, Result<Sign>(Sign()));
  EXPECT_FALSE(cache.Find(FileOf(1), kOnline).packed) << "not asked for";
}

TEST(FactsCacheTest, KeepsNoFailure) {
  FactsCache cache(1);
  FileFacts facts = FactsOf(Verdict::kUnreadable, RevocationMode::kCacheOnly);
  facts.version = std::unexpected(Error::Win32(1, L"mock read"));
  facts.packed = std::unexpected(Error::Win32(1, L"mock read"));
  cache.Keep(FileOf(1), facts);
  EXPECT_EQ(cache.size(), 0U);
}

}  // namespace
}  // namespace qi::enrich::detail
