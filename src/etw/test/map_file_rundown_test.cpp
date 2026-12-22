// The map-file rundown without a system session: the collector names each MapFileDCStart view by
// the name event of its file key and counts payloads it cannot read; MapFileRundown runs one
// rundown at a time, a caller arriving during a run shares its result, a later caller starts a new
// one unless the last result is within its reuse period and the cap, and a waiting caller's stop
// ends its wait; the run over a fake backend names the views it delivers, and a consumer that fails
// ends the run with its error, at once before the first event and after the drain past it.

#include "qi/etw/map_file_rundown.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/consumer.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/native/etw_calls.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::etw {
namespace {

constexpr std::chrono::seconds kBound{5};
constexpr std::uint32_t kErrorCancelled = 1223;
constexpr std::uint64_t kNamedKey = 0xA030;
constexpr std::uint64_t kNamelessKey = 0xA040;
constexpr std::uint64_t kLowBase = 0x7FFE0000;
constexpr std::uint64_t kHighBase = 0x7FFF0000;
constexpr std::uint64_t kOtherBase = 0x1000;

constexpr std::uint64_t kViewSize = 0x10000;
constexpr std::size_t kFailed = 99;  // A result size no run gives.
constexpr std::size_t kCharBytes = 2;
constexpr unsigned kByteBits = 8;
constexpr std::uint64_t kLowByte = 0xFF;

// `value` as `Size` little-endian bytes.
template <std::size_t Size>
void Append(std::vector<std::byte>& bytes, std::uint64_t value) {
  for (std::size_t i = 0; i < Size; ++i) {
    bytes.push_back(static_cast<std::byte>((value >> (kByteBits * i)) & kLowByte));
  }
}

struct View {
  std::uint64_t base;
  std::uint64_t key;
};

// A view of System (PID 4).
[[nodiscard]] std::vector<std::byte> MapPayload(const View& view) {
  std::vector<std::byte> bytes;
  for (const std::uint64_t value :
       {view.base, view.key, std::uint64_t{0}, kViewSize, std::uint64_t{0}}) {
    Append<sizeof(std::uint64_t)>(bytes, value);
  }
  Append<sizeof(std::uint32_t)>(bytes, 4);
  return bytes;
}

[[nodiscard]] std::vector<std::byte> NamePayload(std::uint64_t key, std::wstring_view name) {
  std::vector<std::byte> bytes;
  Append<sizeof(std::uint64_t)>(bytes, key);
  for (const wchar_t c : name) {
    Append<kCharBytes>(bytes, static_cast<std::uint16_t>(c));
  }
  Append<kCharBytes>(bytes, 0);
  return bytes;
}

[[nodiscard]] native::EtwEvent FileIo(std::uint8_t opcode, const std::vector<std::byte>& payload) {
  native::EtwEvent event;
  event.provider = kFileIoClass;
  event.opcode = opcode;
  event.payload = payload;
  return event;
}

TEST(RundownCollectorTest, ViewsAreNamedByTheirFileKeysNameEvent) {
  RundownCollector collector;
  const std::vector<std::byte> named = MapPayload({.base = kLowBase, .key = kNamedKey});
  const std::vector<std::byte> nameless = MapPayload({.base = kHighBase, .key = kNamelessKey});
  const std::vector<std::byte> later_map = MapPayload({.base = kOtherBase, .key = kNamedKey});
  const std::vector<std::byte> name = NamePayload(kNamedKey, L"\\Device\\HarddiskVolume9\\v.dll");
  const std::vector<std::byte> cut(sizeof(std::uint64_t) - 1);  // Neither event reads.
  collector.Add(FileIo(file_io::kMapFileRundownStart, named));
  collector.Add(FileIo(file_io::kMapFileRundownStart, nameless));
  collector.Add(FileIo(file_io::kMapFile, later_map));            // Not the rundown's.
  collector.Add(FileIo(file_io::kMapFileRundownEnd, later_map));  // Not the start's.
  collector.Add(FileIo(file_io::kFileRundown, name));
  collector.Add(FileIo(file_io::kMapFileRundownStart, cut));
  collector.Add(FileIo(file_io::kName, cut));
  native::EtwEvent other = FileIo(file_io::kMapFileRundownStart, named);
  other.provider = kProcessClass;
  collector.Add(other);

  const std::vector<MappedView> views = collector.Views();
  ASSERT_EQ(views.size(), 2U);
  EXPECT_EQ(views.at(0), (MappedView{.pid = 4,
                                     .base = kLowBase,
                                     .size = kViewSize,
                                     .nt_path = L"\\Device\\HarddiskVolume9\\v.dll"}));
  EXPECT_TRUE(views.at(1).nt_path.empty());
  EXPECT_EQ(collector.failures(), 2U);
}

// A run that blocks until released and returns one view per run so far.
struct HeldRun {
  std::mutex mutex;
  std::condition_variable changed;
  bool released = false;
  int runs = 0;

  [[nodiscard]] MapFileRundown::Run Function() {
    return [this](const std::stop_token& /*stop*/) -> Result<std::vector<MappedView>> {
      std::unique_lock lock(mutex);
      const int run = ++runs;
      changed.notify_all();
      changed.wait(lock, [this] { return released; });
      return std::vector<MappedView>(static_cast<std::size_t>(run));
    };
  }
  void WaitRunning(int count) {
    std::unique_lock lock(mutex);
    changed.wait_for(lock, kBound, [this, count] { return runs >= count; });
  }
  void Release() {
    const std::scoped_lock lock(mutex);
    released = true;
    changed.notify_all();
  }
};

void WaitForWaiter(MapFileRundown& rundown) {
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (rundown.waiting() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_EQ(rundown.waiting(), 1U);
}

TEST(MapFileRundownTest, ACallerDuringARunSharesItAndALaterOneStartsAnother) {
  test_support::RecordingLogSink log;
  HeldRun held;
  MapFileRundown rundown(held.Function());
  std::atomic<std::size_t> first{0};
  std::atomic<std::size_t> second{0};
  {
    workers::Workers workers({}, log);
    static_cast<void>(workers.Submit(workers::Pool::kIo, L"first", [&](const std::stop_token& s) {
      const Result<std::vector<MappedView>> views = rundown.Views(s);
      first.store(views ? views->size() : kFailed);
    }));
    held.WaitRunning(1);
    static_cast<void>(workers.Submit(workers::Pool::kIo, L"second", [&](const std::stop_token& s) {
      const Result<std::vector<MappedView>> views = rundown.Views(s);
      second.store(views ? views->size() : kFailed);
    }));
    WaitForWaiter(rundown);
    held.Release();
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while ((first.load() == 0 || second.load() == 0) &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    workers.Shutdown(workers::Trigger::kRunEnd);
  }
  EXPECT_EQ(first.load(), 1U);
  EXPECT_EQ(second.load(), 1U);
  EXPECT_EQ(held.runs, 1);
  const Result<std::vector<MappedView>> later = rundown.Views(std::stop_token());
  ASSERT_TRUE(later.has_value());
  EXPECT_EQ(later->size(), 2U);
  EXPECT_EQ(held.runs, 2);
}

TEST(MapFileRundownTest, AWaitingCallersStopEndsItsWait) {
  test_support::RecordingLogSink log;
  HeldRun held;
  MapFileRundown rundown(held.Function());
  workers::Workers workers({}, log);
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"runner", [&](const std::stop_token& s) {
    const Result<std::vector<MappedView>> views = rundown.Views(s);
    EXPECT_TRUE(views.has_value());
  }));
  held.WaitRunning(1);
  std::stop_source stop;
  std::atomic<std::uint32_t> code{0};
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"waiter", [&](const std::stop_token&) {
    const Result<std::vector<MappedView>> views = rundown.Views(stop.get_token());
    code.store(views ? 0U : views.error().code());
  }));
  WaitForWaiter(rundown);
  stop.request_stop();
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (code.load() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(code.load(), kErrorCancelled);
  held.Release();
  workers.Shutdown(workers::Trigger::kRunEnd);
}

[[nodiscard]] std::size_t SizeOf(const Result<std::vector<MappedView>>& views) {
  return views ? views->size() : kFailed;
}

// A clock the test moves.
struct TestClock {
  std::chrono::steady_clock::time_point now{};

  [[nodiscard]] MapFileRundown::Clock Function() {
    return [this] { return now; };
  }
};

// A result is reused within the caller's period and the cap, and discarded after.
TEST(MapFileRundownTest, TwoCallsWithinThePeriodStartOneRundown) {
  int runs = 0;
  TestClock clock;
  MapFileRundown rundown(
      [&runs](const std::stop_token& /*stop*/) -> Result<std::vector<MappedView>> {
        ++runs;
        return std::vector<MappedView>(static_cast<std::size_t>(runs));
      },
      clock.Function());
  constexpr std::chrono::seconds kPeriod{5};
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), kPeriod)), 1U);
  clock.now += kPeriod - std::chrono::seconds{1};
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), kPeriod)), 1U);
  EXPECT_EQ(runs, 1);
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token())), 2U) << "no reuse asked";
  clock.now += kPeriod;
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), kPeriod)), 3U) << "too old";
  clock.now += std::chrono::seconds{1};
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), std::chrono::hours{1})), 3U);
  clock.now += kMaxRundownReuse;
  EXPECT_EQ(SizeOf(rundown.Views(std::stop_token(), std::chrono::hours{1})), 4U) << "past the cap";
  EXPECT_EQ(runs, 4);
}

// A source that delivers `events` to its sink, then returns once its session stops; or returns
// `fails_with` at once.
// When the fake consumer fails.
enum class Fails : std::uint8_t { kBeforeEvents, kAfterEvents };

class RundownSource final : public TraceSource {
 public:
  RundownSource(std::shared_ptr<native::EtwEventSink> sink, std::vector<native::EtwEvent> events,
                std::optional<Error> fails_with, Fails fails)
      : sink_(std::move(sink)),
        events_(std::move(events)),
        fails_with_(std::move(fails_with)),
        fails_(fails) {}

  Result<void> Process() override {
    if (fails_with_ && fails_ == Fails::kBeforeEvents) {
      return std::unexpected(*fails_with_);
    }
    for (const native::EtwEvent& event : events_) {
      sink_->OnEvent(event);
    }
    std::unique_lock lock(mutex_);
    if (fails_with_) {
      // Fails once the run has seen the first event and stopped the session.
      changed_.wait(lock, [this] { return ended_; });
      return std::unexpected(*fails_with_);
    }
    changed_.wait(lock, [this] { return ended_; });
    return {};
  }
  void Close() noexcept override { End(); }
  void End() noexcept {
    const std::scoped_lock lock(mutex_);
    ended_ = true;
    changed_.notify_all();
  }

 private:
  std::shared_ptr<native::EtwEventSink> sink_;
  std::vector<native::EtwEvent> events_;
  std::optional<Error> fails_with_;
  Fails fails_;
  std::mutex mutex_;
  std::condition_variable changed_;
  bool ended_ = false;
};

// What the fake backend did.
struct BackendCalls {
  std::atomic<int> starts{0};
  std::atomic<int> stops{0};
};

class RundownSession final : public TraceSession {
 public:
  RundownSession(std::shared_ptr<BackendCalls> calls, std::vector<native::EtwEvent> events,
                 std::optional<Error> fails_with, Fails fails)
      : calls_(std::move(calls)),
        events_(std::move(events)),
        fails_with_(std::move(fails_with)),
        fails_(fails) {}

  Result<std::shared_ptr<TraceSource>> Open(std::shared_ptr<native::EtwEventSink> sink) override {
    source_ = std::make_shared<RundownSource>(std::move(sink), events_, fails_with_, fails_);
    return std::shared_ptr<TraceSource>(source_);
  }
  Result<void> EnableProviders() override { return {}; }
  Result<native::EtwLosses> Losses() override { return native::EtwLosses{}; }
  void Stop() noexcept override {
    calls_->stops.fetch_add(1);
    if (source_) {
      source_->End();
    }
  }

 private:
  std::shared_ptr<BackendCalls> calls_;
  std::vector<native::EtwEvent> events_;
  std::optional<Error> fails_with_;
  Fails fails_;
  std::shared_ptr<RundownSource> source_;
};

class RundownBackend final : public SessionBackend {
 public:
  RundownBackend(std::shared_ptr<BackendCalls> calls, std::vector<native::EtwEvent> events,
                 std::optional<Error> fails_with = std::nullopt, Fails fails = Fails::kBeforeEvents)
      : calls_(std::move(calls)),
        events_(std::move(events)),
        fails_with_(std::move(fails_with)),
        fails_(fails) {}

  bool Elevated() override { return true; }
  Result<std::unique_ptr<TraceSession>> Start(const SessionSpec& /*spec*/) override {
    calls_->starts.fetch_add(1);
    return std::make_unique<RundownSession>(calls_, events_, fails_with_, fails_);
  }
  Result<void> StopByName(const SessionSpec& /*spec*/) override { return {}; }

 private:
  std::shared_ptr<BackendCalls> calls_;
  std::vector<native::EtwEvent> events_;
  std::optional<Error> fails_with_;
  Fails fails_;
};

TEST(MapFileRundownTest, TheRunNamesTheViewsTheSessionDelivers) {
  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  auto calls = std::make_shared<BackendCalls>();
  const std::vector<std::byte> map = MapPayload({.base = kLowBase, .key = kNamedKey});
  const std::vector<std::byte> name = NamePayload(kNamedKey, L"\\Device\\HarddiskVolume9\\v.dll");
  const MapFileRundown::Run run = MakeMapFileRundownRun(
      workers, log,
      std::make_unique<RundownBackend>(
          calls, std::vector<native::EtwEvent>{FileIo(file_io::kMapFileRundownStart, map),
                                               FileIo(file_io::kFileRundown, name)}));
  const Result<std::vector<MappedView>> views = run(std::stop_token());
  ASSERT_TRUE(views.has_value()) << views.error().ToString();
  ASSERT_EQ(views->size(), 1U);
  EXPECT_EQ(views->front().nt_path, L"\\Device\\HarddiskVolume9\\v.dll");
  EXPECT_EQ(calls->starts.load(), 1);
  EXPECT_EQ(calls->stops.load(), 1);
  workers.Shutdown(workers::Trigger::kRunEnd);
  EXPECT_EQ(log.Count(L"WARN"), 0U);
}

// A consumer that ends with an error before any event ends the run at once with that error.
TEST(MapFileRundownTest, AConsumerThatFailsEndsTheRunWithItsError) {
  constexpr std::uint32_t kErrorBadLength = 24;
  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  auto calls = std::make_shared<BackendCalls>();
  const MapFileRundown::Run run = MakeMapFileRundownRun(
      workers, log,
      std::make_unique<RundownBackend>(calls, std::vector<native::EtwEvent>{},
                                       Error::Win32(kErrorBadLength, L"ProcessTrace")));
  const auto before = std::chrono::steady_clock::now();
  const Result<std::vector<MappedView>> views = run(std::stop_token());
  EXPECT_LT(std::chrono::steady_clock::now() - before, kBound) << "not the 10 s bound";
  ASSERT_FALSE(views.has_value());
  EXPECT_EQ(views.error().code(), kErrorBadLength);
  EXPECT_EQ(calls->stops.load(), 1);
  workers.Shutdown(workers::Trigger::kRunEnd);
}

// A consumer that fails after the first event fails the run: no partial views, and nothing kept
// for a later caller.
TEST(MapFileRundownTest, AConsumerThatFailsAfterTheFirstEventFailsTheRun) {
  constexpr std::uint32_t kErrorBadLength = 24;
  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  auto calls = std::make_shared<BackendCalls>();
  const std::vector<std::byte> map = MapPayload({.base = kLowBase, .key = kNamedKey});
  MapFileRundown rundown(MakeMapFileRundownRun(
      workers, log,
      std::make_unique<RundownBackend>(
          calls, std::vector<native::EtwEvent>{FileIo(file_io::kMapFileRundownStart, map)},
          Error::Win32(kErrorBadLength, L"ProcessTrace"), Fails::kAfterEvents)));
  const Result<std::vector<MappedView>> views = rundown.Views(std::stop_token(), kMaxRundownReuse);
  ASSERT_FALSE(views.has_value());
  EXPECT_EQ(views.error().code(), kErrorBadLength);
  EXPECT_FALSE(rundown.Views(std::stop_token(), kMaxRundownReuse).has_value());
  EXPECT_EQ(calls->starts.load(), 2) << "a failed run is not reused";
  workers.Shutdown(workers::Trigger::kRunEnd);
}

}  // namespace
}  // namespace qi::etw
