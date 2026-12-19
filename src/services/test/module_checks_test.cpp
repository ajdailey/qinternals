// CheckModules over fake files: one check per file, the rows without one, the filter, and a search
// canceled or shut down while a check is held.

#include "module_checks.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <vector>

#include "enricher_fakes.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/signatures.h"
#include "qi/services/checked_file.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"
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

// A file is checked through the mapping of its first row; when that process has exited or unmapped
// it, through the next row's, and without any, by its NT path alone.
TEST_F(ModuleChecksTest, AFileIsCheckedThroughTheNextRowWhenTheFirstIsGone) {
  constexpr std::uint64_t kBase = 0x10000;
  const auto row_of = [](const wchar_t* nt_path, std::uint32_t pid) {
    FoundModule module = ModuleAt(nt_path);
    module.row.process = {.pid = pid, .create_time = pid};
    module.row.base = kBase;
    return module;
  };
  constexpr std::uint32_t kGone = 100;
  constexpr std::uint32_t kMapping = 200;
  files().SetMapped({.pid = kMapping, .create_time = kMapping}, kBase, {Opened(kSigned)});
  std::vector<FoundModule> rows{row_of(kSigned, kGone), row_of(kSigned, kMapping),
                                row_of(kUnsigned, kGone)};
  ASSERT_TRUE(CheckModules(enricher(), {}, rows, {}, std::stop_token()));
  EXPECT_EQ(VerdictOf(rows.at(0)), Verdict::kVerified) << "through the second row";
  EXPECT_EQ(VerdictOf(rows.at(1)), Verdict::kVerified);
  EXPECT_EQ(VerdictOf(rows.at(2)), Verdict::kUnsigned) << "by its NT path alone";

  // Any number of gone rows ahead of one that maps another file now: never the NT path alone.
  constexpr std::uint32_t kLive = 300;
  files().SetMapped({.pid = kLive, .create_time = kLive}, kBase, {Opened(kUnsigned)});
  std::vector<FoundModule> late;
  for (std::uint32_t pid = kGone; pid < kGone + 4; ++pid) {
    late.push_back(row_of(kSigned, pid));
  }
  late.push_back(row_of(kSigned, kLive));
  ASSERT_TRUE(CheckModules(enricher(), {}, late, {}, std::stop_token()));
  EXPECT_EQ(VerdictOf(late.back()), Verdict::kChanged) << "another file mapped at its base";
}

// Main image rows, as qi modules -s gives them, are checked each by itself: the image in memory is
// compared for its own process.
TEST_F(ModuleChecksTest, EachMainImageIsComparedForItsProcess) {
  constexpr std::uint64_t kBase = 0x10000;
  constexpr std::uint32_t kClean = 100;
  constexpr std::uint32_t kPatched = 200;
  std::vector<FoundModule> rows;
  for (const std::uint32_t pid : {kClean, kPatched}) {
    FoundModule module = ModuleAt(kSigned);
    module.row.process = {.pid = pid, .create_time = pid};
    module.row.base = kBase;
    module.row.main_image = true;
    files().SetMapped(module.row.process, kBase, {Opened(kSigned)});
    rows.push_back(module);
  }
  files().SetImagePatched({.pid = kPatched, .create_time = kPatched});
  ASSERT_TRUE(CheckModules(enricher(), {}, rows, {}, std::stop_token()));
  EXPECT_EQ(VerdictOf(rows.at(0)), Verdict::kVerified);
  EXPECT_EQ(VerdictOf(rows.at(1)), Verdict::kImageDiffers);
}

// A row takes the answer of its file's check only while its own base maps that file, or its
// process is gone.
TEST_F(ModuleChecksTest, ARowTakesTheFilesAnswerOnlyWhileItMapsTheFile) {
  constexpr std::uint64_t kBase = 0x10000;
  constexpr std::uint32_t kChecked = 100;
  constexpr std::uint32_t kSwapped = 200;
  constexpr std::uint32_t kGone = 300;
  const auto row_of = [](std::uint32_t pid) {
    FoundModule module = ModuleAt(kSigned);
    module.row.process = {.pid = pid, .create_time = pid};
    module.row.base = kBase;
    return module;
  };
  files().SetMapped({.pid = kChecked, .create_time = kChecked}, kBase, {Opened(kSigned)});
  std::vector<FoundModule> rows{row_of(kChecked), row_of(kSwapped), row_of(kGone)};
  int read_unlocked = 0;
  ASSERT_TRUE(CheckModules(enricher(), {}, rows, {}, std::stop_token(),
                           [this, &read_unlocked](const ProcessKey& process,
                                                  std::uint64_t /*base*/) -> Result<std::wstring> {
                             read_unlocked += counts().holding == 0 ? 1 : 0;
                             if (process.pid == kSwapped) {
                               return std::wstring(kUnsigned);
                             }
                             if (process.pid == kGone) {
                               return std::unexpected(Error::Win32(87, L"mock gone"));
                             }
                             return std::wstring(kSigned);
                           }));
  EXPECT_EQ(VerdictOf(rows.at(0)), Verdict::kVerified);
  EXPECT_EQ(VerdictOf(rows.at(1)), Verdict::kChanged) << "its base maps another file now";
  EXPECT_EQ(VerdictOf(rows.at(2)), Verdict::kVerified) << "gone: the file's answer";
  EXPECT_EQ(read_unlocked, 0) << "each mapped name is read with the file locked";
}

// Another file at the path once the check is done: the other rows cannot be bound to the answer.
TEST_F(ModuleChecksTest, ARowTakesNoAnswerWhenItsPathHoldsAnotherFile) {
  constexpr std::uint64_t kBase = 0x10000;
  constexpr std::uint32_t kChecked = 100;
  constexpr std::uint32_t kOther = 200;
  constexpr int kReplacedId = 99;
  const auto row_of = [](std::uint32_t pid) {
    FoundModule module = ModuleAt(kSigned);
    module.row.process = {.pid = pid, .create_time = pid};
    module.row.base = kBase;
    return module;
  };
  files().SetMapped({.pid = kChecked, .create_time = kChecked}, kBase, {Opened(kSigned)});
  files().Set(Opened(kSigned),
              {.id = 1, .on_lock = [this] { files().Set(Opened(kSigned), {.id = kReplacedId}); }});
  std::vector<FoundModule> rows{row_of(kChecked), row_of(kOther)};
  ASSERT_TRUE(CheckModules(enricher(), {}, rows, {}, std::stop_token(),
                           [](const ProcessKey& /*process*/, std::uint64_t /*base*/)
                               -> Result<std::wstring> { return std::wstring(kSigned); }));
  EXPECT_EQ(VerdictOf(rows.at(0)), Verdict::kVerified);
  EXPECT_EQ(VerdictOf(rows.at(1)), Verdict::kChanged) << "the locked file is another one";
  // A mapped data file takes no lock, so a lock that would fail changes nothing.
  constexpr int kAlwaysLocked = 1000;
  files().Set(Opened(kSigned), {.id = 1, .locked_out = kAlwaysLocked});
  files().SetMapped({.pid = kChecked, .create_time = kChecked}, kBase, {Opened(kSigned)});
  std::vector<FoundModule> views{row_of(kChecked), row_of(kOther)};
  for (FoundModule& view : views) {
    view.row.kind = snapshot::ModuleKind::kMapped;
  }
  ASSERT_TRUE(CheckModules(enricher(), {}, views, {}, std::stop_token(),
                           [](const ProcessKey& /*process*/, std::uint64_t /*base*/)
                               -> Result<std::wstring> { return std::wstring(kSigned); }));
  EXPECT_EQ(VerdictOf(views.at(1)), VerdictOf(views.at(0))) << "a data file's answer";
  EXPECT_NE(VerdictOf(views.at(1)), Verdict::kChanged);
}

// On FAT and exFAT a file moved into the checked file's directory entry takes its identity: every
// other row is checked by itself, through what its base maps now, and no answer is kept.
TEST_F(ModuleChecksTest, OnFatEveryOtherRowIsCheckedByItself) {
  constexpr std::uint64_t kBase = 0x10000;
  constexpr std::uint32_t kChecked = 100;
  constexpr std::uint32_t kOther = 200;
  constexpr std::uint32_t kGone = 300;
  const auto row_of = [](std::uint32_t pid) {
    FoundModule module = ModuleAt(kSigned);
    module.row.process = {.pid = pid, .create_time = pid};
    module.row.base = kBase;
    return module;
  };
  native::SignatureFacts none;
  none.code = native::kTrustNoSignature;
  files().Set(Opened(kSigned), {.id = 1, .entry_place_ids = true});
  files().ReplaceAfterOpen(Opened(kSigned),
                           {.id = 1, .online = none, .cache_only = none, .entry_place_ids = true});
  for (const std::uint32_t pid : {kChecked, kOther}) {
    files().SetMapped({.pid = pid, .create_time = pid}, kBase, {Opened(kSigned)});
  }
  std::vector<FoundModule> rows{row_of(kChecked), row_of(kOther), row_of(kGone)};
  ASSERT_TRUE(CheckModules(enricher(), {}, rows, {}, std::stop_token(),
                           [](const ProcessKey& /*process*/, std::uint64_t /*base*/)
                               -> Result<std::wstring> { return std::wstring(kSigned); }));
  EXPECT_EQ(VerdictOf(rows.at(0)), Verdict::kVerified);
  EXPECT_EQ(VerdictOf(rows.at(1)), Verdict::kUnsigned) << "the file at the path now, same ID";
  EXPECT_EQ(VerdictOf(rows.at(2)), Verdict::kVerified) << "gone: the file's answer";
}

// A process that renamed its file during the walk has no main image row: the rows its file's
// names gave are checked as modules, and say the image was not compared.
TEST_F(ModuleChecksTest, AnUnidentifiedMainImageSaysSo) {
  std::vector<FoundModule> rows{ModuleAt(kSigned), ModuleAt(kUnsigned)};
  rows.at(0).row.main_image_unidentified = true;
  ASSERT_TRUE(CheckModules(enricher(), {}, rows, {}, std::stop_token()));
  EXPECT_EQ(VerdictOf(rows.at(0)), Verdict::kVerified);
  EXPECT_EQ(enrich::test::SignatureIn(*rows.at(0).facts).image, L"main image not identified");
  EXPECT_TRUE(enrich::test::SignatureIn(*rows.at(1).facts).image.empty());
}

// A sharing violation at the lock, which a scanner can cause, is tried once more.
TEST_F(ModuleChecksTest, TheLockIsTriedOnceMore) {
  constexpr std::uint64_t kBase = 0x10000;
  std::vector<FoundModule> rows;
  for (const std::uint32_t pid : {100U, 200U}) {
    FoundModule module = ModuleAt(kSigned);
    module.row.process = {.pid = pid, .create_time = pid};
    module.row.base = kBase;
    files().SetMapped(module.row.process, kBase, {Opened(kSigned)});
    rows.push_back(module);
  }
  // The check's own lock passes; the binding's first one meets a sharing violation.
  files().Set(Opened(kSigned), {.id = 1, .on_lock = [this] {
                                  files().Set(Opened(kSigned), {.id = 1, .locked_out = 1});
                                }});
  ASSERT_TRUE(CheckModules(enricher(), {}, rows, {}, std::stop_token(),
                           [](const ProcessKey& /*process*/, std::uint64_t /*base*/)
                               -> Result<std::wstring> { return std::wstring(kSigned); }));
  EXPECT_EQ(VerdictOf(rows.at(1)), Verdict::kVerified);
}

TEST_F(ModuleChecksTest, OneCheckPerFileAndNoneForARowWithoutOne) {
  std::vector<FoundModule> rows{ModuleAt(kSigned), ModuleAt(kUnsigned), ModuleAt({}),
                                ModuleAt(kSigned), ModuleAt(LR"(\Device\MockVolume\missing)")};
  const Result<void> checked = CheckModules(enricher(), {}, rows, {}, std::stop_token());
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
  ASSERT_TRUE(CheckModules(enricher(), {}, rows, {}, std::stop_token()));
  EXPECT_EQ(VerdictOf(rows.at(0)), Verdict::kVerified);
  EXPECT_EQ(VerdictOf(rows.at(1)), Verdict::kVerified);
  EXPECT_EQ(VerdictOf(rows.at(2)), Verdict::kUnsigned);
  EXPECT_EQ(counts().checked, 2);
}

TEST_F(ModuleChecksTest, UnverifiedOnlyLeavesOutThePlainVerifiedRows) {
  std::vector<FoundModule> rows{ModuleAt(kSigned), ModuleAt(kUnsigned), ModuleAt({})};
  ASSERT_TRUE(CheckModules(enricher(), {.unverified_only = true}, rows, {}, std::stop_token()));
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.front().row.nt_path, kUnsigned);
  EXPECT_EQ(rows.back().facts, nullptr);
}

// The loader path is the process's own claim: a file it mapped under a name no drive path can give
// must not get the verdict of the system file it states.
TEST(CheckedPathTest, TheNtPathDecidesAndTheLoadersPathOnlyWithoutOne) {
  FoundModule module = ModuleAt(LR"(\Device\MockVolume\x\evil.dll.)");
  module.row.loader_path = LR"(C:\Windows\System32\ntdll.dll)";
  EXPECT_EQ(CheckedPath(FileOf(module)), LR"(\\?\GLOBALROOT\Device\MockVolume\x\evil.dll.)");
  module.row.nt_path.clear();
  EXPECT_EQ(CheckedPath(FileOf(module)), LR"(\\?\C:\Windows\System32\ntdll.dll)");
  module.row.loader_path = LR"(\\mockserver\share\a.dll)";
  EXPECT_EQ(CheckedPath(FileOf(module)), module.row.loader_path);
  EXPECT_TRUE(TargetOf(FileOf(module)).stated) << "the process writes it";
  for (const wchar_t* name : {L"CON.dll", L"COM1.dll", L"a.dll."}) {
    module.row.loader_path = std::wstring(LR"(C:\mock\)") + name;
    EXPECT_EQ(CheckedPath(FileOf(module)), LR"(\\?\)" + module.row.loader_path)
        << "read as named, not as a device";
  }
  module.row.loader_path = LR"(\\mockserver\share\a.dll)";
  module.row.nt_path = LR"(\??\C:\mock\a.sys)";
  EXPECT_EQ(CheckedPath(FileOf(module)), LR"(\\?\GLOBALROOT\GLOBAL??\C:\mock\a.sys)")
      << "a driver's path, by the computer's drive letters";
  module.row.nt_path.clear();
  module.row.loader_path.clear();
  EXPECT_TRUE(FileOf(module).empty());
  EXPECT_EQ(CheckedPath(FileOf(module)), L"");
  constexpr ProcessKey kProcess{.pid = 100, .create_time = 1};
  FoundModule mapped = ModuleAt(LR"(\Device\MockVolume\a.dll)");
  mapped.row.process = kProcess;
  constexpr std::uint64_t kBase = 0x10000;
  mapped.row.base = kBase;
  const enrich::FileTarget at_base = TargetOf(FileOf(mapped));
  EXPECT_EQ(at_base.process, kProcess) << "the mapping is read again at the check";
  EXPECT_EQ(at_base.base, mapped.row.base);
  mapped.row.process = {.pid = 4, .create_time = 1};
  EXPECT_FALSE(TargetOf(FileOf(mapped)).process) << "a driver of System";
  const enrich::FileTarget image = TargetOf({.path = LR"(C:\mock\a.exe)", .process = kProcess});
  EXPECT_EQ(image.process, kProcess);
  EXPECT_FALSE(image.stated);
}

TEST(CheckedPathTest, AProcessThatWasNotReadHasNoFile) {
  FoundModule module = ModuleAt(kSigned);
  module.failure = L"mock open";
  EXPECT_TRUE(FileOf(module).empty());
}

// The count at once, then a changed one: not one call per file, and none under the lock.
TEST_F(ModuleChecksTest, TheProgressCountsTheFilesChecked) {
  std::mutex mutex;
  std::vector<ModuleCheckProgress> counts_seen;
  const auto seen = [&mutex, &counts_seen] {
    const std::scoped_lock lock(mutex);
    return counts_seen;
  };
  std::atomic<bool> ended{false};
  static_cast<void>(
      workers().Submit(workers::Pool::kIo, L"mock search", [&](const std::stop_token& stop) {
        std::vector<FoundModule> rows{ModuleAt(kHeld), ModuleAt(kSigned), ModuleAt(kUnsigned)};
        EXPECT_TRUE(CheckModules(
            enricher(), {}, rows,
            [&mutex, &counts_seen](const ModuleCheckProgress& count) {
              const std::scoped_lock lock(mutex);
              counts_seen.push_back(count);
            },
            stop));
        ended = true;
      }));
  ASSERT_TRUE(WaitUntil([&seen] {
    const std::vector<ModuleCheckProgress> now = seen();
    return !now.empty() && now.back() == ModuleCheckProgress{.checked = 2, .files = 3};
  })) << "the held file is left";
  Release();
  ASSERT_TRUE(WaitUntil([&ended] { return ended.load(); }));
  EXPECT_LE(seen().size(), 3U);
}

// A search that started by itself opens no file on a share. A loader path there is not opened
// even when asked: the process writes it.
TEST_F(ModuleChecksTest, ASearchNobodyAskedForLeavesSharesAlone) {
  constexpr const wchar_t* kShared = LR"(\Device\Mup\mockserver\share\a.dll)";
  files().Set(Opened(kShared), {.id = 2});
  FoundModule stated;
  stated.row.loader_path = LR"(\\mockserver\share\a.dll)";
  std::vector<FoundModule> rows{ModuleAt(kShared), stated};
  ASSERT_TRUE(CheckModules(enricher(), {.asked = false}, rows, {}, std::stop_token()));
  EXPECT_EQ(VerdictOf(rows.front()), Verdict::kNotChecked);
  ASSERT_TRUE(CheckModules(enricher(), {}, rows, {}, std::stop_token()));
  EXPECT_EQ(VerdictOf(rows.front()), Verdict::kVerified);
  EXPECT_EQ(VerdictOf(rows.back()), Verdict::kNotChecked);
  EXPECT_EQ(files().counts().opened, 1);
}

// Ctrl+C in `qi modules -s` while a server does not answer: the search ends with its token, the
// shutdown inside the join bound, and only the held check is left.
TEST_F(ModuleChecksTest, AShutdownDoesNotWaitForAHeldCheck) {
  std::atomic<bool> ended{false};
  Result<void> checked;
  static_cast<void>(workers().Submit(
      workers::Pool::kIo, L"mock search", [this, &ended, &checked](const std::stop_token& stop) {
        std::vector<FoundModule> rows{ModuleAt(kHeld), ModuleAt(kSigned)};
        checked = CheckModules(enricher(), {}, rows, {}, stop);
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
  const Result<void> checked = CheckModules(enricher(), {}, rows, {}, stop.get_token());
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
                                       checked = CheckModules(enricher(), {}, rows, {}, stop);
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
  const Result<void> checked = CheckModules(enricher, {}, rows, {}, std::stop_token());
  ASSERT_FALSE(checked);
  EXPECT_NE(checked.error().code(), kErrorCancelled);
  EXPECT_TRUE(checked.error().ToString().contains(L"mock start")) << checked.error().ToString();
  workers.Shutdown(workers::Trigger::kRunEnd);
}

}  // namespace
}  // namespace qi::services::detail
