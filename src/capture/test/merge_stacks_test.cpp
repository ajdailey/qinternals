// The two parts of a stack that Windows gives in two events: the user part joins the operation with
// its match id, whichever comes first, and a part that stays alone is counted.

#include <gtest/gtest.h>

#include <cstdint>
#include <utility>
#include <vector>

#include "merge_rig.h"
#include "merger.h"
#include "qi/capture/event.h"
#include "qi/capture/merge_counters.h"
#include "qi/capture/raw_record.h"

namespace qi::capture {
namespace {

using test::FileIds;
using test::FileOp;
using test::kStep;
using test::kT;
using test::kWindow;
using test::MergeRig;
using test::Rec;
using test::Row;

using Addresses = std::vector<std::uint64_t>;

constexpr std::uint64_t kKernel = 0xFFFF'F800'0000'1000;
constexpr std::uint64_t kUser = 0x7FF6'0000'1000;
constexpr std::uint64_t kMatch = 0x2B242BA;
constexpr std::uint64_t kOtherIrp = test::kIrp + 0x1000;

[[nodiscard]] Addresses KernelAddresses() { return {kKernel, kKernel + 1}; }
[[nodiscard]] Addresses UserAddresses() { return {kUser, kUser + 1}; }
[[nodiscard]] Addresses WholeStack() { return {kKernel, kKernel + 1, kUser, kUser + 1}; }

[[nodiscard]] Rec WithStack(Rec rec, Addresses addresses, std::uint64_t match) {
  rec.stack = std::move(addresses);
  rec.stack_match = match;
  return rec;
}

[[nodiscard]] Rec Write(std::int64_t time, std::uint64_t match = kMatch,
                        std::uint64_t irp = test::kIrp) {
  return WithStack(FileOp(Operation::kFileWrite, time, FileIds{.irp = irp}), KernelAddresses(),
                   match);
}

[[nodiscard]] Rec UserPart(std::int64_t time, std::uint64_t match = kMatch,
                           Addresses addresses = UserAddresses()) {
  return WithStack(test::Make(Operation::kUserStack, Source::kEventTracing, time),
                   std::move(addresses), match);
}

struct Alone {
  std::uint64_t half = 0;
  std::uint64_t lone = 0;
  friend bool operator==(const Alone&, const Alone&) = default;
};

[[nodiscard]] Alone AloneIn(MergeRig& rig) {
  const MergeCounters counters = rig.merger().Counters();
  EXPECT_EQ(counters.held_bytes, 0U);
  return {.half = counters.half_stacks, .lone = counters.lone_stacks};
}

TEST(MergeStacksTest, TheNextRecordsUserPartFollowsTheKernelPart) {
  MergeRig rig;
  rig.AddAll({Write(kT), UserPart(kT + 1)});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows.at(0).stack, WholeStack());
  EXPECT_FALSE(rows.at(0).Has(event_flag::kHalfStack));
  EXPECT_EQ(AloneIn(rig), Alone{});
}

TEST(MergeStacksTest, AUserPartInsideTheWindowJoins) {
  MergeRig rig;
  rig.Add(Write(kT));
  static_cast<void>(rig.merger().Advance(kT + kWindow - 1));
  rig.Add(UserPart(kT + kWindow - 1));
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows.at(0).stack, WholeStack());
  EXPECT_EQ(AloneIn(rig), Alone{});
}

TEST(MergeStacksTest, AUserPartPastTheWindowLeavesTheRowMarkedAndIsCounted) {
  MergeRig rig;
  rig.Add(Write(kT));
  static_cast<void>(rig.merger().Advance(kT + kWindow));
  rig.Add(UserPart(kT + kWindow));
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows.at(0).stack, KernelAddresses());
  EXPECT_TRUE(rows.at(0).Has(event_flag::kHalfStack));
  EXPECT_EQ(AloneIn(rig), (Alone{.half = 1, .lone = 1}));
}

TEST(MergeStacksTest, ALateUserPartLeavesTheRecordInItsOperationsPlaceAlone) {
  MergeRig rig;
  rig.Add(Write(kT));
  static_cast<void>(rig.merger().Advance(kT + kWindow));
  rig.AddAll({Write(kT + kWindow, 0, kOtherIrp), UserPart(kT + kWindow + 1)});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(1).stack, KernelAddresses());
  EXPECT_EQ(AloneIn(rig), (Alone{.half = 1, .lone = 1}));
}

TEST(MergeStacksTest, TwoOperationsOfAThreadKeepTheirOwnUserParts) {
  MergeRig rig;
  rig.AddAll({Write(kT), Write(kT + 1, kMatch + 1, kOtherIrp),
              UserPart(kT + 2, kMatch + 1, {kUser + 2}), UserPart(kT + 3)});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(0).stack, WholeStack());
  EXPECT_EQ(rows.at(1).stack, (Addresses{kKernel, kKernel + 1, kUser + 2}));
  EXPECT_EQ(AloneIn(rig), Alone{});
}

TEST(MergeStacksTest, AUserPartWithoutItsOperationIsNoRowAndCounted) {
  MergeRig rig;
  rig.AddAll({Write(kT), UserPart(kT + 1), UserPart(kT + 2, kMatch + 1)});
  EXPECT_EQ(rig.Finish().size(), 1U);
  EXPECT_EQ(AloneIn(rig), (Alone{.half = 0, .lone = 1}));
}

TEST(MergeStacksTest, AnOperationAfterItsUserPartTakesIt) {
  MergeRig rig;
  rig.Add(FileOp(Operation::kFileRead, kT + kStep, FileIds{.irp = kOtherIrp}));
  rig.Add(UserPart(kT + kStep + 1));
  static_cast<void>(rig.merger().Advance(kT + kStep + kWindow));
  rig.Add(Write(kT));  // Late: the read is stored.
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_TRUE(rows.at(1).Has(event_flag::kLate));
  EXPECT_EQ(rows.at(1).stack, WholeStack());
  EXPECT_EQ(AloneIn(rig), Alone{});
}

// The ids are unique in a session, so a gap between the parts separates nothing; an operation in
// the gap leaves its user part alone.
TEST(MergeStacksTest, AGapDoesNotSeparateThePartsButCanTakeAnOperation) {
  MergeRig rig;
  rig.Add(Write(kT));
  rig.Add(UserPart(kT + 1), 1);
  rig.Add(UserPart(kT + 2, kMatch + 1));
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(0).stack, WholeStack());
  EXPECT_EQ(rows.at(1).event.kind, EventKind::kDropped);
  EXPECT_EQ(AloneIn(rig), (Alone{.half = 0, .lone = 1}));
}

// With the stack filter refused, a completion has a stack of two parts too.
TEST(MergeStacksTest, TheUserPartOfACompletionEndsWithIt) {
  MergeRig rig;
  rig.AddAll({Write(kT), UserPart(kT + 1), WithStack(test::FileEnd(kT + 2), {}, kMatch + 1),
              UserPart(kT + 3, kMatch + 1, {kUser + 2})});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows.at(0).stack, WholeStack());
  EXPECT_EQ(AloneIn(rig), Alone{});
}

TEST(MergeStacksTest, AStackInOnePartIsNotMarked) {
  MergeRig rig;
  rig.Add(Write(kT, 0));
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows.at(0).stack, KernelAddresses());
  EXPECT_FALSE(rows.at(0).Has(event_flag::kHalfStack));
  EXPECT_EQ(AloneIn(rig), Alone{});
}

}  // namespace
}  // namespace qi::capture
