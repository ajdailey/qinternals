// The ambient ProcessService on Workers with a ManualDispatcher: coalesced Watch deliveries,
// Refresh Now on every exit path with the busy count back to 0, Arrange of either kind, and the
// history slices.

#include "qi/services/process_service.h"

#include <gtest/gtest.h>
#include <wil/resource.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <semaphore>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/history/ambient_refresh.h"
#include "qi/history/published.h"
#include "qi/native/system_info.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/process_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/snapshot/system_snapshotter.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/result_value.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using std::chrono::milliseconds;
using test_support::ManualDispatcher;
using test_support::RecordingLogSink;
using test_support::ValueOf;

constexpr milliseconds kBound{30000};
constexpr std::uint64_t kGeneration = 3;
constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kErrorInternal = 1359;  // ERROR_INTERNAL_ERROR

// A process list that fails, or throws.
class BrokenList final : public snapshot::ProcessList {
 public:
  explicit BrokenList(bool throws) : throws_(throws) {}
  [[nodiscard]] Result<snapshot::RawProcesses> Take(
      snapshot::ProcessHandleCache& /*handles*/) override {
    if (throws_) {
      throw std::runtime_error("mock list failure");
    }
    return std::unexpected(Error::Win32(kErrorAccessDenied, L"mock list"));
  }

 private:
  bool throws_;
};

// Workers, an AmbientRefresh over `list` (the class 5 list by default) and the service, shut down
// before the service and the refresh are destroyed.
class Harness {
 public:
  explicit Harness(
      std::unique_ptr<snapshot::ProcessList> list = std::make_unique<snapshot::NtProcessList>(),
      const workers::Config& config = {})
      : workers_(config, log_),
        ambient_(
            workers_, log_,
            std::make_unique<snapshot::ProcessSnapshotter>(
                std::move(list), std::make_unique<snapshot::NtProcessorSource>(),
                std::make_unique<snapshot::NativeProcessOpener>(), snapshot::NativeAccountLookup(),
                std::make_unique<snapshot::UnavailableGuiResources>(),
                std::make_unique<snapshot::NativeServiceList>()),
            std::make_unique<snapshot::SystemSnapshotter>(
                std::make_unique<snapshot::NtProcessorSource>(),
                std::make_unique<snapshot::NtSystemIoSource>(),
                std::make_unique<snapshot::UnavailableDiskSource>(L"mock"),
                std::make_unique<snapshot::UnavailableAdapterSource>(L"mock"))),
        service_(MakeAmbientProcessService(ambient_, workers_, dispatcher_)) {
    ambient_.SetColumns(snapshot::ColumnSet());
  }
  Harness(const Harness&) = delete;
  Harness& operator=(const Harness&) = delete;
  Harness(Harness&&) = delete;
  Harness& operator=(Harness&&) = delete;
  ~Harness() { workers_.Shutdown(workers::Trigger::kRunEnd); }

  RecordingLogSink& log() { return log_; }
  workers::Workers& workers() { return workers_; }
  history::AmbientRefresh& ambient() { return ambient_; }
  ManualDispatcher& dispatcher() { return dispatcher_; }
  ProcessService& service() { return *service_; }

  // Waits for a post and drains; the number of tasks run.
  std::size_t DrainOnePost() {
    EXPECT_TRUE(dispatcher_.WaitForPost(kBound));
    return dispatcher_.Drain();
  }

 private:
  RecordingLogSink log_;
  ManualDispatcher dispatcher_;
  workers::Workers workers_;
  history::AmbientRefresh ambient_;
  std::unique_ptr<ProcessService> service_;
};

// What a completion received.
template <typename T>
struct Received {
  int calls = 0;
  std::uint64_t generation = 0;
  std::optional<Result<T>> result;
  std::size_t busy_at_completion = 0;
};

template <typename T>
[[nodiscard]] Completion<T> Record(Received<T>& received,
                                   const std::shared_ptr<ActivityCounts>& counts = nullptr) {
  return [&received, counts](std::uint64_t generation, Result<T> result) {
    ++received.calls;
    received.generation = generation;
    received.result = std::move(result);
    received.busy_at_completion = counts ? counts->busy() : 0;
  };
}

// The value a completion received, or nullopt after a failure when it received an error or
// nothing.
template <typename T>
[[nodiscard]] std::optional<T> ValueReceived(const Received<T>& received) {
  if (!received.result) {
    ADD_FAILURE() << "nothing received";
    return std::nullopt;
  }
  return ValueOf(*received.result);
}

// The error a completion received, or a failure when it received a value or nothing.
template <typename T>
[[nodiscard]] std::optional<Error> ErrorOf(const Received<T>& received) {
  if (!received.result || *received.result) {
    ADD_FAILURE() << "no error received";
    return std::nullopt;
  }
  return received.result->error();
}

TEST(ProcessServiceTest, WatchDeliversThePublishedPairsCoalesced) {
  Harness harness;
  std::vector<std::uint64_t> ticks;
  std::vector<std::uint64_t> generations;
  harness.service().Watch(kGeneration,
                          [&](std::uint64_t generation, const history::Latest& latest) {
                            generations.push_back(generation);
                            ticks.push_back(latest.ticks);
                            EXPECT_TRUE(latest.processes && latest.system);
                          });
  ASSERT_TRUE(ValueOf(harness.ambient().RunNow(std::stop_token())));
  ASSERT_TRUE(ValueOf(harness.ambient().RunNow(std::stop_token())));
  EXPECT_EQ(harness.dispatcher().queued(), 1U) << "one delivery for two publications";
  EXPECT_EQ(harness.dispatcher().Drain(), 1U);
  EXPECT_EQ(ticks, std::vector<std::uint64_t>{2});
  EXPECT_EQ(generations, std::vector<std::uint64_t>{kGeneration});

  ASSERT_TRUE(ValueOf(harness.ambient().RunNow(std::stop_token())));
  EXPECT_EQ(harness.dispatcher().Drain(), 1U);
  EXPECT_EQ(ticks, (std::vector<std::uint64_t>{2, 3}));

  // A publication pending when the watch stops is never delivered.
  ASSERT_TRUE(ValueOf(harness.ambient().RunNow(std::stop_token())));
  harness.service().StopWatching();
  ASSERT_TRUE(ValueOf(harness.ambient().RunNow(std::stop_token())));
  harness.dispatcher().Drain();
  EXPECT_EQ(ticks.size(), 2U);
}

TEST(ProcessServiceTest, RefreshNowDeliversOnceWithTheGuardReleasedFirst) {
  Harness harness;
  auto counts = std::make_shared<ActivityCounts>(1);
  Received<history::Latest> received;
  static_cast<void>(harness.service().RefreshNow(
      kGeneration, ActivityCounts::Enter(counts, 0, Busy::kBusy), Record(received, counts)));
  EXPECT_EQ(harness.DrainOnePost(), 1U);
  EXPECT_EQ(received.calls, 1);
  EXPECT_EQ(received.generation, kGeneration);
  EXPECT_GE(ValueReceived(received).value_or(history::Latest{}).ticks, 1U);
  EXPECT_EQ(received.busy_at_completion, 0U);
  EXPECT_EQ(counts->in_flight(0), 0U);
}

// The I/O pool's one thread blocked: Refresh Now waits queued, is canceled, and never runs.
TEST(ProcessServiceTest, ARefreshCanceledWhileQueuedEndsCanceled) {
  Harness harness(std::make_unique<snapshot::NtProcessList>(), {.io_threads = 1});
  std::counting_semaphore<> release{0};
  const auto unblock = wil::scope_exit([&release] { release.release(); });
  static_cast<void>(
      harness.workers().Submit(workers::Pool::kIo, L"mock blocker",
                               [&release](const std::stop_token& /*stop*/) { release.acquire(); }));
  auto counts = std::make_shared<ActivityCounts>(1);
  Received<history::Latest> received;
  Ticket ticket = harness.service().RefreshNow(
      kGeneration, ActivityCounts::Enter(counts, 0, Busy::kBusy), Record(received, counts));
  ticket.Cancel();
  release.release();
  EXPECT_EQ(harness.DrainOnePost(), 1U);
  EXPECT_EQ(ErrorOf(received).value_or(Error::Win32(0, L"")).code(), kErrorCancelled);
  EXPECT_EQ(harness.ambient().latest().ticks, 0U) << "the run never ran";
  EXPECT_EQ(counts->busy(), 0U);
}

TEST(ProcessServiceTest, AFailedRunEndsWithItsError) {
  Harness harness(std::make_unique<BrokenList>(false));
  auto counts = std::make_shared<ActivityCounts>(1);
  Received<history::Latest> received;
  static_cast<void>(harness.service().RefreshNow(
      kGeneration, ActivityCounts::Enter(counts, 0, Busy::kBusy), Record(received, counts)));
  EXPECT_EQ(harness.DrainOnePost(), 1U);
  EXPECT_EQ(ErrorOf(received).value_or(Error::Win32(0, L"")).code(), kErrorAccessDenied);
  EXPECT_EQ(counts->busy(), 0U);
}

// The failure is delivered, and the task wrapper records and logs the exception.
TEST(ProcessServiceTest, AThrowingRunEndsWithItsTextAndIsLogged) {
  Harness harness(std::make_unique<BrokenList>(true));
  auto counts = std::make_shared<ActivityCounts>(1);
  Received<history::Latest> received;
  static_cast<void>(harness.service().RefreshNow(
      kGeneration, ActivityCounts::Enter(counts, 0, Busy::kBusy), Record(received, counts)));
  EXPECT_EQ(harness.DrainOnePost(), 1U);
  const std::optional<Error> error = ErrorOf(received);
  ASSERT_TRUE(error);
  EXPECT_EQ(error.value_or(Error::Win32(0, L"")).code(), kErrorInternal);
  EXPECT_NE(error.value_or(Error::Win32(0, L"")).operation().find(L"mock list failure"),
            std::wstring::npos);
  EXPECT_EQ(counts->busy(), 0U);
  harness.workers().Shutdown(workers::Trigger::kRunEnd);
  EXPECT_EQ(harness.log().Count(L"mock list failure"), 1U);
}

// Shutdown step 1 closes the Dispatcher: the result is dropped, the guard still released, by the
// worker that destroys the posted task (a bounded poll).
TEST(ProcessServiceTest, AClosedDispatcherDropsTheResultAndReleasesTheGuard) {
  Harness harness;
  harness.dispatcher().Close();
  auto counts = std::make_shared<ActivityCounts>(1);
  Received<history::Latest> received;
  static_cast<void>(harness.service().RefreshNow(
      kGeneration, ActivityCounts::Enter(counts, 0, Busy::kBusy), Record(received, counts)));
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (counts->busy() != 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  EXPECT_EQ(counts->busy(), 0U);
  EXPECT_EQ(harness.dispatcher().Drain(), 0U);
  EXPECT_EQ(received.calls, 0);
}

// A user change's arrangement holds the busy count until its completion; a new pair's, with an
// empty guard, never raises it. Both run snapshot::Arrange on the request.
TEST(ProcessServiceTest, ArrangeDeliversTheRowsBusyOrContinuous) {
  Harness harness;
  auto snapshot = std::make_shared<snapshot::ProcessSnapshot>();
  snapshot->rows.resize(2);
  snapshot->rows.front().key = {.pid = 1, .create_time = 1};
  snapshot->rows.front().name = L"mockproc001.exe";
  snapshot->rows.back().key = {.pid = 2, .create_time = 2};
  snapshot::ArrangeRequest request;
  request.processes = snapshot;
  request.filter = L"MOCKPROC";
  auto counts = std::make_shared<ActivityCounts>(1);
  for (const Busy busy : {Busy::kBusy, Busy::kContinuous}) {
    Received<std::shared_ptr<const snapshot::ArrangedRows>> received;
    static_cast<void>(harness.service().Arrange(
        request, kGeneration,
        busy == Busy::kBusy ? ActivityCounts::Enter(counts, 0, busy) : BusyGuard(),
        Record(received, counts)));
    EXPECT_EQ(harness.DrainOnePost(), 1U);
    EXPECT_EQ(received.calls, 1);
    EXPECT_EQ(received.generation, kGeneration);
    EXPECT_EQ(received.busy_at_completion, 0U);
    const std::shared_ptr<const snapshot::ArrangedRows> rows =
        ValueReceived(received).value_or(nullptr);
    ASSERT_NE(rows, nullptr);
    EXPECT_EQ(rows->processes, snapshot);
    EXPECT_EQ(rows->matches, 1U);
  }
}

TEST(ProcessServiceTest, HistorySlicesArriveThroughTheDispatcher) {
  Harness harness;
  ASSERT_TRUE(ValueOf(harness.ambient().RunNow(std::stop_token())));
  Received<std::shared_ptr<const history::SystemSlice>> system;
  static_cast<void>(harness.service().ReadSystemHistory(kGeneration, Record(system)));
  EXPECT_EQ(harness.DrainOnePost(), 1U);
  const std::shared_ptr<const history::SystemSlice> slice = ValueReceived(system).value_or(nullptr);
  ASSERT_NE(slice, nullptr);
  EXPECT_EQ(slice->samples.size(), 1U);

  const ProcessKey self = [&harness] {
    const history::Latest latest = harness.ambient().latest();
    if (!latest.processes) {
      return ProcessKey{};
    }
    for (const snapshot::ProcessRow& row : latest.processes->rows) {
      if (row.key.pid == native::CurrentProcessId()) {
        return row.key;
      }
    }
    return ProcessKey{};
  }();
  Received<std::shared_ptr<const history::ProcessSlice>> own;
  static_cast<void>(harness.service().ReadProcessHistory(self, kGeneration, Record(own)));
  EXPECT_EQ(harness.DrainOnePost(), 1U);
  EXPECT_NE(ValueReceived(own).value_or(nullptr), nullptr);

  Received<std::shared_ptr<const history::ProcessSlice>> unknown;
  static_cast<void>(harness.service().ReadProcessHistory(ProcessKey{.pid = 1, .create_time = 1},
                                                         kGeneration, Record(unknown)));
  EXPECT_EQ(harness.DrainOnePost(), 1U);
  ASSERT_TRUE(ValueReceived(unknown)) << "a value: null";
  EXPECT_EQ(ValueReceived(unknown).value_or(nullptr), nullptr) << "no ring for that key";
}

}  // namespace
}  // namespace qi::services
