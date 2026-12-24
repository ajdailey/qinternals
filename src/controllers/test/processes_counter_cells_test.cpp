// The Network and Disk cells of the Processes tab, from the state and the rows the page reads: they
// show no earlier session's counts.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>

#include "processes_counters_fixture.h"
#include "qi/common/error.h"
#include "qi/services/counters.h"
#include "qi/services/process_service.h"

namespace qi::controllers {
namespace {

using services::CounterStatus;

class ProcessesCounterCellsTest : public ProcessesCountersTest {
 protected:
  void FailBoth() {
    const Error error = Error::Win32(kErrorAccessDenied, L"StartTraceW");
    Deliver({.status = CounterStatus::kUnavailable, .error = error});
    DeliverDisk({.status = CounterStatus::kUnavailable, .error = error});
  }
  void HideAndShow() {
    controller().SetVisible(false);
    controller().SetVisible(true);
  }
  // The rows show rate 1 of both sessions.
  void ShowTheFirstSessions() {
    controller().Start();
    DeliverBoth(1);
    ShowPair(Pair(1, {kMockProcess}));
    ExpectCells(1, 1);
  }
  // New sessions while the rows carry the earlier ones' counts: each column's cells are blank until
  // the rows that carry its session's first rates, one arrangement a session.
  void ExpectBlankUntilTheNewRates() {
    const std::size_t requested = service().requests().size();
    ExpectCells(0, 0);
    DeliverBothUnrated();
    ExpectCells(0, 0);
    DeliverBoth(2);
    ExpectCells(0, 0);
    CompleteArrangement();
    ExpectCells(2, 0);
    CompleteArrangement();
    ExpectCells(2, 2);
    DeliverBoth(3);
    ExpectCells(2, 2);
    EXPECT_EQ(service().requests().size(), requested + 2);
  }
};

TEST_F(ProcessesCounterCellsTest, PausedWhileHiddenNoEarlierSessionsCountsShow) {
  ShowTheFirstSessions();
  controller().SetVisible(false);
  controller().TogglePause();
  controller().SetVisible(true);
  ExpectBlankUntilTheNewRates();
}

TEST_F(ProcessesCounterCellsTest, LiveNoEarlierSessionsCountsShow) {
  ShowTheFirstSessions();
  HideAndShow();
  ExpectBlankUntilTheNewRates();
}

TEST_F(ProcessesCounterCellsTest, PausedAfterAFailureNoEarlierSessionsCountsShow) {
  ShowTheFirstSessions();
  controller().TogglePause();
  FailBoth();
  ExpectCells(0, 0);
  HideAndShow();
  ExpectBlankUntilTheNewRates();
}

// The arrangement in flight took the first sessions' counts, and lands after the next ones' rates.
TEST_F(ProcessesCounterCellsTest, RowsArrangedBeforeAHideShowNoCountsAfterTheShow) {
  ShowTheFirstSessions();
  service().Publish(Pair(2, {kMockProcess}));
  dispatcher().Drain();
  HideAndShow();
  DeliverBoth(2);
  CompleteArrangement();
  ExpectCells(0, 0);
  CompleteArrangement();
  ExpectCells(2, 2);
  EXPECT_EQ(service().arranging(), 0U);
}

// An interval change starts a failed session again without a show.
TEST_F(ProcessesCounterCellsTest, AnIntervalChangeAfterAFailureShowsNoEarlierSessionsCounts) {
  ShowTheFirstSessions();
  FailBoth();
  controller().SetInterval(services::kUpdateIntervals.back());
  ExpectBlankUntilTheNewRates();
}

// The pause kept the first sessions' counts while the next ones ran: the resume arranges once for
// both, with a newer pair or without, and the cells are blank until those rows.
TEST_F(ProcessesCounterCellsTest, AResumeOntoNewSessionsArrangesOnce) {
  ShowTheFirstSessions();
  for (const std::uint64_t rate : {2U, 3U}) {
    controller().TogglePause();
    HideAndShow();
    DeliverBoth(rate);
    ExpectCells(rate - 1, rate - 1);
    if (rate == 3) {
      service().Publish(Pair(rate, {kMockProcess}));
      dispatcher().Drain();
    }
    const std::size_t requested = service().requests().size();
    controller().TogglePause();
    ExpectCells(0, 0);
    EXPECT_EQ(service().requests().size(), requested + 1);
    CompleteArrangement();
    ExpectCells(rate, rate);
    EXPECT_EQ(service().arranging(), 0U);
  }
}

}  // namespace
}  // namespace qi::controllers
