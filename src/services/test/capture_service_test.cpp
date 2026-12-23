// CaptureService over a fake backend on Workers and a ManualDispatcher: exactly one completion on
// every path with the busy count back at 0, the updates and where they end, a start that fails, is
// canceled or cannot write its file, a capture that ends by itself, clear, and export.

#include "qi/services/capture_service.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "capture_parts.h"
#include "fake_capture_backend.h"
#include "qi/capture/capture_specs.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/native/etw_calls.h"
#include "qi/native/performance_clock.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/shutdown.h"
#include "synthetic_events.h"

namespace qi::services {
namespace {

using capture::test::FakeBackend;

// A generous bound for an effect of another thread; only a defect reaches it.
constexpr std::chrono::seconds kEffect{30};
constexpr std::chrono::milliseconds kPoll{20};
constexpr std::uint64_t kFileKey = 0xFFFF'8000'0000'2000;
constexpr std::uint64_t kViewBase = 0x10000;
constexpr std::uint64_t kViewSize = 0x1000;
constexpr std::uint64_t kRows = 1500;  // More than one chunk of the exporter's cancel check.

constexpr std::uint32_t kErrorNoResult = 1;
constexpr std::uint64_t kExport = 9;  // An export's generation.
constexpr std::int64_t kNow = 10'000;

// What one operation delivered.
template <typename T>
struct Outcome {
  int calls = 0;
  std::uint64_t generation = 0;
  Result<T> result = std::unexpected(Error::Win32(kErrorNoResult, L"no result yet"));
};

// Holds the export at its first row until Open.
class ExportGate {
 public:
  std::wstring Pass(std::wstring_view path) {
    entered_.store(true);
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return open_; });
    return std::wstring(path);
  }
  void Open() {
    const std::scoped_lock lock(mutex_);
    open_ = true;
    changed_.notify_all();
  }
  [[nodiscard]] bool entered() const noexcept { return entered_.load(); }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  bool open_ = false;
  std::atomic<bool> entered_{false};
};

// The clocks a test sets; one left empty stands, or is the system's.
struct Clocks {
  std::function<std::int64_t()> now{};
  std::function<std::chrono::steady_clock::time_point()> stop{};
};

class CaptureServiceTest : public capture::test::CaptureFixture {
 public:
  void TearDown() override {
    EXPECT_EQ(counts_->busy(), 0U);
    EXPECT_EQ(counts_->background(), 0U);
    capture::test::CaptureFixture::TearDown();
  }

  void Make(std::unique_ptr<FakeBackend> backend,
            std::function<std::wstring(std::wstring_view)> path_text = {}, Clocks clocks = {}) {
    service_ = detail::MakeCaptureService(
        {.workers = &workers_, .dispatcher = &dispatcher_, .log = &log_},
        {.backend = std::move(backend),
         .environment = {.clock =
                             [] {
                               constexpr std::int64_t kMilliseconds = 1000;
                               return native::PerformanceClock{
                                   .frequency = kMilliseconds, .counter = kNow, .system_time = 1};
                             },
                         .now = clocks.now ? std::move(clocks.now)
                                           : std::function<std::int64_t()>([] { return kNow; }),
                         .read_command_line = {},
                         .stop_clock = clocks.stop ? std::move(clocks.stop)
                                                   : &std::chrono::steady_clock::now},
         .options = capture::test::SmallOptions(),
         .path_text = std::move(path_text)});
  }
  [[nodiscard]] BusyGuard Enter(Busy busy) { return ActivityCounts::Enter(counts_, 0, busy); }
  template <typename T>
  [[nodiscard]] static Completion<T> Into(const std::shared_ptr<Outcome<T>>& outcome) {
    return [outcome](std::uint64_t generation, Result<T> result) {
      ++outcome->calls;
      outcome->generation = generation;
      outcome->result = std::move(result);
    };
  }

  Ticket Start(CaptureStart start = {}) {
    started_ = std::make_shared<Outcome<CaptureUpdate>>();
    return service_->Start(
        std::move(start), ++generation_, Enter(Busy::kBusy),
        [this](std::uint64_t generation, const CaptureUpdate& update) {
          updates_.emplace_back(generation, update);
        },
        Into(started_));
  }
  void Stop(Busy busy = Busy::kBusy) {
    stopped_ = std::make_shared<Outcome<CaptureUpdate>>();
    service_->Stop(++generation_, Enter(busy), Into(stopped_));
  }
  // Drains the dispatcher until `holds`, or the bound passes.
  [[nodiscard]] bool Until(const std::function<bool()>& holds) {
    const auto deadline = std::chrono::steady_clock::now() + kEffect;
    while (!holds()) {
      if (std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
      static_cast<void>(dispatcher_.WaitForPost(kPoll));
      static_cast<void>(dispatcher_.Drain());
    }
    return true;
  }
  template <typename T>
  [[nodiscard]] bool Done(const std::shared_ptr<Outcome<T>>& outcome) {
    return Until([&outcome] { return outcome->calls > 0; });
  }
  // Drains the dispatcher until a timer like the updates' own, started now, ran twice.
  [[nodiscard]] bool TwoMorePeriods() {
    const auto ran = std::make_shared<std::atomic<int>>(0);
    const workers::TimerHandle marker =
        workers_.Every(capture::kViewPeriod, workers::Pool::kCpu, L"marker",
                       [ran](const std::stop_token& /*stop*/) { ++*ran; });
    const bool twice = Until([&ran] { return ran->load() >= 2; });
    marker.Cancel();
    return twice;
  }
  // A started and stopped capture with kRows map events.
  void RecordRows(std::function<std::wstring(std::wstring_view)> path_text = {}) {
    std::unique_ptr<FakeBackend> backend = Backend();
    backend->kernel_source->DeliverAtStop([](native::EtwEventSink& sink) {
      capture::test::EventBuilder built;
      built.Pointer(L"ViewBase", kViewBase)
          .Pointer(L"FileKey", kFileKey)
          .Pointer(L"MiscInfo", 0)
          .Pointer(L"ViewSize", kViewSize)
          .U64(L"ByteOffset", 0)
          .U32(L"ProcessId", capture::test::kMockPid);
      const native::EtwEvent event = built.Classic(etw::kFileIoClass, etw::file_io::kMapFile);
      for (std::uint64_t i = 0; i < kRows; ++i) {
        sink.OnEvent(event);
      }
    });
    Make(std::move(backend), std::move(path_text));
    static_cast<void>(Start());
    ASSERT_TRUE(Done(started_));
    Stop();
    ASSERT_TRUE(Done(stopped_));
    ASSERT_TRUE(stopped_->result.has_value());
    rows_ = stopped_->result->events;
    ASSERT_GT(rows_, 0U);
  }
  [[nodiscard]] static std::ptrdiff_t FilesIn(const test_support::ScopedTempDir& folder) {
    return std::distance(std::filesystem::directory_iterator(folder.path()), {});
  }

  test_support::ManualDispatcher dispatcher_;
  std::shared_ptr<ActivityCounts> counts_ = std::make_shared<ActivityCounts>(1);
  std::unique_ptr<CaptureService> service_;
  std::uint64_t generation_ = 0;
  std::vector<std::pair<std::uint64_t, CaptureUpdate>> updates_;
  std::shared_ptr<Outcome<CaptureUpdate>> started_;
  std::shared_ptr<Outcome<CaptureUpdate>> stopped_;
  std::uint64_t rows_ = 0;
};

TEST_F(CaptureServiceTest, UpdatesRunFromTheStartToTheStopsResultAndNotPastIt) {
  Make(Backend());
  EXPECT_EQ(service_->Current(), CaptureUpdate{});
  static_cast<void>(Start());
  EXPECT_EQ(counts_->busy(), 1U);
  ASSERT_TRUE(Done(started_));
  EXPECT_EQ(started_->generation, 1U);
  ASSERT_TRUE(started_->result.has_value());
  EXPECT_EQ(started_->result->status, CaptureStatus::kRunning);
  EXPECT_EQ(counts_->busy(), 0U);
  ASSERT_TRUE(Until([this] {
    return !updates_.empty() && updates_.back().second.elapsed > std::chrono::milliseconds(0);
  }));
  EXPECT_EQ(updates_.back().first, 1U) << "the start's generation";

  Stop();
  EXPECT_EQ(counts_->busy(), 1U);
  ASSERT_TRUE(Done(stopped_));
  EXPECT_EQ(stopped_->generation, 2U);
  ASSERT_TRUE(stopped_->result.has_value());
  EXPECT_EQ(stopped_->result->status, CaptureStatus::kStopped);
  EXPECT_TRUE(stopped_->result->complete);
  const std::size_t seen = updates_.size();
  ASSERT_TRUE(TwoMorePeriods());
  EXPECT_EQ(updates_.size(), seen);
  EXPECT_EQ(service_->Current(), *stopped_->result) << "the elapsed time stands";
  EXPECT_EQ(started_->calls, 1);
  EXPECT_EQ(stopped_->calls, 1);
}

TEST_F(CaptureServiceTest, AFileThatCannotBeWrittenFailsTheStartBeforeAnySession) {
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
  EXPECT_EQ(FilesIn(folder), 0) << "the check leaves nothing";
  Stop();
  EXPECT_TRUE(Done(stopped_));
}

TEST_F(CaptureServiceTest, AReadOnlyFileFailsTheStartBeforeAnySession) {
  constexpr auto kWrite = std::filesystem::perms::owner_write;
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
TEST_F(CaptureServiceTest, AnUnelevatedStartIsRefusedBeforeItsFileIsLookedAt) {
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

// The merge's first turn fails. Whether that comes before the start's end is a race: it starts
// again until it did once.
TEST_F(CaptureServiceTest, AMergeThatFailsDuringTheStartLeavesNothingRunning) {
  Make(Backend(), {}, {.now = []() -> std::int64_t { throw std::bad_alloc(); }});
  const auto deadline = std::chrono::steady_clock::now() + kEffect;
  bool failed = false;
  while (!failed && std::chrono::steady_clock::now() < deadline) {
    static_cast<void>(Start());
    ASSERT_TRUE(Done(started_));
    failed = !started_->result.has_value();
    if (!failed) {
      Stop();
      ASSERT_TRUE(Done(stopped_));
    }
    ASSERT_EQ(service_->Current().status, CaptureStatus::kStopped);
  }
  ASSERT_TRUE(failed) << "no start lost the race";
  EXPECT_TRUE(service_->Current().reason.contains(L"the merge failed"));
  updates_.clear();
  ASSERT_TRUE(TwoMorePeriods());
  EXPECT_TRUE(updates_.empty());
}

// The first stop fails before it changes anything.
TEST_F(CaptureServiceTest, AStopThatFailsLeavesTheUpdatesOfTheRunningCapture) {
  const auto failures = std::make_shared<std::atomic<int>>(1);
  Make(Backend(), {}, {.stop = [failures] {
         if (failures->fetch_sub(1) > 0) {
           throw std::bad_alloc();
         }
         return std::chrono::steady_clock::now();
       }});
  static_cast<void>(Start());
  ASSERT_TRUE(Done(started_));
  Stop();
  ASSERT_TRUE(Done(stopped_));
  EXPECT_FALSE(stopped_->result.has_value());
  EXPECT_EQ(service_->Current().status, CaptureStatus::kRunning);
  const std::chrono::milliseconds elapsed = service_->Current().elapsed;
  updates_.clear();
  EXPECT_TRUE(Until(
      [this, elapsed] { return !updates_.empty() && updates_.back().second.elapsed > elapsed; }));
  Stop();
  ASSERT_TRUE(Done(stopped_));
  ASSERT_TRUE(stopped_->result.has_value());
  EXPECT_EQ(stopped_->result->status, CaptureStatus::kStopped);
}

TEST_F(CaptureServiceTest, AClearOfARunningCaptureIsPendingUntilAnUpdateShowsIt) {
  const auto held = std::make_shared<std::atomic<bool>>(false);
  Make(Backend(), {}, {.now = [held, test = std::this_thread::get_id()] {
         while (std::this_thread::get_id() != test && held->load()) {
           std::this_thread::yield();
         }
         return kNow;
       }});
  static_cast<void>(Start());
  ASSERT_TRUE(Done(started_));
  held->store(true);
  const CaptureUpdate cleared = service_->Clear();
  held->store(false);
  EXPECT_TRUE(cleared.clearing);
  updates_.clear();
  EXPECT_TRUE(Until([this] { return !updates_.empty() && !updates_.back().second.clearing; }));
  Stop();
  EXPECT_TRUE(Done(stopped_));
}

TEST_F(CaptureServiceTest, AnUnelevatedStartHasItsOwnCodeAndASecondStartRuns) {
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

TEST_F(CaptureServiceTest, ACancelDuringTheSnapshotCompletesOnce) {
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

TEST_F(CaptureServiceTest, ACaptureThatEndsByItselfIsAnUpdateAndItsStopIsNotBusy) {
  std::unique_ptr<FakeBackend> backend = Backend();
  const auto source = backend->manifest_source;
  Make(std::move(backend));
  static_cast<void>(Start());
  ASSERT_TRUE(Done(started_));
  source->End(Error::Win32(capture::test::kErrorBadLength, L"ProcessTrace"));
  ASSERT_TRUE(Until([this] {
    return !updates_.empty() && updates_.back().second.status == CaptureStatus::kEnded;
  }));
  EXPECT_NE(updates_.back().second.reason, L"");
  Stop(Busy::kContinuous);
  EXPECT_EQ(counts_->busy(), 0U);
  ASSERT_TRUE(Done(stopped_));
  ASSERT_TRUE(stopped_->result.has_value());
  EXPECT_FALSE(stopped_->result->complete);
  EXPECT_EQ(stopped_->result->status, CaptureStatus::kStopped);
}

TEST_F(CaptureServiceTest, TheCostlyOptionSaysWhyItIsOff) {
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

TEST_F(CaptureServiceTest, ACaptureWithoutStacksEnablesNone) {
  Make(Backend());
  static_cast<void>(Start({.stacks = false}));
  ASSERT_TRUE(Done(started_));
  EXPECT_EQ(capture::test::CountOf(calls_->Taken(), L"start capture without stacks"), 1U);
  Stop();
  EXPECT_TRUE(Done(stopped_));
}

TEST_F(CaptureServiceTest, AnExportHasTheStoredRowsAndAClearLeavesNone) {
  const test_support::ScopedTempDir folder;
  RecordRows();
  const std::wstring path = (folder.path() / L"mock.csv").wstring();
  const auto exported = std::make_shared<Outcome<std::uint64_t>>();
  std::vector<ExportProgress> progress;
  static_cast<void>(service_->Export(
      path, kExport, Enter(Busy::kBusy),
      [&progress, exported](std::uint64_t generation, const ExportProgress& at) {
        EXPECT_EQ(generation, kExport);
        EXPECT_EQ(exported->calls, 0) << "progress after the result";
        progress.push_back(at);
      },
      Into(exported)));
  // The rows are those of the call.
  EXPECT_EQ(service_->Clear().events, 0U);
  ASSERT_TRUE(Done(exported));
  ASSERT_TRUE(exported->result.has_value());
  EXPECT_GE(exported->result.value(), rows_);
  ASSERT_FALSE(progress.empty());
  EXPECT_EQ(progress.back().total, exported->result.value());
  EXPECT_EQ(FilesIn(folder), 1);

  const auto empty = std::make_shared<Outcome<std::uint64_t>>();
  static_cast<void>(service_->Export(
      path, kExport + 1, Enter(Busy::kBusy), [](std::uint64_t, const ExportProgress&) {},
      Into(empty)));
  ASSERT_TRUE(Done(empty));
  EXPECT_EQ(empty->result.value_or(1), 0U);
}

TEST_F(CaptureServiceTest, ACanceledExportCompletesOnceAndLeavesNoFile) {
  const test_support::ScopedTempDir folder;
  const auto gate = std::make_shared<ExportGate>();
  RecordRows([gate](std::wstring_view path) { return gate->Pass(path); });
  const auto exported = std::make_shared<Outcome<std::uint64_t>>();
  Ticket ticket =
      service_->Export((folder.path() / L"mock.csv").wstring(), kExport, Enter(Busy::kBusy),
                       [](std::uint64_t, const ExportProgress&) {}, Into(exported));
  ASSERT_TRUE(Until([&gate] { return gate->entered(); }));
  ticket.Cancel();
  gate->Open();
  ASSERT_TRUE(Done(exported));
  ASSERT_FALSE(exported->result.has_value());
  EXPECT_EQ(exported->result.error().code(), kErrorCancelled);
  EXPECT_EQ(exported->calls, 1);
  EXPECT_EQ(FilesIn(folder), 0);
}

// Closing the program: step 1 closes the dispatcher, so nothing completes, and nothing is busy.
TEST_F(CaptureServiceTest, AShutdownWhileRunningEndsTheCapture) {
  Make(Backend());
  static_cast<void>(Start());
  ASSERT_TRUE(Done(started_));
  dispatcher_.Close();
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_EQ(service_->Current().status, CaptureStatus::kStopped);
  EXPECT_FALSE(service_->Current().complete);
}

}  // namespace
}  // namespace qi::services
