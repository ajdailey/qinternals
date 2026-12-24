// CaptureController on a ManualDispatcher with a fake service: the states and enabled commands of a
// recording, a stop while starting, a capture that ends by itself, failures, clear, export and
// load, and Stop. Every path leaves the busy and background counts at 0.

#include "qi/controllers/capture_controller.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <vector>

#include "capture_fakes.h"
#include "fakes.h"
#include "qi/common/error.h"
#include "qi/services/capture_service.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::controllers {
namespace {

using services::CaptureStatus;
using services::CaptureUpdate;

constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kErrorDiskFull = 112;
constexpr std::uint64_t kEvents = 40;
constexpr std::uint64_t kMoreEvents = 90;

[[nodiscard]] CaptureUpdate Running(std::uint64_t events = kEvents) {
  return {.status = CaptureStatus::kRunning, .events = events};
}
[[nodiscard]] CaptureUpdate Stopped(std::uint64_t events = kEvents) {
  return {.status = CaptureStatus::kStopped, .events = events};
}
[[nodiscard]] Error Canceled() { return Error::Win32(services::kErrorCancelled, L"mock"); }

// Every member is public: the tests reach the fakes.
class CaptureControllerTest : public ::testing::Test {
 public:
  void SetUp() override { controller_->Start(); }
  void TearDown() override {
    EXPECT_EQ(controller_->busy_count(), 0U);
    EXPECT_EQ(controller_->background_count(), 0U);
    EXPECT_TRUE(check_.TakeViolations().empty());
  }

  // The commands enabled now, in CaptureCommand order: S, T(stop), C, E, L or a dash each.
  [[nodiscard]] std::string Commands() const {
    const std::string letters = "STCEL";
    std::string enabled;
    for (std::size_t i = 0; i < kCaptureCommandCount; ++i) {
      enabled.push_back(state().enablement.enabled(static_cast<CaptureCommand>(i)) ? letters.at(i)
                                                                                   : '-');
    }
    return enabled;
  }
  [[nodiscard]] const CaptureState& state() const { return controller_->state(); }
  void Record() {
    controller_->StartCapture({});
    service_.Started(Running());
  }
  void StopRecording() {
    controller_->StopCapture();
    service_.Stopped(Stopped());
  }

  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  FakeCaptureService service_{check_, dispatcher_};
  FakeCaptureView view_{check_};
  std::unique_ptr<CaptureController> controller_ =
      std::make_unique<CaptureController>(service_, view_);
};

TEST_F(CaptureControllerTest, ARecordingPassesThroughEachStateWithItsCommands) {
  EXPECT_EQ(view_.states().size(), 1U);
  EXPECT_EQ(Commands(), "S---L");
  const services::CaptureStart choices{.stacks = false, .costly = true, .file = L"mock.csv"};
  controller_->StartCapture(choices);
  EXPECT_EQ(service_.starts(), std::vector<services::CaptureStart>{choices});
  EXPECT_EQ(state().capture.status, CaptureStatus::kStarting);
  EXPECT_EQ(Commands(), "-T---");
  EXPECT_EQ(controller_->busy_count(), 1U);
  // The service runs before its result is here: still starting.
  service_.Update(Running(0));
  EXPECT_EQ(state().capture.status, CaptureStatus::kStarting);

  service_.Started(Running());
  EXPECT_EQ(state().capture.status, CaptureStatus::kRunning);
  EXPECT_EQ(Commands(), "-TCE-");
  EXPECT_EQ(controller_->busy_count(), 0U);
  EXPECT_EQ(controller_->background_count(), 1U);
  service_.Update(Running(kMoreEvents));
  EXPECT_EQ(state().capture.events, kMoreEvents);

  controller_->StopCapture();
  EXPECT_EQ(state().capture.status, CaptureStatus::kStopping);
  EXPECT_EQ(Commands(), "-----");
  EXPECT_TRUE(service_.stop_call().raises_busy());
  service_.Stopped(Stopped(kMoreEvents));
  EXPECT_EQ(state().capture.status, CaptureStatus::kStopped);
  EXPECT_EQ(Commands(), "S-CEL");
}

TEST_F(CaptureControllerTest, AStopWhileStartingCancelsTheStart) {
  controller_->StartCapture({});
  controller_->StopCapture();
  EXPECT_EQ(service_.start_call().cancels(), 1);
  EXPECT_EQ(state().capture.status, CaptureStatus::kStopping);
  EXPECT_EQ(Commands(), "-----");
  controller_->StopCapture();  // Disabled: nothing more.
  EXPECT_EQ(service_.start_call().cancels(), 1);
  service_.Started(std::unexpected(Canceled()));
  EXPECT_EQ(service_.stop_call().calls(), 0);
  EXPECT_EQ(state().capture.status, CaptureStatus::kStopped);
  EXPECT_EQ(state().failure, CaptureFailure{});
  EXPECT_EQ(Commands(), "S---L");
}

TEST_F(CaptureControllerTest, AStartThatWonAgainstItsCancelIsStopped) {
  controller_->StartCapture({});
  controller_->StopCapture();
  service_.Started(Running());
  ASSERT_TRUE(service_.stop_call().pending());
  EXPECT_TRUE(service_.stop_call().raises_busy());
  EXPECT_EQ(state().capture.status, CaptureStatus::kStopping);
  service_.Stopped(Stopped());
  EXPECT_EQ(state().capture.status, CaptureStatus::kStopped);
}

TEST_F(CaptureControllerTest, ACaptureThatEndsByItselfIsStoppedAndKeepsItsReason) {
  Record();
  const CaptureUpdate ended{
      .status = CaptureStatus::kEnded, .events = kEvents, .reason = L"a session ended"};
  service_.Update(ended);
  service_.Update(ended);  // One stop, not one an update.
  EXPECT_EQ(service_.stop_call().calls(), 1);
  EXPECT_FALSE(service_.stop_call().raises_busy());
  EXPECT_EQ(state().capture.status, CaptureStatus::kEnded);
  EXPECT_EQ(Commands(), "-----");
  service_.Stopped(CaptureUpdate{
      .status = CaptureStatus::kStopped, .events = kMoreEvents, .reason = L"a session ended"});
  EXPECT_EQ(state().capture.status, CaptureStatus::kEnded);
  EXPECT_EQ(state().capture.reason, L"a session ended");
  EXPECT_EQ(state().capture.events, kMoreEvents);
  EXPECT_EQ(Commands(), "S-CEL");
  EXPECT_EQ(controller_->background_count(), 0U);
  controller_->StartCapture({});
  EXPECT_EQ(state().capture.status, CaptureStatus::kStarting);
  service_.Started(Running());
  EXPECT_EQ(state().capture.status, CaptureStatus::kRunning);
  StopRecording();
}

TEST_F(CaptureControllerTest, AFailedStartSaysWhyAndKeepsWhatWasRecorded) {
  Record();
  StopRecording();
  service_.current() = Stopped();
  controller_->StartCapture({});
  EXPECT_EQ(state().capture.events, 0U);
  service_.Started(std::unexpected(Error::Win32(services::kErrorElevationRequired, L"mock start")));
  EXPECT_EQ(state().failure.code, services::kErrorElevationRequired);
  EXPECT_NE(state().failure.text.find(L"mock start"), std::wstring::npos);
  EXPECT_EQ(state().capture.events, kEvents);
  EXPECT_EQ(Commands(), "S-CEL");
  controller_->StartCapture({});
  EXPECT_EQ(state().failure, CaptureFailure{});
  service_.Started(std::unexpected(Canceled()));  // Not by the user: it says so.
  EXPECT_EQ(state().failure.code, services::kErrorCancelled);
}

TEST_F(CaptureControllerTest, AFailedStopLeavesARunningCaptureCountedAndStopEnabled) {
  Record();
  service_.current() = Running();
  controller_->StopCapture();
  service_.Stopped(std::unexpected(Error::Win32(kErrorAccessDenied, L"mock stop")));
  EXPECT_EQ(state().failure.code, kErrorAccessDenied);
  EXPECT_EQ(Commands(), "-TCE-");
  EXPECT_EQ(controller_->background_count(), 1U);
  service_.Update(Running(kMoreEvents));
  EXPECT_EQ(state().capture.events, kMoreEvents);
  service_.current() = Stopped();
  controller_->StopCapture();
  service_.Stopped(std::unexpected(Error::Win32(kErrorAccessDenied, L"mock stop")));
  EXPECT_EQ(controller_->background_count(), 0U) << "it stopped all the same";
}

TEST_F(CaptureControllerTest, AnUpdateOfAnEarlierCaptureIsDropped) {
  Record();
  const std::uint64_t first = service_.update_generation();
  StopRecording();
  Record();
  service_.UpdateFrom(first, Running(kMoreEvents));
  EXPECT_EQ(state().capture.events, kEvents);
  StopRecording();
}

TEST_F(CaptureControllerTest, ClearWhileRunningShowsTheStateItLeaves) {
  controller_->ClearCapture();
  EXPECT_EQ(service_.clears(), 0);  // Disabled before a capture.
  Record();
  service_.current() = Running(0);
  controller_->ClearCapture();
  EXPECT_EQ(service_.clears(), 1);
  EXPECT_EQ(state().capture.events, 0U);
  EXPECT_EQ(state().capture.status, CaptureStatus::kRunning);
  StopRecording();
}

// The rows a running capture still has are those the clear drops.
TEST_F(CaptureControllerTest, ExportWaitsForAClearToShow) {
  Record();
  service_.current() = Running();
  service_.current().clearing = true;
  controller_->ClearCapture();
  EXPECT_EQ(Commands(), "-TC--");
  controller_->ExportCapture(L"mock.csv");
  EXPECT_TRUE(service_.exports().empty());
  service_.Update(service_.current());
  EXPECT_EQ(Commands(), "-TC--");
  service_.Update(Running(0));
  EXPECT_EQ(Commands(), "-TCE-");
  StopRecording();
}

TEST_F(CaptureControllerTest, AnExportRunsBesideTheCaptureOneAtATime) {
  Record();
  controller_->ExportCapture(L"mock.csv");
  EXPECT_EQ(state().exported.status, ExportStatus::kWriting);
  EXPECT_EQ(Commands(), "-TC--");
  EXPECT_EQ(controller_->busy_count(), 1U);
  controller_->ExportCapture(L"other.csv");
  EXPECT_EQ(service_.exports(), std::vector<std::wstring>{L"mock.csv"});
  service_.Progress({.written = 1, .total = kEvents});
  EXPECT_EQ(state().exported.progress, (services::ExportProgress{.written = 1, .total = kEvents}));
  StopRecording();
  EXPECT_EQ(Commands(), "S-C-L");
  EXPECT_EQ(state().exported.path, L"mock.csv");
  service_.Exported(services::ExportedFile{.rows = kEvents, .path = L"mock (2).csv"});
  EXPECT_EQ(state().exported.status, ExportStatus::kWritten);
  EXPECT_EQ(state().exported.progress.written, kEvents);
  EXPECT_EQ(state().exported.path, L"mock (2).csv") << "where the file is";
  EXPECT_FALSE(state().exported.held);
  EXPECT_EQ(Commands(), "S-CEL");
  controller_->ExportCapture(L"mock.csv");
  service_.Exported(
      services::ExportedFile{.rows = kEvents, .path = L"mock.csv.7.tmp", .held = true});
  EXPECT_EQ(state().exported.path, L"mock.csv.7.tmp");
  EXPECT_TRUE(state().exported.held);
}

TEST_F(CaptureControllerTest, ACanceledAndAFailedExportDiffer) {
  Record();
  StopRecording();
  controller_->ExportCapture(L"mock.csv");
  controller_->CancelExport();
  EXPECT_EQ(service_.export_call().cancels(), 1);
  service_.Exported(std::unexpected(Canceled()));
  EXPECT_EQ(state().exported.status, ExportStatus::kCanceled);
  EXPECT_EQ(state().exported.failure, CaptureFailure{});
  controller_->CancelExport();  // None in progress.
  EXPECT_EQ(service_.export_call().cancels(), 1);
  controller_->ExportCapture(L"mock.csv");
  service_.Exported(std::unexpected(Error::Win32(kErrorDiskFull, L"mock write")));
  EXPECT_EQ(state().exported.status, ExportStatus::kFailed);
  EXPECT_EQ(state().exported.failure.code, kErrorDiskFull);
}

TEST_F(CaptureControllerTest, AnUpdateThatChangesNothingIsNotShownAgain) {
  controller_->StartCapture({});
  service_.Started(Running());
  service_.Update(Running(kMoreEvents));
  const std::size_t shown = view_.states().size();
  service_.Update(Running(kMoreEvents));
  EXPECT_EQ(view_.states().size(), shown);
  controller_->Stop();
}

TEST_F(CaptureControllerTest, StopCancelsWhatRunsAndAppliesNothingAfter) {
  Record();
  controller_->ExportCapture(L"mock.csv");
  controller_->Stop();
  EXPECT_EQ(service_.export_call().cancels(), 1);
  EXPECT_EQ(Commands(), "-----");
  EXPECT_EQ(controller_->background_count(), 0U);
  const std::size_t shown = view_.states().size();
  service_.Update(Running(kMoreEvents));
  service_.Exported(services::ExportedFile{.rows = kEvents, .path = L"mock.csv"});
  controller_->Stop();
  controller_->StartCapture({});
  EXPECT_EQ(view_.states().size(), shown);
  EXPECT_EQ(service_.starts().size(), 1U);
}

TEST_F(CaptureControllerTest, StopWhileStartingCancelsTheStart) {
  controller_->StartCapture({});
  controller_->Stop();
  EXPECT_EQ(service_.start_call().cancels(), 1);
  const std::size_t shown = view_.states().size();
  service_.Started(Running());
  EXPECT_EQ(view_.states().size(), shown);
  EXPECT_EQ(Commands(), "-----");
}

TEST_F(CaptureControllerTest, ALoadShowsTheFilesCaptureWithItsCommands) {
  EXPECT_EQ(Commands(), "S---L");
  const services::CaptureLoad load{.file = L"mock.qic", .output = L"mock.csv"};
  controller_->LoadCapture(load);
  EXPECT_EQ(service_.loads(), std::vector{load});
  EXPECT_TRUE(state().loading);
  EXPECT_TRUE(service_.load_call().raises_busy());
  EXPECT_EQ(Commands(), "-----");
  controller_->LoadCapture({.file = L"other.qic"});
  controller_->StartCapture({});
  EXPECT_EQ(service_.loads().size(), 1U);
  EXPECT_TRUE(service_.starts().empty());
  service_.Loaded(Stopped(kMoreEvents));
  EXPECT_FALSE(state().loading);
  EXPECT_EQ(state().capture.events, kMoreEvents);
  EXPECT_EQ(Commands(), "S-CEL");
  EXPECT_EQ(controller_->background_count(), 0U);
}

TEST_F(CaptureControllerTest, AFailedOrCanceledLoadKeepsTheLastCapture) {
  Record();
  EXPECT_EQ(Commands(), "-TCE-");
  service_.Update({.status = CaptureStatus::kEnded, .events = kEvents, .reason = L"mock end"});
  service_.Stopped(Stopped());
  controller_->LoadCapture({.file = L"mock.qic"});
  service_.Loaded(std::unexpected(Error::Win32(services::kErrorFileCorrupt, L"mock load")));
  EXPECT_EQ(state().failure.code, services::kErrorFileCorrupt);
  EXPECT_EQ(state().capture.events, kEvents);
  EXPECT_EQ(state().capture.status, CaptureStatus::kEnded);
  EXPECT_FALSE(state().capture.file_refused);
  EXPECT_EQ(Commands(), "S-CEL");
  service_.current().file_refused = true;
  controller_->LoadCapture({.file = L"mock.qic"});
  service_.Loaded(std::unexpected(Error::Win32(services::kErrorFileReadOnly, L"mock file")));
  EXPECT_TRUE(state().capture.file_refused) << "the failure is the output's";
  EXPECT_EQ(state().capture.events, kEvents);
  controller_->LoadCapture({.file = L"mock.qic"});
  EXPECT_EQ(state().failure, CaptureFailure{});
  controller_->CancelLoad();
  EXPECT_EQ(service_.load_call().cancels(), 1);
  service_.Loaded(std::unexpected(Canceled()));
  EXPECT_EQ(state().failure, CaptureFailure{});
  EXPECT_EQ(state().capture.events, kEvents);
  controller_->LoadCapture({.file = L"mock.qic"});
  service_.Loaded(Stopped(kMoreEvents));
  EXPECT_EQ(state().capture.status, CaptureStatus::kStopped) << "the ended one is gone";
}

TEST_F(CaptureControllerTest, StopCancelsALoad) {
  controller_->LoadCapture({.file = L"mock.qic"});
  controller_->Stop();
  EXPECT_EQ(service_.load_call().cancels(), 1);
  const std::size_t shown = view_.states().size();
  service_.Loaded(Stopped());
  EXPECT_EQ(view_.states().size(), shown);
}

}  // namespace
}  // namespace qi::controllers
