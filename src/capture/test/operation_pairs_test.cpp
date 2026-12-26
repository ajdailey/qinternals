// The two sessions' events of one registry operation. One time unit is a microsecond.

#include "operation_pairs.h"

#include <gtest/gtest.h>

#include <cstddef>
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
constexpr std::uint64_t kObject = 0xFFFF'B000'0000'1000;
constexpr std::uint64_t kNextObject = 0xFFFF'B000'0000'2000;
constexpr std::uint64_t kNone = 0;
constexpr std::int64_t kApart = 5;  // The operations of a burst.

[[nodiscard]] OperationPairs::Operation At(std::int64_t time) {
  return {.time = time, .tid = kTid, .opcode = kOpcode};
}

[[nodiscard]] std::uint64_t BlockOf(const OperationPairs& pairs,
                                    const OperationPairs::Operation& operation) {
  const std::optional<OperationPairs::Answer> answer = pairs.BlockOf(operation);
  return answer ? answer->block : kNone;
}
[[nodiscard]] bool Shared(const OperationPairs& pairs, std::int64_t time) {
  const std::optional<OperationPairs::Answer> answer = pairs.BlockOf(At(time));
  return answer && answer->several;
}
struct Key {
  std::uint64_t object = kObject;
  std::uint64_t block = kBlock;
};
// Operations on one key, kApart from each other, each with its kernel event.
struct Repeated {
  std::int64_t from = kT;
  int count = 1;
};
void Burst(OperationPairs& pairs, const Repeated& run, const Key& key = {}) {
  for (int i = 0; i < run.count; ++i) {
    pairs.AddManifest(At(run.from + (i * kApart)), key.object);
    pairs.AddKernel(At(run.from + (i * kApart) + 1), key.block);
  }
}

TEST(OperationPairsTest, AnEventWithinReachOnEitherSideGivesItsBlock) {
  for (const std::int64_t distance : {-kReach, std::int64_t{0}, kReach}) {
    OperationPairs pairs(kMicroseconds);
    pairs.AddManifest(At(kT), kObject);
    pairs.AddKernel(At(kT + distance), kBlock);
    EXPECT_EQ(BlockOf(pairs, At(kT)), kBlock) << distance;
  }
  for (const std::int64_t distance : {-kReach - 1, kReach + 1}) {
    OperationPairs pairs(kMicroseconds);
    pairs.AddManifest(At(kT), kObject);
    pairs.AddKernel(At(kT + distance), kBlock);
    EXPECT_EQ(BlockOf(pairs, At(kT)), kNone) << distance;
  }
}

TEST(OperationPairsTest, OfTwoCandidatesNoneIsTaken) {
  OperationPairs pairs(kMicroseconds);
  pairs.AddManifest(At(kT), kObject);
  pairs.AddKernel(At(kT + 1), kBlock);
  pairs.AddKernel(At(kT + kReach), kOther);
  EXPECT_EQ(BlockOf(pairs, At(kT)), kNone);
}

// The other operation's own event was late or lost: the one near can be of either.
TEST(OperationPairsTest, AnEventNearOperationsOnTwoKeysIsOfNone) {
  OperationPairs pairs(kMicroseconds);
  pairs.AddManifest(At(kT), kObject);
  pairs.AddManifest(At(kT + kReach + 1), kNextObject);
  pairs.AddKernel(At(kT + kReach), kBlock);
  EXPECT_EQ(BlockOf(pairs, At(kT)), kNone);
  EXPECT_EQ(BlockOf(pairs, At(kT + kReach + 1)), kNone);
}

TEST(OperationPairsTest, ABurstOnOneKeyHasItsBlockAndTellsThatItIsOne) {
  constexpr int kCount = 100;
  OperationPairs pairs(kMicroseconds);
  Burst(pairs, {.from = kT, .count = kCount});
  for (int i = 0; i < kCount; ++i) {
    EXPECT_EQ(BlockOf(pairs, At(kT + (i * kApart))), kBlock) << i;
    EXPECT_TRUE(Shared(pairs, kT + (i * kApart))) << i;
  }
  constexpr std::int64_t kAlone = kT + 10'000;
  Burst(pairs, {.from = kAlone, .count = 1});
  EXPECT_EQ(BlockOf(pairs, At(kAlone)), kBlock);
  EXPECT_FALSE(Shared(pairs, kAlone));
}

// The first burst's last operations and the second one's first can have each other's events.
TEST(OperationPairsTest, WhereOneBurstFollowsAnotherNothingIsTaken) {
  constexpr int kCount = 40;
  constexpr std::int64_t kEdge = kT + (kCount * kApart);
  OperationPairs pairs(kMicroseconds);
  Burst(pairs, {.from = kT, .count = kCount});
  Burst(pairs, {.from = kEdge, .count = kCount}, {.object = kNextObject, .block = kOther});
  EXPECT_EQ(BlockOf(pairs, At(kT)), kBlock);
  EXPECT_EQ(BlockOf(pairs, At(kEdge + (kCount * kApart) - kApart)), kOther);
  for (std::int64_t time = kEdge - (2 * kReach); time < kEdge; time += kApart) {
    EXPECT_NE(BlockOf(pairs, At(time)), kOther);
  }
  EXPECT_EQ(BlockOf(pairs, At(kEdge - kApart)), kNone);
  EXPECT_EQ(BlockOf(pairs, At(kEdge)), kNone);
}

// One call can read a key's two copies in turn.
TEST(OperationPairsTest, TwoKeysInTurnGiveNothing) {
  OperationPairs pairs(kMicroseconds);
  constexpr int kCount = 40;
  for (int i = 0; i < kCount; i += 2) {
    Burst(pairs, {.from = kT + (i * kApart), .count = 1});
    Burst(pairs, {.from = kT + (i * kApart) + kApart, .count = 1},
          {.object = kNextObject, .block = kOther});
  }
  for (int i = 0; i < kCount; ++i) {
    EXPECT_EQ(BlockOf(pairs, At(kT + (i * kApart))), kNone) << i;
  }
}

// Two handles to one key, or a key and an open by a whole name: the events do not tell them apart.
TEST(OperationPairsTest, OneBlockButTwoObjectsGiveNothing) {
  for (const std::uint64_t other : {kNextObject, std::uint64_t{0}}) {
    OperationPairs pairs(kMicroseconds);
    Burst(pairs, {.from = kT, .count = 2});
    pairs.AddManifest(At(kT + (2 * kApart)), other);
    EXPECT_EQ(BlockOf(pairs, At(kT)), kNone);
  }
}

// The thread was stopped between the two events of the last operation on a key, and the next ones,
// on another key, follow its later one.
TEST(OperationPairsTest, AnOperationWhoseEventIsOutOfReachTakesNoneOfABurst) {
  OperationPairs pairs(kMicroseconds);
  pairs.AddKernel(At(kT - kReach - 1), kBlock);
  pairs.AddManifest(At(kT), kObject);
  Burst(pairs, {.from = kT + 1, .count = 3}, {.object = kNextObject, .block = kOther});
  EXPECT_EQ(BlockOf(pairs, At(kT)), kNone);
}

// The other operation's own event was late or lost, and the one near can be of either.
TEST(OperationPairsTest, AnEventNearTwoOperationsOnOneKeyIsShared) {
  OperationPairs pairs(kMicroseconds);
  pairs.AddManifest(At(kT), kObject);
  pairs.AddManifest(At(kT + kApart), kObject);
  pairs.AddKernel(At(kT + 1), kBlock);
  for (const std::int64_t time : {kT, kT + kApart}) {
    EXPECT_EQ(BlockOf(pairs, At(time)), kBlock);
    EXPECT_TRUE(Shared(pairs, time));
  }
}

TEST(OperationPairsTest, MoreKernelEventsThanOperationsAreOthers) {
  OperationPairs pairs(kMicroseconds);
  pairs.AddManifest(At(kT), kObject);
  pairs.AddKernel(At(kT + 1), kBlock);
  pairs.AddKernel(At(kT + 2), kBlock);
  EXPECT_EQ(BlockOf(pairs, At(kT)), kNone);
  pairs.AddManifest(At(kT + 2), kObject);
  EXPECT_EQ(BlockOf(pairs, At(kT)), kBlock);
  pairs.AddKernel(At(kT + 3), kBlock);
  EXPECT_EQ(BlockOf(pairs, At(kT)), kNone);
}

// The edge events' own operations are at the end of what the look-up reads.
TEST(OperationPairsTest, ABurstHasAnswersWithItsEventsAsLateOrEarlyAsAPairAllows) {
  constexpr int kCount = 40;
  for (const std::int64_t distance : {-kReach, kReach}) {
    OperationPairs pairs(kMicroseconds);
    for (int i = 0; i < kCount; ++i) {
      pairs.AddManifest(At(kT + (i * kApart)), kObject);
      pairs.AddKernel(At(kT + (i * kApart) + distance), kBlock);
    }
    for (int i = 0; i < kCount; ++i) {
      EXPECT_EQ(BlockOf(pairs, At(kT + (i * kApart))), kBlock) << distance << ' ' << i;
    }
  }
}

TEST(OperationPairsTest, PastTheMostEventsInReachThereIsNoAnswer) {
  for (const std::size_t count : {OperationPairs::kMostInReach, OperationPairs::kMostInReach + 1}) {
    OperationPairs pairs(kMicroseconds);
    for (std::size_t i = 0; i < count; ++i) {
      pairs.AddManifest(At(kT), kObject);
      pairs.AddKernel(At(kT), kBlock);
    }
    EXPECT_EQ(BlockOf(pairs, At(kT)), count == OperationPairs::kMostInReach ? kBlock : kNone);
  }
}

TEST(OperationPairsTest, AnotherThreadsOrOperationsEventIsNoCandidate) {
  OperationPairs pairs(kMicroseconds);
  pairs.AddManifest(At(kT), kObject);
  pairs.AddKernel({.time = kT, .tid = kTid + 1, .opcode = kOpcode}, kOther);
  pairs.AddKernel({.time = kT, .tid = kTid, .opcode = kOpcode + 1}, kOther);
  EXPECT_EQ(BlockOf(pairs, At(kT)), kNone);
  pairs.AddKernel(At(kT + 2), kBlock);
  EXPECT_EQ(BlockOf(pairs, At(kT)), kBlock);
}

TEST(OperationPairsTest, PruneKeepsWhatAnOperationFromThenOnCanReach) {
  OperationPairs pairs(kMicroseconds);
  pairs.AddManifest(At(kT), kObject);
  pairs.AddManifest(At(kT - (2 * kReach)), kNextObject);
  pairs.AddKernel(At(kT - kReach), kBlock);
  pairs.Prune(kT);
  EXPECT_EQ(BlockOf(pairs, At(kT)), kNone) << "the block's event has two operations";
  pairs.Prune(kT + (3 * kReach));
  EXPECT_EQ(pairs.RetainedBytes(), 0U);
}

}  // namespace
}  // namespace qi::capture::detail
