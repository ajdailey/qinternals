// CaptureCommand over a fake CaptureService: --seconds, both Ctrl+C steps, a capture that ends by
// itself, a load, what is said on stderr, and the exit codes.

#include "qi/cli/capture_command.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "capture_fakes.h"
#include "capture_texts.h"
#include "fakes.h"
#include "qi/common/error.h"
#include "qi/log/command_line.h"
#include "qi/services/capture_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::cli {
namespace {

using namespace std::chrono_literals;
using services::CaptureStatus;
using services::CaptureUpdate;
using Lines = std::vector<std::wstring>;

constexpr std::uint32_t kErrorOutOfMemory = 14;
constexpr std::uint32_t kErrorDiskFull = 112;
constexpr std::uint64_t kEvents = 70;
constexpr std::uint64_t kDiscarded = 9;
constexpr std::uint32_t kSeconds = 12;
constexpr std::chrono::milliseconds kBound = kSeconds * 1s;
constexpr std::chrono::milliseconds kTick{100};

[[nodiscard]] CaptureUpdate At(std::chrono::milliseconds elapsed,
                               CaptureStatus status = CaptureStatus::kRunning) {
  return {.status = status, .events = kEvents, .elapsed = elapsed};
}

// Every member is public: the tests reach the fakes.
class CaptureCommandTest : public ::testing::Test {
 public:
  void TearDown() override { EXPECT_TRUE(check_.TakeViolations().empty()); }

  void Start(log::CaptureArguments arguments, bool elevated = false) {
    command_ = std::make_unique<CaptureCommand>(
        std::move(arguments), test::MockCaptureTexts(),
        [this](std::wstring line) {
          err_.push_back(std::move(line));
          return true;
        },
        elevated);
    command_->Start(service_, [this] { ++finished_; });
  }
  void Record(log::CaptureArguments arguments) {
    Start(std::move(arguments));
    service_.Started(At(0ms));
  }
  // The exit code after the dispatcher stopped.
  [[nodiscard]] int Finish() {
    command_->Finish();
    return command_->exit_code();
  }

  controllers::ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  controllers::FakeCaptureService service_{check_, dispatcher_};
  Lines err_;
  int finished_ = 0;
  std::unique_ptr<CaptureCommand> command_;
};

TEST_F(CaptureCommandTest, SecondsEndTheRecordingAndTheFileFollows) {
  Start({.output = L"mock.csv", .seconds = kSeconds, .costly = true, .no_stacks = true});
  EXPECT_EQ(service_.starts(), std::vector<services::CaptureStart>{(services::CaptureStart{
                                   .stacks = false, .costly = true, .file = L"mock.csv"})});
  EXPECT_TRUE(err_.empty());
  service_.Started(At(0ms));
  service_.Update(At(kBound - 2s - kTick));
  service_.Update(At(kBound - 2s));
  service_.Update(At(kBound - kTick));
  EXPECT_FALSE(service_.stop_call().pending());
  service_.Update(At(kBound));
  ASSERT_TRUE(service_.stop_call().pending());
  service_.Update(At(kBound + kTick));
  EXPECT_EQ(service_.stop_call().calls(), 1);
  service_.Stopped(At(kBound + kTick, CaptureStatus::kStopped));
  EXPECT_EQ(service_.exports(), Lines{L"mock.csv"});
  EXPECT_EQ(finished_, 0);
  service_.Exported(services::ExportedFile{.rows = kEvents + 1, .path = L"mock.csv"});
  EXPECT_EQ(finished_, 1);
  EXPECT_EQ(Finish(), kHandlesOk);
  EXPECT_EQ(err_, (Lines{L"recording 12 s", L"at 10 s: 70 events, 0 lost", L"70 events in 12 s",
                         L"writing mock.csv", L"71 rows in mock.csv"}));
}

TEST_F(CaptureCommandTest, WithoutAFileCtrlCPrintsTheCountsAndEnds) {
  Record({});
  command_->Interrupt();
  service_.Stopped(CaptureUpdate{.status = CaptureStatus::kStopped,
                                 .events = kEvents,
                                 .discarded = kDiscarded,
                                 .losses = {.dropped = 1},
                                 .reason = L"mock reason",
                                 .complete = false});
  EXPECT_EQ(finished_, 1);
  EXPECT_TRUE(service_.exports().empty());
  EXPECT_EQ(Finish(), kHandlesOk);
  EXPECT_EQ(err_, (Lines{L"recording", L"incomplete: mock reason", L"70 events in 0 s",
                         L"9 discarded", L"lost: 1 dropped"}));
}

TEST_F(CaptureCommandTest, CtrlCBeforeRecordingWritesNoFile) {
  Start({.output = L"mock.csv"});
  command_->Interrupt();
  EXPECT_EQ(service_.start_call().cancels(), 1);
  service_.Started(std::unexpected(Error::Win32(services::kErrorCancelled, L"mock")));
  EXPECT_EQ(finished_, 1);
  EXPECT_TRUE(service_.exports().empty());
  EXPECT_EQ(Finish(), kHandlesFailed);
  EXPECT_EQ(err_, Lines{L"canceled"});
}

TEST_F(CaptureCommandTest, AShutdownWhileWritingSaysTheFileIsNotThere) {
  Record({.output = L"mock.csv"});
  command_->Interrupt();
  service_.Stopped(At(1s, CaptureStatus::kStopped));
  command_->Interrupt();  // The first Ctrl+C can come after --seconds has ended the recording.
  EXPECT_EQ(service_.export_call().cancels(), 0);
  EXPECT_EQ(Finish(), kHandlesFailed);
  EXPECT_EQ(service_.export_call().cancels(), 1);
  EXPECT_EQ(finished_, 0);
  EXPECT_EQ(err_, (Lines{L"recording", L"70 events in 1 s", L"writing mock.csv", L"again to cancel",
                         L"mock.csv not written"}));
}

TEST_F(CaptureCommandTest, ACaptureThatEndsByItselfIsWrittenAndSaidSo) {
  Record({.output = L"mock.csv"});
  CaptureUpdate ended = At(3s, CaptureStatus::kEnded);
  ended.reason = L"a session ended";
  ended.ended = true;
  service_.Update(ended);
  EXPECT_TRUE(service_.exports().empty());  // Its last events are not stored yet.
  ended.status = CaptureStatus::kStopped;
  service_.Stopped(ended);
  service_.Exported(services::ExportedFile{.rows = kEvents, .path = L"mock.csv"});
  EXPECT_EQ(Finish(), kHandlesOk);
  EXPECT_EQ(err_, (Lines{L"recording", L"ended: a session ended", L"70 events in 3 s",
                         L"writing mock.csv", L"70 rows in mock.csv"}));
}

TEST_F(CaptureCommandTest, AFailedStartAndAFailedWriteExitOne) {
  Start({.output = L"mock.csv"});
  service_.Started(std::unexpected(Error::Win32(services::kErrorElevationRequired, L"mock")));
  EXPECT_EQ(finished_, 1);
  EXPECT_EQ(Finish(), kHandlesFailed);
  EXPECT_EQ(err_, Lines{L"administrator"});

  err_.clear();
  Record({.output = L"mock.csv"});
  command_->Interrupt();
  service_.Stopped(At(1s, CaptureStatus::kStopped));
  service_.Exported(std::unexpected(Error::Win32(kErrorDiskFull, L"mock write")));
  EXPECT_EQ(finished_, 2);
  EXPECT_EQ(Finish(), kHandlesFailed);
  ASSERT_FALSE(err_.empty());
  EXPECT_EQ(err_.back(), L"mock.csv failed: full 112");
}

TEST_F(CaptureCommandTest, AFileWrittenBesideTheOldOneIsNamedAndExitsZero) {
  Record({.output = L"mock.csv"});
  command_->Interrupt();
  service_.Stopped(At(1s, CaptureStatus::kStopped));
  service_.Exported(services::ExportedFile{.rows = kEvents, .path = L"mock (2).csv"});
  EXPECT_EQ(finished_, 1);
  EXPECT_EQ(Finish(), kHandlesOk);
  EXPECT_EQ(err_, (Lines{L"recording", L"70 events in 1 s", L"writing mock.csv",
                         L"mock.csv stays, see mock (2).csv", L"70 rows in mock (2).csv"}));
}

TEST_F(CaptureCommandTest, AFileAnotherProgramHoldsIsNamedAndExitsZero) {
  Record({.output = L"mock.csv"});
  command_->Interrupt();
  service_.Stopped(At(1s, CaptureStatus::kStopped));
  service_.Exported(
      services::ExportedFile{.rows = kEvents, .path = L"mock.csv.7.tmp", .held = true});
  EXPECT_EQ(finished_, 1);
  EXPECT_EQ(Finish(), kHandlesOk);
  EXPECT_EQ(err_, (Lines{L"recording", L"70 events in 1 s", L"writing mock.csv",
                         L"mock.csv is still mock.csv.7.tmp", L"70 rows in mock.csv.7.tmp"}));
}

TEST_F(CaptureCommandTest, AFileTheStartRefusedIsTheReasonGiven) {
  Start({.output = L"mock.csv"});
  service_.current().file_refused = true;
  service_.Started(std::unexpected(Error::Win32(services::kErrorSharingViolation, L"mock open")));
  EXPECT_EQ(Finish(), kHandlesFailed);
  EXPECT_EQ(err_, Lines{L"no start for mock.csv: open 32"});
}

// The merge failed during the start: whatever state the service shows, nothing was recorded.
TEST_F(CaptureCommandTest, AFailedStartEndsTheCommandInEveryState) {
  for (const CaptureStatus status : {CaptureStatus::kStopped, CaptureStatus::kEnded}) {
    finished_ = 0;
    err_.clear();
    Start({.output = L"mock.csv", .seconds = kSeconds});
    service_.current() = At(0ms, status);
    service_.Started(std::unexpected(Error::Win32(kErrorOutOfMemory, L"mock merge")));
    EXPECT_EQ(finished_, 1);
    EXPECT_EQ(Finish(), kHandlesFailed);
    ASSERT_EQ(err_.size(), 1U);
    EXPECT_TRUE(err_.front().starts_with(L"no start: mock merge"));
  }
}

TEST_F(CaptureCommandTest, CostlyRowsThatAreNotThereAreSaidOnce) {
  Start({.costly = true});
  CaptureUpdate running = At(0ms);
  running.costly = services::CostlyRows::kUnavailable;
  running.costly_reason = L"mock build";
  service_.Started(running);
  running.elapsed = 1s;
  service_.Update(running);
  EXPECT_EQ(err_, (Lines{L"recording", L"no costly rows: mock build"}));
  EXPECT_EQ(Finish(), kHandlesFailed);
}

// A stop that fails still writes what is stored.
TEST_F(CaptureCommandTest, AFailedStopIsSaidAndTheFileWritten) {
  Record({.output = L"mock.csv"});
  service_.current() = At(2s);
  command_->Interrupt();
  service_.Stopped(std::unexpected(Error::Win32(kErrorDiskFull, L"mock stop")));
  EXPECT_EQ(service_.exports(), Lines{L"mock.csv"});
  service_.Exported(services::ExportedFile{.rows = kEvents, .path = L"mock.csv"});
  EXPECT_EQ(finished_, 1);
  EXPECT_EQ(Finish(), kHandlesOk);
  ASSERT_GT(err_.size(), 1U);
  EXPECT_TRUE(err_.at(1).starts_with(L"no stop: mock stop"));
}

TEST_F(CaptureCommandTest, ALoadPrintsTheCountsOfTheFileAndWritesTheCsv) {
  Start({.output = L"mock.csv", .load = L"mock.qic"});
  EXPECT_TRUE(service_.starts().empty());
  EXPECT_EQ(service_.loads(),
            (std::vector{services::CaptureLoad{.file = L"mock.qic", .output = L"mock.csv"}}));
  EXPECT_EQ(err_, Lines{L"reading mock.qic"});
  service_.Loaded(CaptureUpdate{.status = CaptureStatus::kStopped,
                                .events = kEvents,
                                .discarded = kDiscarded,
                                .losses = {.dropped = 1},
                                .elapsed = kBound,
                                .costly = services::CostlyRows::kUnavailable,
                                .costly_reason = L"mock build",
                                .reason = L"mock reason",
                                .ended = true,
                                .complete = false});
  EXPECT_EQ(service_.exports(), Lines{L"mock.csv"});
  service_.Exported(services::ExportedFile{.rows = kEvents, .path = L"mock.csv"});
  EXPECT_EQ(finished_, 1);
  EXPECT_EQ(Finish(), kHandlesOk);
  EXPECT_EQ(err_, (Lines{L"reading mock.qic", L"no costly rows: mock build", L"ended: mock reason",
                         L"70 events in 12 s", L"9 discarded", L"lost: 1 dropped",
                         L"writing mock.csv", L"70 rows in mock.csv"}));
}

TEST_F(CaptureCommandTest, AnElevatedLoadSaysThatItNeedsNoRights) {
  Start({.load = L"mock.qic"}, true);
  ASSERT_FALSE(err_.empty());
  EXPECT_EQ(err_.front(), L"no rights needed");
  service_.Loaded(CaptureUpdate{.status = CaptureStatus::kStopped, .events = kEvents});
  EXPECT_EQ(std::ranges::count(err_, L"no rights needed"), 1);
  EXPECT_EQ(Finish(), kHandlesOk);
}

TEST_F(CaptureCommandTest, OnlyAnElevatedLoadSpeaksOfRights) {
  Start({.load = L"mock.qic"});
  service_.Loaded(CaptureUpdate{.status = CaptureStatus::kStopped, .events = kEvents});
  Start({}, true);
  EXPECT_EQ(std::ranges::count(err_, L"no rights needed"), 0);
}

TEST_F(CaptureCommandTest, ALoadWithoutAFileEndsWithTheCounts) {
  Start({.load = L"mock.qic"});
  service_.Loaded(CaptureUpdate{.events = kEvents, .reason = L"mock reason", .complete = false});
  EXPECT_EQ(finished_, 1);
  EXPECT_TRUE(service_.exports().empty());
  EXPECT_EQ(Finish(), kHandlesOk);
  EXPECT_EQ(err_, (Lines{L"reading mock.qic", L"incomplete: mock reason", L"70 events in 0 s"}));
}

TEST_F(CaptureCommandTest, AFailedAndACanceledLoadSayWhyAndFail) {
  Start({.load = L"mock.qic"});
  service_.Loaded(std::unexpected(Error::Win32(services::kErrorFileCorrupt, L"mock")));
  EXPECT_EQ(finished_, 1);
  EXPECT_EQ(Finish(), kHandlesFailed);
  EXPECT_EQ(err_, (Lines{L"reading mock.qic", L"mock.qic unread: damaged 1392"}));

  err_.clear();
  Start({.output = L"mock.csv", .load = L"mock.qic"});
  command_->Interrupt();
  EXPECT_EQ(service_.load_call().cancels(), 1);
  service_.Loaded(std::unexpected(Error::Win32(services::kErrorCancelled, L"mock")));
  EXPECT_EQ(finished_, 2);
  EXPECT_EQ(Finish(), kHandlesFailed);
  EXPECT_EQ(err_, (Lines{L"reading mock.qic", L"mock.qic not read"}));
  EXPECT_TRUE(service_.exports().empty());

  err_.clear();
  service_.current().file_refused = true;
  Start({.output = L"mock.csv", .load = L"mock.qic"});
  service_.Loaded(std::unexpected(Error::Win32(services::kErrorFileReadOnly, L"mock")));
  EXPECT_EQ(finished_, 3);
  EXPECT_EQ(Finish(), kHandlesFailed);
  EXPECT_EQ(err_, (Lines{L"reading mock.qic", L"mock.csv failed: read-only 6009"}));
}

}  // namespace
}  // namespace qi::cli
