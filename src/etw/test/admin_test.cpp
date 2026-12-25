// Admin lane: needs an elevated token. Real sessions: start, list, losses and stop; a consumer of
// Kernel-Network that receives this process's loopback traffic and whose Close ends its thread; a
// close with events queued, which drops them; CleanStale stopping real-time and system-logger
// sessions planted for a process that is gone and keeping a running process's and QInternals-Boot;
// the map-file rundown's System views, and two callers sharing one rundown.

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <semaphore>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/clean_stale.h"
#include "qi/etw/consumer.h"
#include "qi/etw/kernel_network.h"
#include "qi/etw/map_file_rundown.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/etw/session_name.h"
#include "qi/native/etw_calls.h"
#include "qi/native/testing/loopback_sockets.h"
#include "qi/native/text.h"
#include "qi/native/windows_build.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/rundown_report.h"
#include "qi/test_support/suspended_child.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::etw {
namespace {

using std::chrono::milliseconds;

constexpr milliseconds kBound{30000};
constexpr milliseconds kPoll{50};
constexpr unsigned kHighShift = 32;              // A FILETIME's high word.
constexpr std::uint32_t kMeasuredBuild = 26300;  // The build P4c measured System's views on.

[[nodiscard]] bool Listed(const std::wstring& name) {
  const Result<std::vector<std::wstring>> names = native::ListSessionNames();
  EXPECT_TRUE(names.has_value());
  return names && std::ranges::find(*names, name) != names->end();
}

// Polls until `name` is listed as `listed`, or the bound passes.
[[nodiscard]] bool ListedBecomes(const std::wstring& name, bool listed) {
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (Listed(name) != listed && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kPoll);
  }
  return Listed(name) == listed;
}

// The key of `process`, read while its handle is open.
[[nodiscard]] ProcessKey KeyOf(HANDLE process, std::uint32_t pid) {
  FILETIME created{};
  FILETIME exited{};
  FILETIME kernel{};
  FILETIME user{};
  EXPECT_NE(GetProcessTimes(process, &created, &exited, &kernel, &user), FALSE);
  return {
      .pid = pid,
      .create_time = (std::uint64_t{created.dwHighDateTime} << kHighShift) | created.dwLowDateTime};
}

// Counts the Kernel-Network events of this process.
class CountingSink final : public native::EtwEventSink {
 public:
  void OnEvent(const native::EtwEvent& event) noexcept override {
    if (event.provider == kKernelNetworkProvider && event.pid == GetCurrentProcessId()) {
      events_.fetch_add(1);
    }
  }
  [[nodiscard]] std::uint64_t events() const noexcept { return events_.load(); }

 private:
  std::atomic<std::uint64_t> events_{0};
};

TEST(EtwAdminTest, ASessionStartsListsAndStops) {
  const Result<ProcessKey> self = ThisProcessKey();
  ASSERT_TRUE(self.has_value());
  Result<Session> session = Session::Start({.kind = L"admintest"}, *self);
  ASSERT_TRUE(session.has_value()) << session.error().ToString();
  EXPECT_EQ(session->name(), SessionName(L"admintest", *self));
  EXPECT_TRUE(Listed(session->name()));
  const Result<native::EtwLosses> losses = session->Losses();
  ASSERT_TRUE(losses.has_value());
  EXPECT_EQ(losses->events_lost, 0U);
  const std::wstring name = session->name();
  const Result<native::EtwLosses> stopped = session->Stop();
  ASSERT_TRUE(stopped.has_value()) << stopped.error().ToString();
  EXPECT_EQ(stopped->events_lost, 0U);
  EXPECT_TRUE(ListedBecomes(name, false));
}

// A session stopped by name reads as no longer running when its owner stops it.
TEST(EtwAdminTest, AStopAfterAStopByNameReadsAsNotRunning) {
  const Result<ProcessKey> self = ThisProcessKey();
  ASSERT_TRUE(self.has_value());
  Result<Session> session = Session::Start({.kind = L"admintest"}, *self);
  ASSERT_TRUE(session.has_value()) << session.error().ToString();
  ASSERT_TRUE(native::StopSessionByName(session->name()).has_value());
  const Result<native::EtwLosses> stopped = session->Stop();
  ASSERT_FALSE(stopped.has_value());
  EXPECT_EQ(stopped.error().code(), static_cast<std::uint32_t>(ERROR_WMI_INSTANCE_NOT_FOUND));
  EXPECT_FALSE(session->IsOpen());
}

TEST(EtwAdminTest, AConsumerReceivesLoopbackTrafficAndCloseEndsItsThread) {
  test_support::RecordingLogSink log(true);
  workers::Workers workers({}, log);
  const Result<ProcessKey> self = ThisProcessKey();
  ASSERT_TRUE(self.has_value());
  const SessionSpec spec = KernelNetworkSession();
  Result<Session> session = Session::Start(spec, *self);
  ASSERT_TRUE(session.has_value()) << session.error().ToString();
  auto sink = std::make_shared<CountingSink>();
  Result<std::shared_ptr<TraceSource>> source = OpenRealTimeSource(session->name(), sink);
  ASSERT_TRUE(source.has_value()) << source.error().ToString();
  Result<Consumer> consumer =
      Consumer::Start(workers, spec.kind, *std::move(source), [](const Error& /*error*/) {});
  ASSERT_TRUE(consumer.has_value());
  ASSERT_TRUE(session->EnableProviders().has_value());

  Result<native::testing::LoopbackSocket> receiver =
      native::testing::LoopbackSocket::BindUdp(false);
  Result<native::testing::LoopbackSocket> sender = native::testing::LoopbackSocket::BindUdp(false);
  ASSERT_TRUE(receiver.has_value() && sender.has_value());
  const std::vector<std::byte> datagram(100, std::byte{1});
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (sink->events() == 0 && std::chrono::steady_clock::now() < deadline) {
    ASSERT_TRUE(sender->SendTo(*receiver, datagram).has_value());
    ASSERT_TRUE(receiver->ReceiveFrom(datagram.size()).has_value());
    std::this_thread::sleep_for(kPoll);
  }
  EXPECT_GT(sink->events(), 0U);

  consumer->Close();
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  const std::wstring name = session->name();
  EXPECT_TRUE(session->Stop().has_value());
  EXPECT_TRUE(ListedBecomes(name, false));
  workers.Shutdown(workers::Trigger::kRunEnd);
}

// Counts its events; the first waits for Release.
class HeldSink final : public native::EtwEventSink {
 public:
  void OnEvent(const native::EtwEvent& /*event*/) noexcept override {
    if (events_.fetch_add(1) == 0) {
      static_cast<void>(released_.try_acquire_for(kBound));
    }
  }
  void Release() { released_.release(); }
  [[nodiscard]] int events() const noexcept { return events_.load(); }

 private:
  std::atomic<int> events_{0};
  std::binary_semaphore released_{0};
};

// The stopped session's buffers are the consumer's to read when the close comes.
TEST(EtwAdminTest, ACloseDropsTheEventsStillQueued) {
  constexpr int kDatagrams = 200;
  test_support::RecordingLogSink log(true);
  workers::Workers workers({}, log);
  const Result<ProcessKey> self = ThisProcessKey();
  ASSERT_TRUE(self.has_value());
  const SessionSpec spec = KernelNetworkSession();
  Result<Session> session = Session::Start(spec, *self);
  ASSERT_TRUE(session.has_value()) << session.error().ToString();
  const auto sink = std::make_shared<HeldSink>();
  Result<std::shared_ptr<TraceSource>> source = OpenRealTimeSource(session->name(), sink);
  ASSERT_TRUE(source.has_value()) << source.error().ToString();
  Result<Consumer> consumer =
      Consumer::Start(workers, spec.kind, *std::move(source), [](const Error& /*error*/) {});
  ASSERT_TRUE(consumer.has_value());
  ASSERT_TRUE(session->EnableProviders().has_value());
  Result<native::testing::LoopbackSocket> receiver =
      native::testing::LoopbackSocket::BindUdp(false);
  Result<native::testing::LoopbackSocket> sender = native::testing::LoopbackSocket::BindUdp(false);
  ASSERT_TRUE(receiver.has_value() && sender.has_value());
  const std::vector<std::byte> datagram(100, std::byte{1});
  const auto exchange = [&] {
    ASSERT_TRUE(sender->SendTo(*receiver, datagram).has_value());
    ASSERT_TRUE(receiver->ReceiveFrom(datagram.size()).has_value());
  };
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (sink->events() == 0 && std::chrono::steady_clock::now() < deadline) {
    exchange();
    std::this_thread::sleep_for(kPoll);
  }
  ASSERT_EQ(sink->events(), 1) << "held in its first event";
  for (int i = 0; i < kDatagrams; ++i) {
    exchange();
  }
  EXPECT_TRUE(session->Stop().has_value());
  consumer->Close();
  sink->Release();
  EXPECT_TRUE(consumer->WaitEnded(kBound));
  EXPECT_EQ(sink->events(), 1);
  EXPECT_FALSE(consumer->Drained());
  workers.Shutdown(workers::Trigger::kRunEnd);
}

TEST(EtwAdminTest, CleanStaleStopsAGoneOwnersSessionAndKeepsARunningOnes) {
  test_support::SuspendedChild gone;
  test_support::SuspendedChild running;
  ASSERT_TRUE(gone.started() && running.started());
  const ProcessKey gone_key = KeyOf(gone.process(), gone.id());
  const ProcessKey running_key = KeyOf(running.process(), running.id());
  gone.End();  // Terminated and both handles closed: its key no longer exists.

  Result<native::EtwSession> stale =
      native::StartRealTimeSession(SessionName(L"network", gone_key));
  ASSERT_TRUE(stale.has_value()) << stale.error().ToString();
  Result<native::EtwSession> live =
      native::StartRealTimeSession(SessionName(L"network", running_key));
  ASSERT_TRUE(live.has_value()) << live.error().ToString();

  test_support::RecordingLogSink log(true);
  CleanStale(log);
  EXPECT_TRUE(ListedBecomes(stale->name(), false));
  EXPECT_TRUE(Listed(live->name()));
  EXPECT_EQ(log.Count(L"stale session stopped: " + stale->name()), 1U);
  EXPECT_EQ(log.Count(L"WARN"), 0U);
  const std::wstring live_name = live->name();
  *live = native::EtwSession();
  EXPECT_TRUE(ListedBecomes(live_name, false));
}

TEST(EtwAdminTest, CleanStaleTreatsSystemLoggerSessionsAlikeAndKeepsTheBootSession) {
  test_support::SuspendedChild gone;
  test_support::SuspendedChild running;
  ASSERT_TRUE(gone.started() && running.started());
  const ProcessKey gone_key = KeyOf(gone.process(), gone.id());
  const ProcessKey running_key = KeyOf(running.process(), running.id());
  gone.End();
  const native::EtwSessionSettings kernel{.mode = native::EtwLoggerMode::kSystemLogger,
                                          .buffer_kib = 0,
                                          .minimum_buffers = 0,
                                          .maximum_buffers = 0,
                                          .flush_seconds = 0,
                                          .classic_flags = 1};  // EVENT_TRACE_FLAG_PROCESS
  Result<native::EtwSession> stale = native::StartSession(SessionName(L"kernel", gone_key), kernel);
  ASSERT_TRUE(stale.has_value()) << stale.error().ToString();
  Result<native::EtwSession> live =
      native::StartSession(SessionName(L"kernel", running_key), kernel);
  ASSERT_TRUE(live.has_value()) << live.error().ToString();
  // A boot session of this name may already run (armed by an earlier capture): it stays either way.
  Result<native::EtwSession> boot = native::StartRealTimeSession(L"QInternals-Boot");

  test_support::RecordingLogSink log(true);
  CleanStale(log);
  EXPECT_TRUE(ListedBecomes(stale->name(), false));
  EXPECT_TRUE(Listed(live->name()));
  EXPECT_TRUE(Listed(L"QInternals-Boot"));
  EXPECT_EQ(log.Count(L"WARN"), 0U);
  const std::wstring live_name = live->name();
  *live = native::EtwSession();
  EXPECT_TRUE(ListedBecomes(live_name, false));
  if (boot) {
    *boot = native::EtwSession();
  }
}

// Expected on every build: System32's ntdll.dll. 26300 names two more (P4c): System32's vertdll.dll
// and the 32-bit ntdll.dll under SysWOW64. The report is printed on success too.
TEST(EtwAdminTest, TheMapFileRundownListsSystemsNamedViews) {
  test_support::RecordingLogSink log(true);
  workers::Workers workers({}, log);
  const MapFileRundown::Run run = MakeMapFileRundownRun(workers, log, MakeSystemSessionBackend());
  const Result<RundownViews> rundown = run(std::stop_token());
  ASSERT_TRUE(rundown.has_value()) << rundown.error().ToString();
  test_support::PrintRundownReport(*rundown, 4);
  EXPECT_TRUE(rundown->counts.Complete()) << test_support::RundownReport(*rundown, 4);
  std::vector<std::wstring> named;
  for (const MappedView& view : rundown->views) {
    if (view.pid == 4 && !view.nt_path.empty()) {
      named.push_back(view.nt_path);
    }
  }
  RecordProperty("system_named_views", static_cast<int>(named.size()));
  ASSERT_FALSE(named.empty()) << test_support::RundownReport(*rundown, 4);
  const auto has = [&named](std::wstring_view tail) {
    return std::ranges::any_of(named, [tail](const std::wstring& path) {
      return path.size() >= tail.size() &&
             native::EqualsIgnoringCase(std::wstring_view(path).substr(path.size() - tail.size()),
                                        tail);
    });
  };
  EXPECT_TRUE(has(L"\\System32\\ntdll.dll")) << test_support::RundownReport(*rundown, 4);
  const Result<native::WindowsBuild> build = native::QueryWindowsBuild();
  ASSERT_TRUE(build.has_value());
  if (build->build == kMeasuredBuild) {
    EXPECT_TRUE(has(L"\\System32\\vertdll.dll"));
    EXPECT_TRUE(has(L"\\SysWOW64\\ntdll.dll"));
  }
  workers.Shutdown(workers::Trigger::kRunEnd);
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  const Result<ProcessKey> self = ThisProcessKey();
  ASSERT_TRUE(self.has_value());
  EXPECT_FALSE(Listed(SessionName(L"rundown", *self)));
}

TEST(EtwAdminTest, TwoCallersShareOneRundown) {
  test_support::RecordingLogSink log(true);
  workers::Workers workers({}, log);
  std::atomic<int> runs{0};
  std::atomic<bool> go{false};
  const MapFileRundown::Run run = MakeMapFileRundownRun(workers, log, MakeSystemSessionBackend());
  MapFileRundown rundown([&](const std::stop_token& stop) {
    runs.fetch_add(1);
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (!go.load() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(kPoll);
    }
    return run(stop);
  });
  std::atomic<std::size_t> first{0};
  std::atomic<std::size_t> second{0};
  const auto caller = [&rundown](std::atomic<std::size_t>& out) {
    return [&rundown, &out](const std::stop_token& stop) {
      const Result<RundownViews> shared = rundown.Views(stop);
      out.store(shared ? shared->views.size() + 1 : 1);
    };
  };
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"first rundown", caller(first)));
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (runs.load() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kPoll);
  }
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"second rundown", caller(second)));
  while (rundown.waiting() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kPoll);
  }
  EXPECT_EQ(rundown.waiting(), 1U);
  go.store(true);
  while ((first.load() == 0 || second.load() == 0) && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kPoll);
  }
  EXPECT_EQ(runs.load(), 1);
  EXPECT_GT(first.load(), 1U);
  EXPECT_EQ(first.load(), second.load());
  workers.Shutdown(workers::Trigger::kRunEnd);
}

}  // namespace
}  // namespace qi::etw
