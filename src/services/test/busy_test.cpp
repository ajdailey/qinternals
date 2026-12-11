// ActivityCounts and BusyGuard: raised on Enter, lowered once by Release, the destructor or a
// move-assignment over a held guard.

#include "qi/services/busy.h"

#include <gtest/gtest.h>

#include <memory>
#include <stdexcept>
#include <utility>

namespace qi::services {
namespace {

constexpr std::size_t kKinds = 2;

TEST(BusyGuardTest, ABusyGuardRaisesBothCountsUntilReleasedOnce) {
  auto counts = std::make_shared<ActivityCounts>(kKinds);
  BusyGuard guard = ActivityCounts::Enter(counts, 1, Busy::kBusy);
  EXPECT_TRUE(guard.held());
  EXPECT_EQ(counts->busy(), 1U);
  EXPECT_EQ(counts->background(), 0U);
  EXPECT_EQ(counts->in_flight(1), 1U);
  EXPECT_EQ(counts->in_flight(0), 0U);
  guard.Release();
  guard.Release();
  EXPECT_FALSE(guard.held());
  EXPECT_EQ(counts->busy(), 0U);
  EXPECT_EQ(counts->in_flight(1), 0U);
}

TEST(BusyGuardTest, AContinuousGuardRaisesItsKindAndTheBackgroundCount) {
  auto counts = std::make_shared<ActivityCounts>(kKinds);
  {
    const BusyGuard guard = ActivityCounts::Enter(counts, 0, Busy::kContinuous);
    EXPECT_EQ(counts->busy(), 0U);
    EXPECT_EQ(counts->background(), 1U);
    EXPECT_EQ(counts->in_flight(0), 1U);
  }
  EXPECT_EQ(counts->in_flight(0), 0U);
  EXPECT_EQ(counts->background(), 0U);
}

TEST(BusyGuardTest, AMoveTransfersTheShareAndAssignmentReleasesTheOldOne) {
  auto counts = std::make_shared<ActivityCounts>(kKinds);
  BusyGuard first = ActivityCounts::Enter(counts, 0, Busy::kBusy);
  BusyGuard moved(std::move(first));
  EXPECT_EQ(counts->busy(), 1U);
  BusyGuard second = ActivityCounts::Enter(counts, 1, Busy::kBusy);
  EXPECT_EQ(counts->busy(), 2U);
  moved = std::move(second);
  EXPECT_EQ(counts->busy(), 1U);
  EXPECT_EQ(counts->in_flight(0), 0U);
  EXPECT_EQ(counts->in_flight(1), 1U);
  moved.Release();
  EXPECT_EQ(counts->busy(), 0U);
}

TEST(BusyGuardTest, AKindPastTheCountThrows) {
  auto counts = std::make_shared<ActivityCounts>(kKinds);
  EXPECT_THROW(static_cast<void>(ActivityCounts::Enter(counts, kKinds, Busy::kBusy)),
               std::out_of_range);
  EXPECT_EQ(counts->busy(), 0U);
}

}  // namespace
}  // namespace qi::services
