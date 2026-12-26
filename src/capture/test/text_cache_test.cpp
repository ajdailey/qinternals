// TextCache: its texts, its bound and what it does not keep.

#include "text_cache.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace qi::capture::detail {
namespace {

TEST(TextCacheTest, ATextIsFoundByItsNumber) {
  constexpr std::uint32_t kFar = 3000;
  TextCache cache;
  EXPECT_FALSE(cache.Find(0).has_value());
  cache.Set(1, "one");
  cache.Set(kFar, "");
  EXPECT_EQ(cache.Find(1), "one");
  EXPECT_EQ(cache.Find(kFar), "");
  EXPECT_FALSE(cache.Find(2).has_value());
  EXPECT_FALSE(cache.Find(TextCache::kMostTexts - 1).has_value());
  cache.Clear();
  EXPECT_FALSE(cache.Find(1).has_value());
}

TEST(TextCacheTest, ATextWithoutRoomClearsTheOthers) {
  constexpr std::size_t kHalf = TextCache::kBlockBytes / 2;
  const auto text = [](std::uint32_t of) {
    return std::string(kHalf, static_cast<char>('!' + of));
  };
  TextCache cache;
  std::uint32_t number = 0;
  for (; number < 2 * TextCache::kMostBlocks; ++number) {
    cache.Set(number, text(number));
  }
  EXPECT_EQ(cache.Find(0), text(0));
  EXPECT_EQ(cache.Find(number - 1), text(number - 1));
  cache.Set(number, "one more");
  EXPECT_EQ(cache.Find(number), "one more");
  EXPECT_FALSE(cache.Find(0).has_value());
}

TEST(TextCacheTest, AnEmptyTextIsKeptBesideAFullBlock) {
  const std::string full(TextCache::kBlockBytes, 'x');
  TextCache cache;
  cache.Set(1, full);
  cache.Set(2, "");
  EXPECT_EQ(cache.Find(2), "");
  cache.Set(3, "three");
  EXPECT_EQ(cache.Find(1), full);
  EXPECT_EQ(cache.Find(2), "");
  EXPECT_EQ(cache.Find(3), "three");
}

TEST(TextCacheTest, ATextLongerThanABlockAndALargeNumberAreNotKept) {
  TextCache cache;
  cache.Set(1, "one");
  cache.Set(2, std::string(TextCache::kBlockBytes + 1, 'x'));
  cache.Set(3, std::string(TextCache::kBlockBytes, 'y'));
  cache.Set(TextCache::kMostTexts, "far");
  EXPECT_EQ(cache.Find(1), "one");
  EXPECT_FALSE(cache.Find(2).has_value());
  EXPECT_EQ(cache.Find(3), std::string(TextCache::kBlockBytes, 'y'));
  EXPECT_FALSE(cache.Find(TextCache::kMostTexts).has_value());
}

}  // namespace
}  // namespace qi::capture::detail
