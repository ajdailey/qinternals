// CheckModules over fake files: one check per file, the rows without one, the filter, and a search
// canceled or shut down while a check is held.

#include "module_checks.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <semaphore>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <vector>

#include "enricher_fakes.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/signatures.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"
#include "qi/snapshot/module_snapshot.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {
namespace {

using enrich::Verdict;
using enrich::test::FakeFiles;
using enrich::test::WaitUntil;

// NT paths.
constexpr const wchar_t* kSigned = LR"(\Device\MockVolume\signed.dll)";
constexpr const wchar_t* kUnsigned = LR"(\Device\MockVolume\unsigned.dll)";
constexpr const wchar_t* kHeld = LR"(\Device\MockVolume\held.dll)";

[[nodiscard]] FoundModule ModuleAt(const std::wstring& nt_path) {
  FoundModule module;
  module.row.nt_path = nt_path;
  return module;
}
// The path CreateFileW takes for it.
[[nodiscard]] std::wstring Opened(const std::wstring& nt_path) {
  return LR"(\\?\GLOBALROOT)" + nt_path;
}

// The verdict of a row; nullopt for one without facts.
[[nodiscard]] std::optional<Verdict> VerdictOf(const FoundModule& row) {
  return row.facts ? std::optional(enrich::test::SignatureIn(*row.facts).verdict) : std::nullopt;
}

class ModuleChecksTest : public ::testing::Test {
 protected:
  void SetUp() override {
    files_->Set(Opened(kSigned), {.id = 1});
    native::SignatureFacts none;
    none.code = native::kTrustNoSignature;
    files_->Set(Opened(kUnsigned), {.id = 2, .online = none, .cache_only = none});
    files_->Set(Opened(kHeld), {.id = 3, .held = held_});
  }
  void TearDown() override { workers_.Shutdown(workers::Trigger::kRunEnd); }

  [[nodiscard]] FakeFiles& files() { return *files_; }
  [[nodiscard]] enrich::Enricher& enricher() { return enricher_; }
  [[nodiscard]] workers::Workers& workers() { return workers_; }
  [[nodiscard]] test_support::RecordingLogSink& log() { return log_; }
  [[nodiscard]] const enrich::test::FakeCounts& counts() const { return files_->counts(); }
  void Release() { held_->release(); }

 private:
  test_support::RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  std::shared_ptr<std::binary_semaphore> held_ = std::make_shared<std::binary_semaphore>(0);
  std::shared_ptr<FakeFiles> files_ = std::make_shared<FakeFiles>();
  enrich::Enricher enricher_{workers_, files_};
};

TEST_F(ModuleChecksTest, OneCheckPerFileAndNoneForARowWithoutOne) {
  std::vector<FoundModule> rows{ModuleAt(kSigned), ModuleAt(kUnsigned), ModuleAt({}),
                                ModuleAt(kSigned), ModuleAt(LR"(\Device\MockVolume\missing)")};
  const Result<void> checked = CheckModules(enricher(), {}, rows, std::stop_token());
  ASSERT_TRUE(checked) << checked.error().ToString();
  ASSERT_EQ(rows.size(), 5U);
  EXPECT_EQ(VerdictOf(rows.at(0)), Verdict::kVerified);
  EXPECT_EQ(VerdictOf(rows.at(1)), Verdict::kUnsigned);
  EXPECT_EQ(VerdictOf(rows.at(2)), std::nullopt);
  EXPECT_EQ(rows.at(3).facts, rows.at(0).facts) << "one path";
  EXPECT_EQ(VerdictOf(rows.at(4)), Verdict::kUnreadable);
  EXPECT_EQ(counts().opened, 2);
}

// Two spellings of one path: one file checked once, or two files in a folder that tells names apart
// by case.
TEST_F(ModuleChecksTest, NamesThatDifferInCaseCanBeTwoFiles) {
  constexpr const wchar_t* kSameFile = LR"(\Device\MOCKVOLUME\signed.dll)";
  constexpr const wchar_t* kOtherFile = LR"(\Device\MockVolume\Signed.dll)";
  files().Set(Opened(kSameFile), {.id = 1});
  native::SignatureFacts none;
  none.code = native::kTrustNoSignature;
  files().Set(Opened(kOtherFile), {.id = 4, .online = none, .cache_only = none});
  std::vector<FoundModule> rows{ModuleAt(kSigned), ModuleAt(kSameFile), ModuleAt(kOtherFile)};
  ASSERT_TRUE(CheckModules(enricher(), {}, rows, std::stop_token()));
  EXPECT_EQ(VerdictOf(rows.at(0)), Verdict::kVerified);
  EXPECT_EQ(VerdictOf(rows.at(1)), Verdict::kVerified);
  EXPECT_EQ(VerdictOf(rows.at(2)), Verdict::kUnsigned);
  EXPECT_EQ(counts().checked, 2);
}

TEST_F(ModuleChecksTest, UnverifiedOnlyLeavesOutThePlainVerifiedRows) {
  std::vector<FoundModule> rows{ModuleAt(kSigned), ModuleAt(kUnsigned), ModuleAt({})};
  ASSERT_TRUE(CheckModules(enricher(), {.unverified_only = true}, rows, std::stop_token()));
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.front().row.nt_path, kUnsigned);
  EXPECT_EQ(rows.back().facts, nullptr);
}

// The loader path is the process's own claim: a file it mapped under a name no drive path can give
// must not get the verdict of the system file it states.
TEST(CheckedPathTest, TheNtPathDecidesAndTheLoadersPathOnlyWithoutOne) {
  snapshot::ModuleRow row;
  row.nt_path = LR"(\Device\MockVolume\x\evil.dll.)";
  row.loader_path = LR"(C:\Windows\System32\ntdll.dll)";
  EXPECT_EQ(CheckedPath(row), LR"(\\?\GLOBALROOT\Device\MockVolume\x\evil.dll.)");
  row.nt_path.clear();
  EXPECT_EQ(CheckedPath(row), LR"(\\?\C:\Windows\System32\ntdll.dll)");
  row.loader_path = LR"(\\mockserver\share\a.dll)";
  EXPECT_EQ(CheckedPath(row), row.loader_path);
  row.loader_path.clear();
  EXPECT_EQ(CheckedPath(row), L"");
}

// Ctrl+C in `qi modules -s` while a server does not answer: the search ends with its token, the
// shutdown inside the join bound, and only the held check is left.
TEST_F(ModuleChecksTest, AShutdownDoesNotWaitForAHeldCheck) {
  std::atomic<bool> ended{false};
  Result<void> checked;
  static_cast<void>(workers().Submit(
      workers::Pool::kIo, L"mock search", [this, &ended, &checked](const std::stop_token& stop) {
        std::vector<FoundModule> rows{ModuleAt(kHeld), ModuleAt(kSigned)};
        checked = CheckModules(enricher(), {}, rows, stop);
        ended = true;
      }));
  ASSERT_TRUE(WaitUntil([this] { return counts().entered >= 2; }));
  EXPECT_FALSE(ended);
  const auto started = std::chrono::steady_clock::now();
  workers().Shutdown(workers::Trigger::kCtrlC);
  EXPECT_LT(std::chrono::steady_clock::now() - started, workers::kDefaultJoinBound);
  EXPECT_TRUE(ended);
  ASSERT_FALSE(checked);
  EXPECT_EQ(checked.error().code(), kErrorCancelled);
  EXPECT_EQ(log().Count(L"WARN"), 0U);
  EXPECT_EQ(log().Count(L"INFO shutdown: qi-verify-"), 1U);
  Release();
  EXPECT_TRUE(test_support::QiThreadsAfter(enrich::test::kBound).empty());
}

// The shutdown stops the search and then drops its requests: their end is no result.
TEST_F(ModuleChecksTest, RequestsTheShutdownDroppedAreACancel) {
  workers().Shutdown(workers::Trigger::kCtrlC);
  std::stop_source stop;
  stop.request_stop();
  std::vector<FoundModule> rows{ModuleAt(kSigned)};
  const Result<void> checked = CheckModules(enricher(), {}, rows, stop.get_token());
  ASSERT_FALSE(checked);
  EXPECT_EQ(checked.error().code(), kErrorCancelled);
  EXPECT_EQ(counts().opened, 0);
}

// The shutdown refuses new tasks before it requests the stop. A check that ends in between is
// answered by nobody: the search is canceled, and returns no row without its facts.
TEST_F(ModuleChecksTest, ACheckThatEndsAsTheShutdownBeginsIsACancel) {
  std::atomic<bool> ended{false};
  bool ended_before_the_stop = false;
  Result<void> checked;
  workers().AddShutdownStep(workers::Phase::kStopNew, L"mock end of the check", [&] {
    Release();
    ended_before_the_stop = WaitUntil([&ended] { return ended.load(); });
  });
  static_cast<void>(workers().Submit(workers::Pool::kIo, L"mock search",
                                     [this, &ended, &checked](const std::stop_token& stop) {
                                       std::vector<FoundModule> rows{ModuleAt(kHeld)};
                                       checked = CheckModules(enricher(), {}, rows, stop);
                                       ended = true;
                                     }));
  ASSERT_TRUE(WaitUntil([this] { return counts().entered == 1; }));
  workers().Shutdown(workers::Trigger::kCtrlC);
  EXPECT_TRUE(ended_before_the_stop);
  ASSERT_FALSE(checked);
  EXPECT_EQ(checked.error().code(), kErrorCancelled);
}

// No I/O thread can start to answer: the search fails with the reason, at once and not as canceled.
TEST(ModuleChecksThreadTest, AMissingThreadIsAnErrorWithItsCause) {
  test_support::RecordingLogSink log;
  std::atomic<int> starts{0};
  workers::Workers workers({.before_thread_start =
                                [&starts] {
                                  if (++starts > 1) {
                                    throw std::runtime_error("mock start");
                                  }
                                }},
                           log);
  const auto files = std::make_shared<FakeFiles>();
  files->Set(Opened(kSigned), {.id = 1});
  enrich::Enricher enricher(workers, files);
  std::vector<FoundModule> rows{ModuleAt(kSigned)};
  const Result<void> checked = CheckModules(enricher, {}, rows, std::stop_token());
  ASSERT_FALSE(checked);
  EXPECT_NE(checked.error().code(), kErrorCancelled);
  EXPECT_TRUE(checked.error().ToString().contains(L"mock start")) << checked.error().ToString();
  workers.Shutdown(workers::Trigger::kRunEnd);
}

}  // namespace
}  // namespace qi::services::detail
