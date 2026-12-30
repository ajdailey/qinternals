// StackIndex: whole keys, many of them, and its bound.

#include "qi/capture/stack_index.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace qi::capture {
namespace {

constexpr std::size_t kMost = std::size_t{64} << 20;
constexpr std::uint64_t kApart = 0x10000;  // Between the first addresses of two parts.

using Frames = std::vector<std::uint32_t>;

[[nodiscard]] Frames Found(const StackIndex& index, const StackIndex::Key& key) {
  Frames frames;
  return index.Find(key, frames) ? frames : Frames{};
}

TEST(StackIndexTest, APartIsFoundByItsAddressesAndItsModules) {
  constexpr std::array<std::uint64_t, 3> kAddresses{0x1000, 0x2000, 0x3000};
  const std::span<const std::uint64_t> all(kAddresses);
  const Frames ones{1, 2, 3};
  const Frames twos{4, 2, 0};
  const Frames start{1, 2};
  StackIndex index(kMost);
  EXPECT_EQ(Found(index, {.modules = 1, .addresses = all}), Frames{});
  index.Add({.modules = 1, .addresses = all}, ones);
  index.Add({.modules = 2, .addresses = all}, twos);
  index.Add({.modules = 1, .addresses = all.first(2)}, start);
  EXPECT_EQ(Found(index, {.modules = 1, .addresses = all}), ones);
  EXPECT_EQ(Found(index, {.modules = 2, .addresses = all}), twos);
  EXPECT_EQ(Found(index, {.modules = 1, .addresses = all.first(2)}), start);
  EXPECT_EQ(Found(index, {.modules = 3, .addresses = all}), Frames{});
  EXPECT_EQ(Found(index, {.modules = 2, .addresses = all.first(2)}), Frames{});
  EXPECT_EQ(Found(index, {.modules = 1, .addresses = all.last(2)}), Frames{});
}

TEST(StackIndexTest, FindAppendsToWhatIsThere) {
  constexpr std::array<std::uint64_t, 1> kAddress{0x1000};
  StackIndex index(kMost);
  index.Add({.modules = 1, .addresses = kAddress}, Frames{2});
  Frames frames{1};
  EXPECT_TRUE(index.Find({.modules = 1, .addresses = kAddress}, frames));
  EXPECT_FALSE(index.Find({.modules = 2, .addresses = kAddress}, frames));
  EXPECT_EQ(frames, (Frames{1, 2}));
}

// So many that some have the same 32-bit hash: by turns other addresses and other modules.
TEST(StackIndexTest, PartsWithOneHashAreToldApart) {
  constexpr std::uint32_t kParts = 300'000;
  constexpr std::uint64_t kFirst = 0x1000;
  for (const bool addresses : {true, false}) {
    StackIndex index(kMost);
    std::array<std::uint64_t, 1> address{kFirst};
    const auto key = [&address, addresses](std::uint32_t part) {
      address.front() = kFirst + (addresses ? part : 0);
      return StackIndex::Key{.modules = addresses ? 1 : std::uint64_t{part} + 1,
                             .addresses = address};
    };
    for (std::uint32_t part = 0; part < kParts; ++part) {
      ASSERT_EQ(Found(index, key(part)), Frames{}) << part;
      index.Add(key(part), Frames{part});
    }
    for (std::uint32_t part = 0; part < kParts; ++part) {
      ASSERT_EQ(Found(index, key(part)), Frames{part});
    }
  }
}

// Stacks whose last address undoes a multiplication by a fixed odd number, so that a hash of such
// steps alone ends the same for all.
TEST(StackIndexTest, ChosenAddressesDoNotShareSlots) {
  constexpr std::uint64_t kMultiplier = 0x9E37'79B9'7F4A'7C15;
  constexpr unsigned kHalf = 32;
  constexpr std::uint64_t kModules = 7;
  constexpr std::uint64_t kEnd = 0x1234'5678'0000'0055;
  constexpr std::uint32_t kStacks = 2000;
  // Keys that shared a slot would take up to kStacks. With the seed of a run these take up to 246
  // (measured over 200,000 seeds).
  constexpr std::size_t kMostProbes = 512;
  const auto step = [](std::uint64_t hash, std::uint64_t address) {
    return (hash ^ (hash >> kHalf) ^ address) * kMultiplier;
  };
  const auto stack = [&step](std::uint32_t number) {
    const std::uint64_t first = kApart + number;
    const std::uint64_t hash = step(kModules * kMultiplier, first);
    return std::array<std::uint64_t, 2>{first, hash ^ (hash >> kHalf) ^ kEnd};
  };
  StackIndex index(kMost);
  for (std::uint32_t number = 0; number < kStacks; ++number) {
    const auto addresses = stack(number);
    const StackIndex::Key key{.modules = kModules, .addresses = addresses};
    ASSERT_LT(index.ProbesOf(key), kMostProbes) << number;
    index.Add(key, Frames{number, number});
  }
  const auto last = stack(kStacks - 1);
  EXPECT_EQ(Found(index, {.modules = kModules, .addresses = last}),
            (Frames{kStacks - 1, kStacks - 1}));
}

// Parts of the greatest length and of one frame, by turns, so that blocks end short.
TEST(StackIndexTest, AFullIndexTakesNoMoreAndKeepsWhatItHas) {
  constexpr std::size_t kBound = std::size_t{256} << 10;
  constexpr std::uint32_t kParts = 2000;
  StackIndex index(kBound);
  EXPECT_EQ(index.RetainedBytes(), 0U);
  const auto part = [](std::uint32_t number) {
    std::vector<std::uint64_t> addresses(number % 2 == 0 ? StackIndex::kMostFrames : 1);
    std::ranges::generate(addresses,
                          [next = std::uint64_t{number} * kApart]() mutable { return next++; });
    return addresses;
  };
  const auto frames = [](std::uint32_t number) {
    return Frames(number % 2 == 0 ? StackIndex::kMostFrames : 1, number);
  };
  for (std::uint32_t number = 0; number < kParts; ++number) {
    index.Add({.modules = 1, .addresses = part(number)}, frames(number));
    ASSERT_LE(index.RetainedBytes(), kBound);
  }
  std::uint32_t kept = 0;
  while (kept < kParts && !Found(index, {.modules = 1, .addresses = part(kept)}).empty()) {
    EXPECT_EQ(Found(index, {.modules = 1, .addresses = part(kept)}), frames(kept));
    ++kept;
  }
  constexpr std::uint32_t kLeast = 100;  // Of 2.6 KiB for each two.
  EXPECT_GT(kept, kLeast);
  EXPECT_LT(kept, kParts);
  EXPECT_EQ(Found(index, {.modules = 1, .addresses = part(kParts - 2)}), Frames{});
}

}  // namespace
}  // namespace qi::capture
