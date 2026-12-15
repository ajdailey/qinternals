// DotNetTracker on a ManualDispatcher with a fake service: only the rows on screen, in bounded
// batches; the rechecks of a process without evidence and their end; a refused process; a process
// that left; a failed check; and Stop.

#include "qi/controllers/dotnet_tracker.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <vector>

#include "dotnet_fakes.h"
#include "fakes.h"
#include "qi/common/error.h"
#include "qi/common/process_key.h"
#include "qi/snapshot/dotnet.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::controllers {
namespace {

using std::chrono::seconds;

constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr seconds kMuchLater{100'000};
constexpr seconds kRecheck = seconds(1) + kDotNetRechecks.front();
constexpr ProcessKey kMock{.pid = 100, .create_time = 1};
constexpr ProcessKey kOther{.pid = 200, .create_time = 2};

// A snapshot taken at `taken` with one row per key.
[[nodiscard]] std::shared_ptr<const snapshot::ProcessSnapshot> Snapshot(
    seconds taken, const std::vector<ProcessKey>& keys) {
  auto processes = std::make_shared<snapshot::ProcessSnapshot>();
  processes->taken = std::chrono::steady_clock::time_point(taken);
  for (const ProcessKey& key : keys) {
    snapshot::ProcessRow row;
    row.key = key;
    row.image_path = std::wstring(L"C:\\mock\\a.exe");
    processes->rows.push_back(row);
  }
  return processes;
}

class DotNetTrackerTest : public ::testing::Test {
 protected:
  void TearDown() override {
    EXPECT_EQ(check_.TakeViolations(), std::vector<std::string>{}) << "calls off the test thread";
  }

  [[nodiscard]] FakeDotNetService& service() noexcept { return service_; }
  [[nodiscard]] DotNetTracker& tracker() noexcept { return tracker_; }
  [[nodiscard]] std::size_t batches() const noexcept { return service_.batches().size(); }
  [[nodiscard]] int changes() const noexcept { return changes_; }
  [[nodiscard]] const Result<bool>* ResultOf(const ProcessKey& key) const {
    return snapshot::FindDotNet(tracker_.results().get(), key);
  }

 private:
  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  FakeDotNetService service_{check_, dispatcher_};
  int changes_ = 0;
  DotNetTracker tracker_{service_, [this] { ++changes_; }};
};

TEST_F(DotNetTrackerTest, AProcessWithEvidenceIsCheckedOnce) {
  tracker().Show(Snapshot(seconds(1), {kMock, kOther}), {kMock});
  ASSERT_EQ(batches(), 1U);
  ASSERT_EQ(service().batches().front().size(), 1U) << "the row on screen alone";
  EXPECT_EQ(service().batches().front().front().process, kMock);
  EXPECT_EQ(service().batches().front().front().image_path, L"C:\\mock\\a.exe");
  tracker().Show(Snapshot(seconds(2), {kMock, kOther}), {kMock});
  EXPECT_EQ(batches(), 1U) << "one batch at a time";
  service().Answer(true);
  EXPECT_EQ(changes(), 1);
  ASSERT_NE(ResultOf(kMock), nullptr);
  EXPECT_EQ(*ResultOf(kMock), Result<bool>(true));
  EXPECT_EQ(ResultOf(kOther), nullptr) << "unknown, not without .NET";
  tracker().Show(Snapshot(kMuchLater, {kMock, kOther}), {kMock});
  EXPECT_EQ(batches(), 1U);
}

// Without evidence a process is checked again 5, 30 and 120 s after the check before, then never.
TEST_F(DotNetTrackerTest, AProcessWithoutEvidenceIsCheckedAgainABoundedNumberOfTimes) {
  seconds at{1};
  tracker().Show(Snapshot(at, {kMock}), {kMock});
  service().Answer(false);
  EXPECT_EQ(changes(), 0) << "nothing to show";
  std::size_t checks = 1;
  for (const seconds delay : kDotNetRechecks) {
    tracker().Show(Snapshot(at + delay - seconds(1), {kMock}), {kMock});
    EXPECT_EQ(batches(), checks) << "before " << delay.count() << " s";
    at += delay;
    tracker().Show(Snapshot(at, {kMock}), {kMock});
    EXPECT_EQ(batches(), ++checks) << delay.count() << " s after";
    service().Answer(false);
  }
  tracker().Show(Snapshot(at + kMuchLater, {kMock}), {kMock});
  EXPECT_EQ(batches(), checks);
}

// A runtime loaded after the first check is found by a recheck.
TEST_F(DotNetTrackerTest, ARecheckFindsALaterRuntime) {
  tracker().Show(Snapshot(seconds(1), {kMock}), {kMock});
  service().Answer(false);
  tracker().Show(Snapshot(kRecheck, {kMock}), {kMock});
  service().Answer(true);
  EXPECT_EQ(changes(), 1);
  EXPECT_EQ(*ResultOf(kMock), Result<bool>(true));
}

// A process that refuses the read keeps the error: neither with nor without .NET.
TEST_F(DotNetTrackerTest, ARefusedProcessIsUnknown) {
  const Error denied = Error::Win32(kErrorAccessDenied, L"mock open");
  tracker().Show(Snapshot(seconds(1), {kMock}), {kMock});
  service().Answer(std::unexpected(denied));
  EXPECT_EQ(changes(), 1) << "its reason shows";
  ASSERT_NE(ResultOf(kMock), nullptr);
  ASSERT_FALSE(*ResultOf(kMock));
  EXPECT_EQ(ResultOf(kMock)->error(), denied);
  tracker().Show(Snapshot(kRecheck, {kMock}), {kMock});
  service().Answer(std::unexpected(denied));
  EXPECT_EQ(changes(), 1) << "the same reason";
}

TEST_F(DotNetTrackerTest, BatchesAreBoundedAndARowScrolledAwayIsNotChecked) {
  std::vector<ProcessKey> keys;
  keys.reserve(3 * kDotNetBatch);
  for (std::uint32_t i = 0; i < 3 * kDotNetBatch; ++i) {
    keys.push_back({.pid = 4 * (i + 1), .create_time = i + 1});
  }
  const auto processes = Snapshot(seconds(1), keys);
  tracker().Show(processes, keys);
  EXPECT_EQ(service().batches().back().size(), kDotNetBatch);
  EXPECT_EQ(service().batches().back().front().process, keys.front()) << "the top row first";
  tracker().Show(processes, {keys.back()});
  service().Answer(false);
  ASSERT_EQ(batches(), 2U);
  ASSERT_EQ(service().batches().back().size(), 1U);
  EXPECT_EQ(service().batches().back().front().process, keys.back());
}

// A path the system refused goes with its error; one no snapshot read is empty.
TEST_F(DotNetTrackerTest, APathThatWasNotReadGoesWithItsError) {
  const Error denied = Error::Win32(kErrorAccessDenied, L"mock path");
  auto processes =
      std::make_shared<snapshot::ProcessSnapshot>(*Snapshot(seconds(1), {kMock, kOther}));
  processes->rows.front().image_path = std::unexpected(denied);
  processes->rows.back().image_path.reset();
  tracker().Show(processes, {kMock, kOther});
  ASSERT_EQ(batches(), 1U);
  ASSERT_EQ(service().batches().front().size(), 2U);
  EXPECT_EQ(service().batches().front().front().image_path,
            Result<std::wstring>(std::unexpected(denied)));
  EXPECT_EQ(service().batches().front().back().image_path, Result<std::wstring>(std::wstring()));
}

// Off, the batch in flight still counts, and the rest on screen waits until it is on again.
TEST_F(DotNetTrackerTest, AnInactiveTrackerStartsNoBatch) {
  std::vector<ProcessKey> keys;
  keys.reserve(2 * kDotNetBatch);
  for (std::uint32_t i = 0; i < 2 * kDotNetBatch; ++i) {
    keys.push_back({.pid = 4 * (i + 1), .create_time = i + 1});
  }
  tracker().Show(Snapshot(seconds(1), keys), keys);
  tracker().SetActive(false);
  service().Answer(true);
  EXPECT_EQ(batches(), 1U);
  ASSERT_NE(ResultOf(keys.front()), nullptr);
  EXPECT_EQ(*ResultOf(keys.front()), Result<bool>(true));
  tracker().SetActive(true);
  ASSERT_EQ(batches(), 2U);
  EXPECT_EQ(service().batches().back().front().process, keys.at(kDotNetBatch));
}

TEST_F(DotNetTrackerTest, AProcessThatLeftIsForgottenAndItsLateResultDropped) {
  tracker().Show(Snapshot(seconds(1), {kMock, kOther}), {kMock, kOther});
  tracker().Show(Snapshot(seconds(2), {kOther}), {kOther});
  service().Answer(true);
  EXPECT_EQ(ResultOf(kMock), nullptr);
  ASSERT_NE(ResultOf(kOther), nullptr);
  tracker().Show(Snapshot(seconds(3), {}), {});
  EXPECT_TRUE(tracker().results()->empty());
  // The PID's next process is another key: checked anew.
  const ProcessKey reused{.pid = kOther.pid, .create_time = 9};
  tracker().Show(Snapshot(seconds(4), {reused}), {reused});
  EXPECT_EQ(batches(), 2U);
}

TEST_F(DotNetTrackerTest, AFailedCheckIsTriedAgainAndStopDropsTheLast) {
  const auto processes = Snapshot(seconds(1), {kMock});
  tracker().Show(processes, {kMock});
  service().Fail(Error::Win32(kErrorAccessDenied, L"mock task"));
  EXPECT_EQ(ResultOf(kMock), nullptr);
  tracker().Show(processes, {kMock});
  EXPECT_EQ(batches(), 2U);
  tracker().Stop();
  EXPECT_EQ(service().cancels(), 1);
  service().Answer(true);
  EXPECT_EQ(ResultOf(kMock), nullptr);
  tracker().Show(processes, {kMock});
  EXPECT_EQ(batches(), 2U);
}

}  // namespace
}  // namespace qi::controllers
