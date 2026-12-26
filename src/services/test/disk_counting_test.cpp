// DiskCounting on Workers with a ManualDispatcher and a fake CounterSource, as the Processes tab's
// Disk column counts: 50 hide-show turns keep one session and its counts; the last Stop ends it;
// unelevated, none is attempted; a failed start and each task name the disk counters; a PID used
// again starts at 0. Over the system's source on a fake session, an unknown event layout ends the
// counting once. What both kinds share is NetworkCountingTest's.

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "counter_source.h"
#include "counting.h"
#include "counting_fakes.h"
#include "fake_capture_backend.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/kernel_disk.h"
#include "qi/native/etw_calls.h"
#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/snapshot/process_activity.h"

namespace qi::services::detail {
namespace {

constexpr CounterSubscriber kProcesses = CounterSubscriber::kProcessList;
constexpr std::uint32_t kPid = 4100;
constexpr std::uint32_t kSize = 65536;

[[nodiscard]] etw::DiskEvent Read() {
  return {.direction = etw::DiskDirection::kRead, .pid = kPid, .size = kSize};
}

class DiskCountingTest : public CountingFixture<DiskSessionKind> {
 public:
  // The latest update's bytes read by kPid; 0 without a table.
  [[nodiscard]] std::uint64_t BytesRead() const {
    if (updates_.empty() || !updates_.back().table) {
      return 0;
    }
    const auto& by_pid = updates_.back().table->by_pid;
    const auto found = by_pid.find(kPid);
    return found == by_pid.end() ? 0 : found->second.bytes_read;
  }
};

TEST_F(DiskCountingTest, FiftyHideShowTurnsKeepOneSessionAndItsCounts) {
  constexpr int kTurns = 50;
  const auto counting = Make();
  Count(*counting, kProcesses);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  record_->sink(Read(), kClockStart);
  for (int i = 0; i < kTurns; ++i) {
    counting->Stop(kProcesses);
    Count(*counting, kProcesses);
    static_cast<void>(dispatcher_.Drain());  // The posted stop finds the session wanted.
  }
  ASSERT_TRUE(DrainUntil([this] { return BytesRead() != 0; }));
  EXPECT_EQ(BytesRead(), kSize);
  EXPECT_EQ(Starts(), 1);
  counting->Stop(kProcesses);
  EXPECT_TRUE(RunsEnd());
}

TEST_F(DiskCountingTest, UnelevatedNoSessionIsAttempted) {
  record_->elevated = false;
  const auto counting = Make();
  Count(*counting, kProcesses);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kAdministrator); }));
  EXPECT_EQ(Starts(), 0);
}

TEST_F(DiskCountingTest, AFailedStartNamesTheDiskCounters) {
  constexpr std::uint32_t kErrorAccessDenied = 5;
  record_->start_error = Error::Win32(kErrorAccessDenied, L"StartTraceW");
  const auto counting = Make();
  Count(*counting, kProcesses);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kUnavailable); }));
  EXPECT_EQ(log_.Count(L"disk counters unavailable"), 1U);
}

// A log line about a task tells which session it is of.
TEST_F(DiskCountingTest, ItsTasksNameTheDiskCounters) {
  EXPECT_EQ(NamesOfItsTasks(),
            (std::vector<std::wstring>{L"disk counters start", L"disk counters network list",
                                       L"disk counters join", L"disk counters process list",
                                       L"disk counters update", L"disk counters last stop",
                                       L"disk counters stop"}));
}

// One second after the transfer a process with its PID is created: the rate that holds the
// transfer is not that process's.
TEST_F(DiskCountingTest, APidUsedAgainStartsAtZero) {
  constexpr std::uint64_t kFileTimePerSecond = 10'000'000;
  const ProcessKey before{.pid = kPid, .create_time = kSystemStart};
  const ProcessKey after{.pid = kPid, .create_time = kSystemStart + (2 * kFileTimePerSecond)};
  const auto counting = Make();
  Count(*counting, kProcesses);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  record_->sink(Read(), kClockStart + kFrequency);
  record_->Advance(4);
  ASSERT_TRUE(DrainUntil([this, before] {
    return updates_.back().table && updates_.back().table->RateOf(before).value_or(0) != 0;
  }));
  EXPECT_EQ(updates_.back().table->RateOf(after), 0U);
}

// The system's CounterSource over a fake session, whose trace delivers a read of a layout the
// decoder does not know, twice, then with `one_known` one it reads.
class DiskSourceTest : public DiskCountingTest {
 public:
  // `after` runs on the consumer thread once the events are delivered, before the trace ends.
  std::unique_ptr<CounterSource<etw::DiskEvent>> Source(std::function<void()> after = {},
                                                        bool one_known = true) {
    auto backend = std::make_unique<capture::test::FakeBackend>(calls_);
    trace_ = backend->manifest_source;  // Every session but the capture's kernel one opens it.
    trace_->DeliverAtStop([after = std::move(after), one_known](native::EtwEventSink& sink) {
      sink.OnEvent(ReadOf(1));
      sink.OnEvent(ReadOf(1));
      if (one_known) {
        sink.OnEvent(ReadOf(0));
      }
      if (after) {
        after();
      }
    });
    return MakeDiskCounterSource(workers_, std::move(backend));
  }
  // A read event of layout `version`; 0 is the one the decoder reads.
  [[nodiscard]] static native::EtwEvent ReadOf(std::uint8_t version) {
    constexpr std::uint16_t kReadId = 10;
    constexpr std::size_t kPayloadBytes = 48;
    static constexpr std::array<std::byte, kPayloadBytes> kPayload{};
    native::EtwEvent event;
    event.provider = etw::kKernelDiskProvider;
    event.id = kReadId;
    event.version = version;
    event.payload = kPayload;
    return event;
  }

  // What the source's callbacks got, on the consumer thread.
  struct Seen {
    int events = 0;
    std::vector<Error> ends;
  };
  Seen seen_;
  std::promise<Seen> delivered_;
  std::shared_ptr<capture::test::Calls> calls_ = std::make_shared<capture::test::Calls>();
  std::shared_ptr<capture::test::FakeSource> trace_;
};

TEST_F(DiskSourceTest, AnEventNotDecodedIsCountedAndTheNextOnesCount) {
  const auto source = Source([this] { delivered_.set_value(seen_); });
  const Result<std::unique_ptr<CounterRun>> run = source->Start(
      [this](const etw::DiskEvent& /*event*/, std::int64_t /*timestamp*/) { ++seen_.events; },
      [this](const Error& error) { seen_.ends.push_back(error); });
  ASSERT_TRUE(run.has_value());
  const std::uint64_t before = (*run)->Lost().value_or(0);
  trace_->Drain();
  std::future<Seen> result = delivered_.get_future();
  ASSERT_EQ(result.wait_for(kCountingBound), std::future_status::ready);
  const Seen at_end = result.get();
  EXPECT_EQ(at_end.events, 1);
  EXPECT_TRUE(at_end.ends.empty());
  EXPECT_EQ((*run)->Lost().value_or(0), before + 2);
  EXPECT_EQ((*run)->Undecoded(), std::nullopt) << "one was decoded";
}

// While none is decoded the counts say so instead of showing no activity, and count once one is.
TEST_F(DiskCountingTest, NothingDecodedIsUnavailableUntilAnEventIs) {
  const Error unknown = Error::Win32(13, L"mock layout");
  const auto counting = Make();
  Count(*counting, kProcesses);
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  {
    const std::scoped_lock lock(record_->mutex);
    record_->undecoded = unknown;
  }
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kUnavailable); }));
  EXPECT_EQ(updates_.back().error, unknown);
  {
    const std::scoped_lock lock(record_->mutex);
    record_->undecoded.reset();
  }
  ASSERT_TRUE(DrainUntil([this] { return LastIs(CounterStatus::kCounting); }));
  EXPECT_EQ(updates_.back().error, std::nullopt);
  EXPECT_EQ(log_.Count(L"unavailable: mock layout"), 1U);
}

TEST_F(DiskSourceTest, AnUnknownLayoutIsTheReasonNothingIsCounted) {
  const auto source = Source([this] { delivered_.set_value(seen_); }, false);
  const Result<std::unique_ptr<CounterRun>> run =
      source->Start([](const etw::DiskEvent& /*event*/, std::int64_t /*timestamp*/) {},
                    [](const Error& /*error*/) {});
  ASSERT_TRUE(run.has_value());
  EXPECT_EQ((*run)->Undecoded(), std::nullopt);
  trace_->Drain();
  ASSERT_EQ(delivered_.get_future().wait_for(kCountingBound), std::future_status::ready);
  EXPECT_EQ((*run)->Undecoded(), etw::DecodeKernelDisk(ReadOf(1)).error());
}

}  // namespace
}  // namespace qi::services::detail
