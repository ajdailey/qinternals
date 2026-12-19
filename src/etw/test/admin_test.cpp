// Admin lane: needs an elevated token. Real sessions: start, list, losses and stop; a consumer of
// Kernel-Network that receives this process's loopback traffic and whose Close ends its thread;
// CleanStale stopping a session planted for a process that is gone and keeping a running
// process's.

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/clean_stale.h"
#include "qi/etw/consumer.h"
#include "qi/etw/kernel_network.h"
#include "qi/etw/session.h"
#include "qi/etw/session_name.h"
#include "qi/native/etw_calls.h"
#include "qi/native/testing/loopback_sockets.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/suspended_child.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::etw {
namespace {

using std::chrono::milliseconds;

constexpr milliseconds kBound{30000};
constexpr milliseconds kPoll{50};
constexpr unsigned kHighShift = 32;  // A FILETIME's high word.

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
  session->Stop();
  EXPECT_TRUE(ListedBecomes(name, false));
}

TEST(EtwAdminTest, AConsumerReceivesLoopbackTrafficAndCloseEndsItsThread) {
  test_support::RecordingLogSink log;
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
  session->Stop();
  EXPECT_TRUE(ListedBecomes(name, false));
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

  test_support::RecordingLogSink log;
  CleanStale(log);
  EXPECT_TRUE(ListedBecomes(stale->name(), false));
  EXPECT_TRUE(Listed(live->name()));
  EXPECT_EQ(log.Count(L"stale session stopped: " + stale->name()), 1U);
  EXPECT_EQ(log.Count(L"WARN"), 0U);
  const std::wstring live_name = live->name();
  *live = native::EtwSession();
  EXPECT_TRUE(ListedBecomes(live_name, false));
}

}  // namespace
}  // namespace qi::etw
