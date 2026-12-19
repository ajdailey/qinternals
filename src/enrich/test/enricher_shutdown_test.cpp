// The shutdown while a signature check waits for a server that does not answer.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <semaphore>
#include <string>
#include <vector>

#include "enricher_fakes.h"
#include "qi/enrich/enricher.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::enrich {
namespace {

using test::Answer;
using test::FakeFiles;
using test::WaitUntil;

[[nodiscard]] FileRequest OnlineCheckOf(const std::wstring& path) {
  return {.file = {.path = path},
          .signature = true,
          .version = false,
          .mode = native::RevocationMode::kOnline,
          .priority = workers::Priority::kNormal};
}

// The shutdown ends inside the join bound with no WARN, so the exit code is unchanged: the blocked
// thread is left to end with the process, and no waiting request is answered or started. The call
// that returns later touches nothing that is gone.
TEST(EnricherShutdownTest, ABlockedCheckIsLeftBehind) {
  test_support::RecordingLogSink log;
  const auto held = std::make_shared<std::binary_semaphore>(0);
  const auto files = std::make_shared<FakeFiles>();
  constexpr const wchar_t* kBlocked = LR"(C:\mock\blocked.dll)";
  files->Set(kBlocked, {.id = 1, .held = held});
  Answer blocked;
  Answer late;
  {
    workers::Workers workers({}, log);
    Enricher enricher(workers, files);
    static_cast<void>(enricher.Request(OnlineCheckOf(kBlocked), blocked.Done()));
    ASSERT_TRUE(WaitUntil([&files] { return files->counts().entered == 1; }));
    const auto started = std::chrono::steady_clock::now();
    workers.Shutdown(workers::Trigger::kCtrlC);
    EXPECT_LT(std::chrono::steady_clock::now() - started, workers::kDefaultJoinBound);
    EXPECT_TRUE(blocked.gone());
    files->Set(LR"(C:\mock\late.dll)", {.id = 2});
    EXPECT_EQ(enricher.Request(OnlineCheckOf(LR"(C:\mock\late.dll)"), late.Done()), 0U);
    EXPECT_TRUE(late.gone());
  }
  EXPECT_EQ(blocked.Wait(), nullptr);
  EXPECT_EQ(files->counts().opened, 1);
  EXPECT_EQ(log.Count(L"INFO shutdown: qi-verify-1 still running"), 1U);
  EXPECT_EQ(log.Count(L"WARN"), 0U);
  EXPECT_EQ(test_support::QiThreadNames(), std::vector<std::wstring>{L"qi-verify-1"});
  held->release();
  EXPECT_TRUE(test_support::QiThreadsAfter(test::kBound).empty());
}

// The shutdown refuses new tasks before it drops the requests. A check that ends in between finds
// its answer refused: its `done` goes uncalled with no lock held, so it can own anything, the last
// reference to the Enricher too.
TEST(EnricherShutdownTest, ARefusedAnswerIsDestroyedWithNoLockHeld) {
  test_support::RecordingLogSink log;
  const auto held = std::make_shared<std::binary_semaphore>(0);
  const auto files = std::make_shared<FakeFiles>();
  constexpr const wchar_t* kPath = LR"(C:\mock\a.dll)";
  files->Set(kPath, {.id = 1, .held = held});
  std::atomic<bool> called{false};
  bool gone = false;
  workers::Workers workers({}, log);
  auto enricher = std::make_shared<Enricher>(workers, files);
  const std::weak_ptr<Enricher> alive = enricher;
  workers.AddShutdownStep(workers::Phase::kStopNew, L"mock end of the check",
                          [&held, &alive, &gone] {
                            held->release();
                            gone = WaitUntil([&alive] { return alive.expired(); });
                          });
  static_cast<void>(enricher->Request(
      OnlineCheckOf(kPath),
      [&called, owner = enricher](const FileFactsResult& /*facts*/) { called = true; }));
  enricher.reset();
  ASSERT_TRUE(WaitUntil([&files] { return files->counts().entered == 1; }));
  workers.Shutdown(workers::Trigger::kCtrlC);
  EXPECT_TRUE(gone);
  EXPECT_FALSE(called);
  EXPECT_TRUE(test_support::QiThreadsAfter(test::kBound).empty());
}

// Threads that wait for work end in the step-2 drop, before the join bound and the release bound.
TEST(EnricherShutdownTest, IdleThreadsEnd) {
  test_support::RecordingLogSink log;
  const auto files = std::make_shared<FakeFiles>();
  files->Set(LR"(C:\mock\a.dll)", {.id = 1});
  Answer answer;
  {
    workers::Workers workers({}, log);
    Enricher enricher(workers, files);
    static_cast<void>(enricher.Request(OnlineCheckOf(LR"(C:\mock\a.dll)"), answer.Done()));
    EXPECT_EQ(answer.WaitVerdict(), Verdict::kVerified);
    workers.Shutdown(workers::Trigger::kRunEnd);
  }
  EXPECT_EQ(log.Count(L"still running"), 0U);
  EXPECT_TRUE(test_support::QiThreadsAfter(test::kBound).empty());
}

}  // namespace
}  // namespace qi::enrich
