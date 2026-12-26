// CaptureService::Start: what is refused before any session, a start that fails or is canceled, and
// its options.

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <new>
#include <string>
#include <system_error>
#include <utility>

#include "capture_service_fixture.h"
#include "fake_capture_backend.h"
#include "qi/capture/capture_specs.h"
#include "qi/common/error.h"
#include "qi/services/capture_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using capture::test::FakeBackend;

constexpr std::uint32_t kErrorOutOfMemory = 14;

class CaptureStartTest : public test::CaptureServiceFixture {};

TEST_F(CaptureStartTest, AFileThatCannotBeWrittenFailsTheStartBeforeAnySession) {
  const test_support::ScopedTempDir folder;
  Make(Backend());
  static_cast<void>(Start({.file = (folder.path() / L"none" / L"mock.csv").wstring()}));
  ASSERT_TRUE(Done(started_));
  EXPECT_FALSE(started_->result.has_value());
  static_cast<void>(Start({.file = folder.path().wstring()}));
  ASSERT_TRUE(Done(started_));
  ASSERT_FALSE(started_->result.has_value());
  EXPECT_EQ(started_->result.error().code(), kErrorDirectoryNotSupported);
  EXPECT_TRUE(calls_->Taken().empty());

  static_cast<void>(Start({.file = (folder.path() / L"mock.csv").wstring()}));
  ASSERT_TRUE(Done(started_));
  EXPECT_TRUE(started_->result.has_value());
  EXPECT_EQ(FilesIn(folder), 1) << "the file that the export writes";
  Stop();
  EXPECT_TRUE(Done(stopped_));
  // The service holds the file and its folder until the export or the shutdown.
  workers_.Shutdown(workers::Trigger::kRunEnd);
}

// The file's folder has a name of its own until the export: what the start checked is where the
// capture goes.
TEST_F(CaptureStartTest, TheFolderOfTheFileStaysUntilTheExport) {
  const test_support::ScopedTempDir dir;
  const std::filesystem::path folder = dir.path() / L"captures";
  std::filesystem::create_directory(folder);
  const std::filesystem::path file = folder / L"mock.csv";
  Make(Backend());
  static_cast<void>(Start({.file = file.wstring()}));
  ASSERT_TRUE(Done(started_));
  ASSERT_TRUE(started_->result.has_value()) << started_->result.error().ToString();
  std::error_code moved;
  std::filesystem::rename(folder, dir.path() / L"moved", moved);
  EXPECT_TRUE(moved);
  Stop();
  ASSERT_TRUE(Done(stopped_));
  const auto exported = std::make_shared<test::Outcome<ExportedFile>>();
  static_cast<void>(service_->Export(
      file.wstring(), ++generation_, Enter(Busy::kBusy),
      [](std::uint64_t, const ExportProgress&) {}, Into(exported)));
  ASSERT_TRUE(Done(exported));
  ASSERT_TRUE(exported->result.has_value()) << exported->result.error().ToString();
  EXPECT_EQ(exported->result->path, file.wstring());
  EXPECT_TRUE(std::filesystem::exists(file));
  EXPECT_EQ(std::distance(std::filesystem::directory_iterator(folder), {}), 1);
}

// Neither the next start nor the end of the program leaves the file of a capture that was not
// exported.
TEST_F(CaptureStartTest, AFileThatNoExportWroteIsDeleted) {
  const test_support::ScopedTempDir folder;
  Make(Backend());
  for (const wchar_t* name : {L"first.csv", L"second.csv"}) {
    static_cast<void>(Start({.file = (folder.path() / name).wstring()}));
    ASSERT_TRUE(Done(started_));
    ASSERT_TRUE(started_->result.has_value()) << started_->result.error().ToString();
    Stop();
    ASSERT_TRUE(Done(stopped_));
    EXPECT_EQ(FilesIn(folder), 1) << name;
  }
  workers_.Shutdown(workers::Trigger::kRunEnd);
  EXPECT_EQ(FilesIn(folder), 0);
}

TEST_F(CaptureStartTest, AReadOnlyFileFailsTheStartBeforeAnySession) {
  // Windows sets the read-only attribute only when all three go.
  constexpr auto kWrite = std::filesystem::perms::owner_write |
                          std::filesystem::perms::group_write |
                          std::filesystem::perms::others_write;
  const test_support::ScopedTempDir folder;
  const std::filesystem::path file = folder.path() / L"mock.csv";
  std::ofstream(file) << "old";
  std::filesystem::permissions(file, kWrite, std::filesystem::perm_options::remove);
  Make(Backend());
  static_cast<void>(Start({.file = file.wstring()}));
  ASSERT_TRUE(Done(started_));
  std::filesystem::permissions(file, kWrite, std::filesystem::perm_options::add);
  ASSERT_FALSE(started_->result.has_value());
  EXPECT_EQ(started_->result.error().code(), kErrorFileReadOnly);
  EXPECT_TRUE(service_->Current().file_refused);
  EXPECT_TRUE(calls_->Taken().empty());
  EXPECT_EQ(FilesIn(folder), 1);
}

// The file cannot be written either: the rights are what the user has to know.
TEST_F(CaptureStartTest, AnUnelevatedStartIsRefusedBeforeItsFileIsLookedAt) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->elevated = false;
  Make(std::move(backend));
  const test_support::ScopedTempDir folder;
  static_cast<void>(Start({.file = (folder.path() / L"none" / L"mock.csv").wstring()}));
  ASSERT_TRUE(Done(started_));
  ASSERT_FALSE(started_->result.has_value());
  EXPECT_EQ(started_->result.error().code(), kErrorElevationRequired);
  EXPECT_FALSE(service_->Current().file_refused);
}

// The merge's first turn fails while the start is held after it started the threads. A merge that
// failed stops the sessions once its failure is set, which releases the start.
TEST_F(CaptureStartTest, AMergeThatFailsDuringTheStartLeavesNothingRunning) {
  bool stopped = false;
  Make(Backend(), {},
       {.now = []() -> std::int64_t { throw std::bad_alloc(); },
        .after_threads_start = [this, &stopped] { stopped = calls_->Came(L"stop capture"); }});
  static_cast<void>(Start());
  ASSERT_TRUE(Done(started_));
  ASSERT_TRUE(stopped) << "the merge did not fail";
  ASSERT_FALSE(started_->result.has_value());
  EXPECT_EQ(service_->Current().status, CaptureStatus::kStopped);
  EXPECT_EQ(started_->result.error().code(), kErrorOutOfMemory);
  EXPECT_TRUE(started_->result.error().operation().starts_with(L"the merge failed"));
  EXPECT_TRUE(service_->Current().reason.contains(L"the merge failed"));
  updates_.clear();
  ASSERT_TRUE(TwoMorePeriods());
  EXPECT_TRUE(updates_.empty());
}

TEST_F(CaptureStartTest, AnUnelevatedStartHasItsOwnCodeAndASecondStartRuns) {
  std::unique_ptr<FakeBackend> backend = Backend();
  FakeBackend* fake = backend.get();
  fake->elevated = false;
  Make(std::move(backend));
  static_cast<void>(Start());
  ASSERT_TRUE(Done(started_));
  ASSERT_FALSE(started_->result.has_value());
  EXPECT_EQ(started_->result.error().code(), kErrorElevationRequired);
  updates_.clear();
  ASSERT_TRUE(TwoMorePeriods());
  EXPECT_TRUE(updates_.empty()) << "a failed start's updates end";
  fake->elevated = true;
  static_cast<void>(Start());
  ASSERT_TRUE(Done(started_));
  EXPECT_TRUE(started_->result.has_value());
  EXPECT_TRUE(Until([this] { return !updates_.empty(); }));
  EXPECT_EQ(updates_.back().first, 2U);
  Stop();
  EXPECT_TRUE(Done(stopped_));
}

TEST_F(CaptureStartTest, ACancelDuringTheSnapshotCompletesOnce) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->wait_for_stop = true;
  const auto reading = backend->reading;
  Make(std::move(backend));
  Ticket ticket = Start();
  ASSERT_TRUE(Until([&reading] { return reading->load(); }));
  ticket.Cancel();
  ASSERT_TRUE(Done(started_));
  ASSERT_FALSE(started_->result.has_value());
  EXPECT_EQ(started_->result.error().code(), kErrorCancelled);
  EXPECT_EQ(service_->Current().status, CaptureStatus::kStopped);
  EXPECT_EQ(started_->calls, 1);
}

TEST_F(CaptureStartTest, TheCostlyOptionSaysWhyItIsOff) {
  std::unique_ptr<FakeBackend> backend = Backend();
  backend->faults.filter = Error::Win32(capture::test::kErrorBadLength, L"TraceSetInformation");
  Make(std::move(backend));
  static_cast<void>(Start({.costly = true}));
  ASSERT_TRUE(Done(started_));
  ASSERT_TRUE(started_->result.has_value());
  EXPECT_EQ(started_->result->costly, CostlyRows::kUnavailable);
  EXPECT_NE(started_->result->costly_reason, L"");
  Stop();
  ASSERT_TRUE(Done(stopped_));
  static_cast<void>(Start());
  ASSERT_TRUE(Done(started_));
  ASSERT_TRUE(started_->result.has_value());
  EXPECT_EQ(started_->result->costly, CostlyRows::kOff);
  Stop();
  EXPECT_TRUE(Done(stopped_));
}

TEST_F(CaptureStartTest, ACaptureWithoutStacksEnablesNone) {
  Make(Backend());
  static_cast<void>(Start({.stacks = false}));
  ASSERT_TRUE(Done(started_));
  EXPECT_EQ(capture::test::CountOf(calls_->Taken(), L"start capture without stacks"), 1U);
  Stop();
  EXPECT_TRUE(Done(stopped_));
}

}  // namespace
}  // namespace qi::services
