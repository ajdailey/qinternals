// The FileFactsService on Workers over fake files: a feed's answers in few deliveries, dropped
// requests, what lasts, files on a share, the end of a feed, and the check the user asks for.

#include "qi/services/file_facts_service.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <semaphore>
#include <string>
#include <thread>
#include <vector>

#include "enricher_fakes.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/values.h"
#include "qi/services/busy.h"
#include "qi/services/checked_file.h"
#include "qi/services/operation.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using enrich::Verdict;
using enrich::test::FakeFiles;

constexpr std::chrono::milliseconds kBound{30000};
constexpr std::chrono::milliseconds kPoll{10};
constexpr const wchar_t* kPath = LR"(C:\mock\a.exe)";
constexpr FileWants kVersion{.version = true};
constexpr FileWants kSignature{.signature = true};

// The path the check opens.
[[nodiscard]] std::wstring Opened(const std::wstring& path) { return LR"(\\?\)" + path; }

class FileFactsServiceTest : public ::testing::Test {
 protected:
  void TearDown() override {
    feed_.reset();
    workers_.Shutdown(workers::Trigger::kRunEnd);
  }

  [[nodiscard]] FakeFiles& files() { return *files_; }
  [[nodiscard]] workers::Workers& workers() { return workers_; }
  [[nodiscard]] FileFactsFeed& feed() {
    if (!feed_) {
      feed_ = service_->OpenFeed([this](const std::vector<FileAnswer>& answers) {
        ++deliveries_;
        for (const FileAnswer& answer : answers) {
          answers_.insert_or_assign(answer.request, answer);
        }
      });
    }
    return *feed_;
  }
  void EndFeed() { feed_.reset(); }
  [[nodiscard]] int deliveries() const noexcept { return deliveries_; }
  [[nodiscard]] const std::map<std::uint64_t, FileAnswer>& answers() const noexcept {
    return answers_;
  }
  // The answer to `id`, waited for.
  [[nodiscard]] FileAnswer Wait(std::uint64_t id) {
    EXPECT_TRUE(DrainUntil([this, id] { return answers_.contains(id); }));
    const auto found = answers_.find(id);
    return found == answers_.end()
               ? FileAnswer{.facts = std::make_shared<const enrich::FileFacts>()}
               : found->second;
  }
  bool DrainUntil(const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (!done() && std::chrono::steady_clock::now() < deadline) {
      if (dispatcher_.WaitForPost(kPoll)) {
        static_cast<void>(dispatcher_.Drain());
      }
    }
    return done();
  }
  // What a Verify ended with, once it did.
  struct Verified {
    bool ended = false;
    Result<FileFactsPointer> facts = std::unexpected(Error::Win32(0, L"not ended"));
  };
  // Starts a Verify of `path` whose end goes to `verified`.
  [[nodiscard]] Ticket Verify(const std::wstring& path, native::RevocationMode mode,
                              const std::shared_ptr<Verified>& verified) {
    return Verify(CheckedFile{.path = path}, mode, verified);
  }
  [[nodiscard]] Ticket Verify(const CheckedFile& file, native::RevocationMode mode,
                              const std::shared_ptr<Verified>& verified) {
    return service_->Verify(file, mode, 1, Enter(),
                            [verified](std::uint64_t, Result<FileFactsPointer> facts) {
                              verified->ended = true;
                              verified->facts = std::move(facts);
                            });
  }
  [[nodiscard]] BusyGuard Enter() { return ActivityCounts::Enter(counts_, 0, Busy::kBusy); }
  [[nodiscard]] std::size_t busy() const { return counts_->busy(); }

 private:
  test_support::RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  test_support::ManualDispatcher dispatcher_;
  std::shared_ptr<FakeFiles> files_ = std::make_shared<FakeFiles>();
  enrich::Enricher enricher_{workers_, files_};
  std::unique_ptr<FileFactsService> service_ =
      MakeFileFactsService(enricher_, workers_, dispatcher_);
  std::unique_ptr<FileFactsFeed> feed_;
  std::map<std::uint64_t, FileAnswer> answers_;
  int deliveries_ = 0;
  std::shared_ptr<ActivityCounts> counts_ = std::make_shared<ActivityCounts>(1);
};

// One list's rows give far fewer deliveries than files.
TEST_F(FileFactsServiceTest, AFeedsAnswersArriveTogether) {
  constexpr std::uint64_t kRows = 200;
  const auto started = std::chrono::steady_clock::now();
  for (std::uint64_t id = 1; id <= kRows; ++id) {
    const std::wstring path = std::format(LR"(C:\mock\{}.exe)", id);
    files().Set(Opened(path), {.id = id});
    feed().Request(id, {.path = path}, kVersion);
  }
  ASSERT_TRUE(DrainUntil([this] { return answers().size() == kRows; }));
  const auto took = std::chrono::steady_clock::now() - started;
  EXPECT_LE(deliveries(), (took / kFactsInterval) + 2);
  const FileAnswer first = Wait(1);
  EXPECT_TRUE(first.lasting);
  EXPECT_EQ(enrich::test::VersionIn(*first.facts).company, L"Mock Company");
  EXPECT_FALSE(first.facts->signature) << "not asked for";
  // Idle, then asked again: the timer starts once more.
  std::this_thread::sleep_for(3 * kFactsInterval);
  feed().Request(kRows + 1, {.path = LR"(C:\mock\1.exe)"}, kVersion);
  EXPECT_TRUE(Wait(kRows + 1).facts->version);
}

// What another check can change does not last: a failure, and a verdict a server can change.
TEST_F(FileFactsServiceTest, AnAnswerSaysWhetherItLasts) {
  files().Set(Opened(kPath), {.id = 1, .online = enrich::test::OfflineFacts()});
  feed().Request(1, {.path = kPath}, kSignature);
  EXPECT_TRUE(Wait(1).lasting);
  FileWants online = kSignature;
  online.mode = native::RevocationMode::kOnline;
  feed().Request(2, {.path = kPath}, online);
  EXPECT_FALSE(Wait(2).lasting) << "no answer from the servers";
  EXPECT_EQ(enrich::test::SignatureIn(*Wait(2).facts).verdict, Verdict::kRevocationUnknown);
  feed().Request(3, {.path = LR"(C:\mock\missing.exe)"}, kVersion);
  EXPECT_FALSE(Wait(3).lasting);
  EXPECT_EQ(enrich::test::VersionIn(*Wait(3).facts), enrich::VersionFacts{});
}

// A mapped file on a share: Windows names it. A path a process states is never opened there.
TEST_F(FileFactsServiceTest, AFileOnAShareIsNotOpenedByItselfAndIsWhenAskedFor) {
  const CheckedFile shared{.nt_path = LR"(\Device\Mup\mockserver\share\a.exe)"};
  files().Set(LR"(\\?\GLOBALROOT)" + shared.nt_path, {.id = 1});
  FileWants wants = kSignature;
  wants.version = true;
  wants.packed = true;
  feed().Request(1, shared, wants);
  const FileAnswer answer = Wait(1);
  EXPECT_EQ(enrich::test::SignatureIn(*answer.facts).verdict, Verdict::kNotChecked);
  EXPECT_TRUE(answer.lasting) << "asking again would find the same";
  EXPECT_EQ(files().counts().opened, 0);

  const auto verified = std::make_shared<Verified>();
  const Ticket ticket = Verify(shared, native::RevocationMode::kCacheOnly, verified);
  EXPECT_EQ(busy(), 1U);
  ASSERT_TRUE(DrainUntil([&verified] { return verified->ended; }));
  EXPECT_EQ(busy(), 0U);
  ASSERT_TRUE(verified->facts) << verified->facts.error().ToString();
  EXPECT_EQ(enrich::test::SignatureIn(**verified->facts).verdict, Verdict::kVerified);
  EXPECT_TRUE((*verified->facts)->version) << "read with it";

  const auto stated = std::make_shared<Verified>();
  const Ticket refused =
      Verify(LR"(\\mockserver\share\a.exe)", native::RevocationMode::kCacheOnly, stated);
  ASSERT_TRUE(DrainUntil([&stated] { return stated->ended; }));
  ASSERT_TRUE(stated->facts);
  EXPECT_EQ(enrich::test::SignatureIn(**stated->facts).verdict, Verdict::kNotChecked)
      << "a loader path";
}

// A dropped request gives no answer, and neither does a feed that ended.
TEST_F(FileFactsServiceTest, DroppedRequestsAndAnEndedFeedGiveNoAnswer) {
  constexpr const wchar_t* kHeld = LR"(C:\mock\held.exe)";
  const auto held = std::make_shared<std::binary_semaphore>(0);
  files().Set(Opened(kHeld), {.id = 2, .held = held});
  files().Set(Opened(kPath), {.id = 1});
  feed().Request(1, {.path = kHeld}, kSignature);
  ASSERT_TRUE(enrich::test::WaitUntil([this] { return files().counts().entered == 1; }));
  feed().Drop(1);
  feed().Request(2, {.path = kPath}, kVersion);
  static_cast<void>(Wait(2));
  feed().Request(3, {.path = kHeld}, kSignature);
  EndFeed();
  held->release();
  ASSERT_TRUE(enrich::test::WaitUntil([this] { return files().counts().checked == 1; }));
  feed().Request(4, {.path = kPath}, kVersion);
  static_cast<void>(Wait(4));
  EXPECT_EQ(answers().size(), 2U) << "those of requests 2 and 4";
}

// A check held by its server: Cancel ends the operation, and so does the shutdown, in time.
TEST_F(FileFactsServiceTest, AHeldCheckHoldsNeitherACancelNorTheShutdown) {
  const auto held = std::make_shared<std::binary_semaphore>(0);
  files().Set(Opened(kPath), {.id = 1, .held = held});
  const auto verified = std::make_shared<Verified>();
  Ticket ticket = Verify(kPath, native::RevocationMode::kOnline, verified);
  ASSERT_TRUE(enrich::test::WaitUntil([this] { return files().counts().entered == 1; }));
  ticket.Cancel();
  ASSERT_TRUE(DrainUntil([&verified] { return verified->ended; }));
  ASSERT_FALSE(verified->facts);
  EXPECT_EQ(verified->facts.error().code(), kErrorCancelled);
  feed().Request(1, {.path = kPath}, kSignature);
  const auto started = std::chrono::steady_clock::now();
  workers().Shutdown(workers::Trigger::kRunEnd);
  EXPECT_LT(std::chrono::steady_clock::now() - started, workers::kDefaultJoinBound);
  held->release();
}

}  // namespace
}  // namespace qi::services
