// The bounds of a read of the open files or keys.

#include "read_bounds.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <stop_token>
#include <string>

#include "qi/capture/open_objects.h"

namespace qi::capture::detail {
namespace {

TEST(ReadBoundsTest, TheObjectsAreLimited) {
  ReadBounds bounds{std::stop_token()};
  for (std::size_t i = 0; i < kMaxOpenObjects; ++i) {
    bounds.Named(L"a");
  }
  EXPECT_EQ(bounds.Reached(), L"cut at " + std::to_wstring(kMaxOpenObjects) + L" objects");
}

TEST(ReadBoundsTest, TheNamesAreLimitedTogether) {
  const std::wstring name(32'000, L'x');
  constexpr std::size_t kNameBytes = 32'000 * sizeof(wchar_t);
  ReadBounds bounds{std::stop_token()};
  for (std::size_t bytes = kNameBytes; bytes < ReadBounds::kMostNameBytes; bytes += kNameBytes) {
    bounds.Named(name);
  }
  EXPECT_EQ(bounds.Reached(), L"");
  bounds.Named(name);
  EXPECT_EQ(bounds.Reached(), L"cut at 256 MiB of names");
}

// One process's queries that do not return end its share, not the others'.
TEST(ReadBoundsTest, AProcessWhoseQueriesDoNotReturnIsSkipped) {
  constexpr std::uint32_t kPid = 100;
  constexpr std::uint64_t kFirstObject = 0x1000;
  ReadBounds bounds{std::stop_token()};
  for (std::size_t i = 0; i < ReadBounds::kMostGivenUp; ++i) {
    EXPECT_FALSE(bounds.Skips(kPid));
    EXPECT_TRUE(bounds.GivenUp({.pid = kPid, .object = kFirstObject + i}));
  }
  EXPECT_TRUE(bounds.Skips(kPid));
  EXPECT_FALSE(bounds.Skips(kPid + 4));
  EXPECT_EQ(bounds.Reached(), L"");
}

// The other handles to an object cost no query, in its process or another.
TEST(ReadBoundsTest, AnObjectCountsOnce) {
  constexpr std::uint32_t kPid = 100;
  constexpr std::uint64_t kObject = 0x1000;
  ReadBounds bounds{std::stop_token()};
  EXPECT_TRUE(bounds.GivenUp({.pid = kPid, .object = kObject}));
  for (std::size_t i = 0; i < ReadBounds::kMostGivenUp; ++i) {
    EXPECT_FALSE(bounds.GivenUp({.pid = kPid, .object = kObject}));
    EXPECT_FALSE(bounds.GivenUp({.pid = kPid + 4, .object = kObject}));
  }
  EXPECT_FALSE(bounds.Skips(kPid));
  EXPECT_FALSE(bounds.Skips(kPid + 4));
}

TEST(ReadBoundsTest, AStopEndsTheRead) {
  std::stop_source stop;
  const ReadBounds bounds(stop.get_token());
  stop.request_stop();
  EXPECT_EQ(bounds.Reached(), L"stopped");
}

}  // namespace
}  // namespace qi::capture::detail
