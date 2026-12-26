// Admin lane: needs an elevated token. A key open before the start that the start's read cannot
// name has the name of its control block; the rundown gives names, and its session ends.

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

#include "own_sessions.h"
#include "qi/capture/capture.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
#include "qi/capture/open_objects.h"
#include "qi/common/expected.h"
#include "qi/native/probes.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/process_reads.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/terminable.h"
#include "qi/workers/workers.h"
#include "scoped_test_key.h"

namespace qi::capture {
namespace {

using test::NoOwnSessionAfter;

constexpr std::chrono::milliseconds kBound{30000};
constexpr std::chrono::milliseconds kPoll{100};

// The system's source, whose read of the keys names none of the test's: as for a key of a protected
// process, which no other process can duplicate.
class WithoutTestKeys final : public OpenObjectSource {
 public:
  explicit WithoutTestKeys(std::unique_ptr<OpenObjectSource> system) : system_(std::move(system)) {}

  OpenObjects ReadFiles(const std::stop_token& stop) override { return system_->ReadFiles(stop); }
  OpenKeys ReadKeys(const std::stop_token& stop) override {
    OpenKeys read = system_->ReadKeys(stop);
    EXPECT_NE(std::erase_if(read.keys,
                            [](const OpenObject& key) {
                              return key.name.find(L"QInternalsTest") != std::wstring::npos;
                            }),
              0U);
    return read;
  }

 private:
  std::unique_ptr<OpenObjectSource> system_;
};

class KeyNamesAdminTest : public ::testing::Test {
 public:
  void TearDown() override {
    capture_.reset();
    workers_.Shutdown(workers::Trigger::kRunEnd);
    EXPECT_TRUE(NoOwnSessionAfter(kBound));
    EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  }

  // The path of this process's first value set, polled for until kBound.
  [[nodiscard]] std::optional<std::wstring> ValueSet() {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    for (;;) {
      const StoreView view = capture_->view()->store->View();
      for (std::uint64_t i = view.first(); i < view.end(); ++i) {
        const std::optional<EventRow> row = view.At(i);
        if (row && row->event().kind == EventKind::kRegSetValue &&
            row->Process().pid == GetCurrentProcessId()) {
          return std::wstring(row->Path());
        }
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        return std::nullopt;
      }
      std::this_thread::sleep_for(kPoll);
    }
  }

  test_support::RecordingLogSink log_{true};
  workers::Workers workers_{{}, log_};
  workers::TerminableWorker& names_ = workers_.Terminable(L"names");
  workers::TerminableWorker& reads_ = workers_.Terminable(L"capture-reads");
  std::unique_ptr<Capture> capture_ = std::make_unique<Capture>(
      workers_, log_,
      MakeSystemCaptureBackend(std::make_unique<WithoutTestKeys>(
          MakeSystemOpenObjects(names_, native::RunProbes(), log_))),
      SystemCaptureEnvironment(std::make_shared<workers::BoundedProcessReads>(reads_)));
};

TEST_F(KeyNamesAdminTest, AKeyTheReadCannotNameHasItsControlBlocksName) {
  constexpr DWORD kValues = 20;  // Two that pair are enough; one of a busy thread may not.
  const test::ScopedTestKey key;
  const auto before = std::chrono::steady_clock::now();
  const Result<void> started = capture_->Start(
      CaptureOptions{}, StoreLimits{.bytes = std::size_t{128} << 20}, std::stop_token());
  ASSERT_TRUE(started.has_value()) << started.error().ToString();
  static_cast<void>(
      std::fputs(std::format("start: {}\n", std::chrono::duration_cast<std::chrono::milliseconds>(
                                                std::chrono::steady_clock::now() - before))
                     .c_str(),
                 stderr));
  EXPECT_EQ(test::OwnSessions().size(), 2U) << "the rundown's session has ended";
  for (DWORD value = 0; value < kValues; ++value) {
    key.SetValue(value);
    std::this_thread::sleep_for(std::chrono::milliseconds{2});  // Past the reach of a pair.
  }
  const std::optional<std::wstring> path = ValueSet();
  if (!path) {
    GTEST_FAIL() << "no row of a value set";
  }
  EXPECT_TRUE(path->starts_with(L"\\REGISTRY\\USER\\")) << *path;
  EXPECT_NE(path->find(L"QInternalsTest\\capture-"), std::wstring::npos) << *path;
  EXPECT_TRUE(path->ends_with(L"\\MockValue")) << *path;
  EXPECT_TRUE(capture_->Stop()) << capture_->view()->reason;
  EXPECT_EQ(log_.Count(L"WARN registry key rundown"), 0U);
  EXPECT_EQ(log_.Count(L"INFO registry keys: 0 names"), 0U);
}

}  // namespace
}  // namespace qi::capture
