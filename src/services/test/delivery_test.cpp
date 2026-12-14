// Delivery: one post per operation on every path, the guard released before the completion runs,
// a closed Dispatcher that drops the post but not the guard, and the guard checked against the
// busy kind its site states.

#include "delivery.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "qi/common/expected.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::services {
namespace {

using test_support::ManualDispatcher;

constexpr std::uint64_t kGeneration = 7;
constexpr int kValue = 42;

// What the completion saw: the generation, the result and the busy count when it ran.
struct Seen {
  int calls = 0;
  std::uint64_t generation = 0;
  std::optional<Result<int>> result;
  std::size_t busy_at_completion = 0;
};

class DeliveryTest : public ::testing::Test {
 protected:
  [[nodiscard]] std::unique_ptr<detail::Delivery<int>> Make() {
    return std::make_unique<detail::Delivery<int>>(
        dispatcher_, workers::TaskName(L"mock result"), kGeneration,
        ActivityCounts::Enter(counts_, 0, Busy::kBusy), Busy::kBusy,
        [this](std::uint64_t generation, Result<int> result) {
          ++seen_.calls;
          seen_.generation = generation;
          seen_.result = std::move(result);
          seen_.busy_at_completion = counts_->busy();
        });
  }

  // A Delivery of `guard` for a site that states `stated`, with a completion that counts calls.
  void MakeStated(BusyGuard guard, Busy stated) {
    static_cast<void>(std::make_unique<detail::Delivery<int>>(
        dispatcher_, workers::TaskName(L"mock result"), kGeneration, std::move(guard), stated,
        [this](std::uint64_t /*generation*/, const Result<int>& /*result*/) { ++seen_.calls; }));
  }

  [[nodiscard]] std::shared_ptr<ActivityCounts>& shared_counts() noexcept { return counts_; }
  [[nodiscard]] ManualDispatcher& dispatcher() noexcept { return dispatcher_; }
  [[nodiscard]] const ActivityCounts& counts() const noexcept { return *counts_; }
  [[nodiscard]] const Seen& seen() const noexcept { return seen_; }

 private:
  ManualDispatcher dispatcher_;
  std::shared_ptr<ActivityCounts> counts_ = std::make_shared<ActivityCounts>(1);
  Seen seen_;
};

TEST_F(DeliveryTest, DeliverPostsOnceAndReleasesTheGuardFirst) {
  std::unique_ptr<detail::Delivery<int>> delivery = Make();
  delivery->Deliver(kValue);
  delivery->Deliver(kValue + 1);
  delivery.reset();
  EXPECT_EQ(counts().busy(), 1U) << "released on the controller thread";
  EXPECT_EQ(dispatcher().Drain(), 1U);
  EXPECT_EQ(seen().calls, 1);
  EXPECT_EQ(seen().generation, kGeneration);
  EXPECT_EQ(seen().result, std::optional<Result<int>>(kValue));
  EXPECT_EQ(seen().busy_at_completion, 0U);
  EXPECT_EQ(counts().in_flight(0), 0U);
}

// A task dropped unrun (canceled while queued, refused at shutdown) destroys its Delivery.
TEST_F(DeliveryTest, AnUndeliveredDeliveryPostsCanceled) {
  Make().reset();
  EXPECT_EQ(dispatcher().Drain(), 1U);
  ASSERT_TRUE(seen().result);
  const Result<int> result = seen().result.value_or(Result<int>(0));
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code(), kErrorCancelled);
  EXPECT_EQ(counts().busy(), 0U);
}

TEST_F(DeliveryTest, FailPostsTheExceptionText) {
  std::unique_ptr<detail::Delivery<int>> delivery = Make();
  delivery->Fail(L"mock failure");
  delivery.reset();
  EXPECT_EQ(dispatcher().Drain(), 1U);
  ASSERT_TRUE(seen().result);
  const Result<int> result = seen().result.value_or(Result<int>(0));
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code(), detail::kErrorInternal);
  EXPECT_EQ(result.error().operation(), L"mock failure");
  EXPECT_EQ(counts().busy(), 0U);
}

TEST_F(DeliveryTest, AClosedDispatcherDropsTheResultAndReleasesTheGuard) {
  dispatcher().Close();
  Make()->Deliver(kValue);
  EXPECT_EQ(dispatcher().Drain(), 0U);
  EXPECT_EQ(seen().calls, 0);
  EXPECT_EQ(counts().busy(), 0U);
  EXPECT_EQ(counts().in_flight(0), 0U);
}

// A guard other than the kind its site states throws, posts nothing and releases its counts; an
// empty guard matches a continuous site.
TEST_F(DeliveryTest, AGuardOtherThanTheStatedKindThrows) {
  EXPECT_THROW(
      MakeStated(ActivityCounts::Enter(shared_counts(), 0, Busy::kBusy), Busy::kContinuous),
      std::logic_error);
  EXPECT_THROW(
      MakeStated(ActivityCounts::Enter(shared_counts(), 0, Busy::kContinuous), Busy::kBusy),
      std::logic_error);
  EXPECT_THROW(MakeStated(BusyGuard(), Busy::kBusy), std::logic_error);
  EXPECT_EQ(dispatcher().Drain(), 0U);
  EXPECT_EQ(counts().busy(), 0U);
  EXPECT_EQ(counts().in_flight(0), 0U);

  MakeStated(BusyGuard(), Busy::kContinuous);
  MakeStated(ActivityCounts::Enter(shared_counts(), 0, Busy::kContinuous), Busy::kContinuous);
  EXPECT_EQ(dispatcher().Drain(), 2U) << "each destroyed unrun posts ERROR_CANCELLED";
  EXPECT_EQ(seen().calls, 2);
}

}  // namespace
}  // namespace qi::services
