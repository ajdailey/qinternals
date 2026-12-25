// The two sessions' events of one registry operation. One time unit is a microsecond.

#include "operation_pairs.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>

namespace qi::capture::detail {
namespace {

constexpr std::int64_t kMicroseconds = 1'000'000;
constexpr std::int64_t kT = 10'000;
constexpr std::int64_t kReach = OperationPairs::kReachMicroseconds;
constexpr std::uint32_t kTid = 7;
constexpr std::uint8_t kOpcode = 13;
constexpr std::uint64_t kBlock = 0xFFFF'C000'0000'1000;
constexpr std::uint64_t kOther = 0xFFFF'C000'0000'2000;

[[nodiscard]] OperationPairs::Operation At(std::int64_t time) {
  return {.time = time, .tid = kTid, .opcode = kOpcode};
}

TEST(OperationPairsTest, AnEventWithinReachOnEitherSideGivesItsBlock) {
  for (const std::int64_t distance : {-kReach, std::int64_t{0}, kReach}) {
    OperationPairs pairs(kMicroseconds);
    pairs.AddManifest(At(kT));
    pairs.AddKernel(At(kT + distance), kBlock);
    EXPECT_EQ(pairs.BlockOf(At(kT)), std::optional(kBlock)) << distance;
  }
  for (const std::int64_t distance : {-kReach - 1, kReach + 1}) {
    OperationPairs pairs(kMicroseconds);
    pairs.AddManifest(At(kT));
    pairs.AddKernel(At(kT + distance), kBlock);
    EXPECT_EQ(pairs.BlockOf(At(kT)), std::nullopt) << distance;
  }
}

TEST(OperationPairsTest, OfTwoCandidatesNoneIsTaken) {
  OperationPairs pairs(kMicroseconds);
  pairs.AddManifest(At(kT));
  pairs.AddKernel(At(kT + 1), kBlock);
  pairs.AddKernel(At(kT + kReach), kOther);
  EXPECT_EQ(pairs.BlockOf(At(kT)), std::nullopt);
}

// The other operation's own event was late or lost: the one near can be of either.
TEST(OperationPairsTest, AnEventNearTwoOperationsIsOfNone) {
  OperationPairs pairs(kMicroseconds);
  pairs.AddManifest(At(kT));
  pairs.AddManifest(At(kT + kReach + 1));
  pairs.AddKernel(At(kT + kReach), kBlock);
  EXPECT_EQ(pairs.BlockOf(At(kT)), std::nullopt);
  EXPECT_EQ(pairs.BlockOf(At(kT + kReach + 1)), std::nullopt);
}

TEST(OperationPairsTest, AnotherThreadsOrOperationsEventIsNoCandidate) {
  OperationPairs pairs(kMicroseconds);
  pairs.AddManifest(At(kT));
  pairs.AddKernel({.time = kT, .tid = kTid + 1, .opcode = kOpcode}, kOther);
  pairs.AddKernel({.time = kT, .tid = kTid, .opcode = kOpcode + 1}, kOther);
  EXPECT_EQ(pairs.BlockOf(At(kT)), std::nullopt);
  pairs.AddKernel(At(kT + 2), kBlock);
  EXPECT_EQ(pairs.BlockOf(At(kT)), std::optional(kBlock));
}

TEST(OperationPairsTest, PruneKeepsWhatAnOperationFromThenOnCanReach) {
  OperationPairs pairs(kMicroseconds);
  pairs.AddManifest(At(kT));
  pairs.AddManifest(At(kT - (2 * kReach)));
  pairs.AddKernel(At(kT - kReach), kBlock);
  pairs.Prune(kT);
  EXPECT_EQ(pairs.BlockOf(At(kT)), std::nullopt) << "the block's event has two operations";
  pairs.Prune(kT + (3 * kReach));
  EXPECT_EQ(pairs.RetainedBytes(), 0U);
}

}  // namespace
}  // namespace qi::capture::detail
