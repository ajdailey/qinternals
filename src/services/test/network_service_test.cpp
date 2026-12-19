// The NetworkService on Workers with a ManualDispatcher and this system's sources: Take lists this
// process's loopback listener, busy, with the busy count back to 0; the watch delivers until
// stopped, and a snapshot read across a stop reaches no later watch; Arrange; Resolve answers a
// loopback address without a lookup. No request leaves the computer.

#include "qi/services/network_service.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "network_service_detail.h"
#include "qi/common/expected.h"
#include "qi/native/probes.h"
#include "qi/native/testing/loopback_sockets.h"
#include "qi/services/busy.h"
#include "qi/snapshot/endpoint_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using std::chrono::milliseconds;
using Snapshot = std::shared_ptr<const snapshot::EndpointSnapshot>;

constexpr milliseconds kBound{60000};
constexpr milliseconds kPoll{100};
constexpr milliseconds kInterval{50};
constexpr milliseconds kSeveralIntervals{300};
constexpr std::chrono::hours kNoTick{1};  // A watch interval no test reaches.
constexpr std::uint64_t kGeneration = 12;
constexpr std::uint32_t kErrorTimeout = 1460;  // ERROR_TIMEOUT

class NetworkServiceTest : public ::testing::Test {
 protected:
  void SetUp() override {
    report_ = native::RunProbes();
    service_ = MakeNetworkService(
        {.workers = &workers_, .dispatcher = &dispatcher_, .log = &log_, .report = &report_});
  }
  void TearDown() override { workers_.Shutdown(workers::Trigger::kRunEnd); }

  void DrainUntil(const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (!done() && std::chrono::steady_clock::now() < deadline) {
      if (dispatcher_.WaitForPost(kPoll)) {
        static_cast<void>(dispatcher_.Drain());
      }
    }
  }

  void DrainFor(milliseconds duration) {
    const auto until = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < until) {
      if (dispatcher_.WaitForPost(milliseconds(1))) {
        static_cast<void>(dispatcher_.Drain());
      }
    }
  }

  [[nodiscard]] Result<Snapshot> Take() {
    auto result = std::make_shared<Result<Snapshot>>(
        std::unexpected(Error::Win32(kErrorTimeout, L"no completion")));
    auto completed = std::make_shared<bool>(false);
    const Ticket ticket =
        service_->Take(kGeneration, ActivityCounts::Enter(counts_, 0, Busy::kBusy),
                       [result, completed](std::uint64_t generation, Result<Snapshot> done) {
                         EXPECT_EQ(generation, kGeneration);
                         *result = std::move(done);
                         *completed = true;
                       });
    EXPECT_EQ(counts_->busy(), 1U);
    DrainUntil([completed] { return *completed; });
    return *result;
  }

  [[nodiscard]] NetworkService& service() { return *service_; }
  // A second service over `snapshotter`; it stays until TearDown's shutdown has joined.
  [[nodiscard]] NetworkService& ServiceOver(
      std::shared_ptr<snapshot::EndpointSnapshotter> snapshotter) {
    other_ = detail::MakeNetworkService(
        {.workers = &workers_, .dispatcher = &dispatcher_, .log = &log_, .report = &report_},
        std::move(snapshotter));
    return *other_;
  }
  [[nodiscard]] std::size_t busy() const { return counts_->busy(); }

 private:
  test_support::RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  test_support::ManualDispatcher dispatcher_;
  native::ProbeReport report_;
  std::unique_ptr<NetworkService> service_;
  std::unique_ptr<NetworkService> other_;
  std::shared_ptr<ActivityCounts> counts_ = std::make_shared<ActivityCounts>(1);
};

[[nodiscard]] bool HasOwnListener(const snapshot::EndpointSnapshot& snapshot, std::uint16_t port) {
  return std::ranges::any_of(snapshot.rows, [port](const snapshot::EndpointRow& row) {
    return row.pid == GetCurrentProcessId() && row.local_port == port &&
           row.state == snapshot::TcpState::kListen;
  });
}

TEST_F(NetworkServiceTest, TakeListsThisProcesssListenerWithItsOwner) {
  Result<native::testing::LoopbackSocket> listener = native::testing::LoopbackSocket::Listen(false);
  ASSERT_TRUE(listener) << listener.error().ToString();
  const Result<Snapshot> taken = Take();
  ASSERT_TRUE(taken) << taken.error().ToString();
  EXPECT_EQ(busy(), 0U);
  ASSERT_TRUE(HasOwnListener(**taken, listener->port()));
  const auto row =
      std::ranges::find_if((*taken)->rows, [&listener](const snapshot::EndpointRow& r) {
        return r.pid == GetCurrentProcessId() && r.local_port == listener->port();
      });
  ASSERT_NE(row, (*taken)->rows.end());
  EXPECT_TRUE(row->owner);
  EXPECT_FALSE(row->process_name.empty());
  EXPECT_TRUE(std::ranges::is_sorted(
      (*taken)->rows, {}, [](const snapshot::EndpointRow& r) { return snapshot::IdOf(r); }));
}

TEST_F(NetworkServiceTest, TheWatchDeliversUntilStopped) {
  int deliveries = 0;
  std::uint64_t last = 0;
  service().Watch(kInterval, kGeneration,
                  [&deliveries, &last](std::uint64_t generation, const Snapshot& snapshot) {
                    EXPECT_EQ(generation, kGeneration);
                    EXPECT_GT(snapshot->sequence, last);
                    last = snapshot->sequence;
                    ++deliveries;
                  });
  DrainUntil([&deliveries] { return deliveries >= 2; });
  EXPECT_GE(deliveries, 2);
  service().StopWatching();
  const int stopped_at = deliveries;
  DrainFor(kSeveralIntervals);
  EXPECT_EQ(deliveries, stopped_at);
}

// Empty tables; the first Read waits until Release.
class GatedSource final : public snapshot::EndpointSource {
 public:
  [[nodiscard]] Result<native::EndpointTable> Read(native::EndpointFamily /*family*/) override {
    std::unique_lock lock(mutex_);
    if (reads_++ == 0) {
      entered_ = true;
      changed_.notify_all();
      changed_.wait(lock, [this] { return released_; });
    }
    return native::EndpointTable{};
  }
  [[nodiscard]] Result<native::OwnerModule> Owner(const native::EndpointEntry& /*entry*/) override {
    return native::OwnerModule{};
  }
  [[nodiscard]] Result<std::wstring> PortName(std::uint16_t /*port*/, bool /*udp*/) override {
    return std::wstring();
  }

  // True once the first Read waits; false past kBound.
  [[nodiscard]] bool WaitEntered() {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, kBound, [this] { return entered_; });
  }
  void Release() {
    const std::scoped_lock lock(mutex_);
    released_ = true;
    changed_.notify_all();
  }

 private:
  std::mutex mutex_;  // Guards the members below.
  std::condition_variable changed_;
  int reads_ = 0;
  bool entered_ = false;
  bool released_ = false;
};

// No process; counts the calls.
class NoProcesses final : public snapshot::ProcessList {
 public:
  [[nodiscard]] Result<snapshot::RawProcesses> Take(
      snapshot::ProcessHandleCache& /*handles*/) override {
    const std::scoped_lock lock(mutex_);
    ++takes_;
    changed_.notify_all();
    return snapshot::RawProcesses{};
  }

  // True once Take has been called `count` times; false past kBound.
  [[nodiscard]] bool WaitTakes(int count) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, kBound, [this, count] { return takes_ >= count; });
  }

 private:
  std::mutex mutex_;  // Guards takes_.
  std::condition_variable changed_;
  int takes_ = 0;
};

// A snapshot still reading at StopWatching reaches neither that watch nor the next one: a list
// shown again marks nothing against a snapshot read before it was hidden.
TEST_F(NetworkServiceTest, ASnapshotReadAcrossAStopReachesNoLaterWatch) {
  auto source = std::make_unique<GatedSource>();
  GatedSource& gate = *source;
  auto processes = std::make_unique<NoProcesses>();
  NoProcesses& listed = *processes;
  const auto release = wil::scope_exit([&gate] { gate.Release(); });
  NetworkService& gated = ServiceOver(std::make_shared<snapshot::EndpointSnapshotter>(
      std::move(source), std::move(processes), std::make_unique<snapshot::NativeProcessOpener>()));
  int hidden = 0;
  gated.Watch(kNoTick, kGeneration,
              [&hidden](std::uint64_t /*generation*/, const Snapshot& /*snapshot*/) { ++hidden; });
  ASSERT_TRUE(gate.WaitEntered());
  gated.StopWatching();
  std::vector<std::uint64_t> shown;
  gated.Watch(kNoTick, kGeneration + 1,
              [&shown](std::uint64_t generation, const Snapshot& snapshot) {
                EXPECT_EQ(generation, kGeneration + 1);
                shown.push_back(snapshot->sequence);
              });
  DrainUntil([&shown] { return !shown.empty(); });
  ASSERT_EQ(shown.size(), 1U) << "the second watch's own snapshot";
  gate.Release();
  // The held snapshot's process list is the second call; what follows it is in memory.
  ASSERT_TRUE(listed.WaitTakes(2));
  DrainFor(kSeveralIntervals);
  EXPECT_EQ(hidden, 0);
  EXPECT_EQ(shown.size(), 1U) << "the snapshot read across the stop";
}

TEST_F(NetworkServiceTest, ResolveAnswersALoopbackAddressWithoutALookup) {
  snapshot::IpAddress loopback;
  loopback.bytes.at(0) = snapshot::detail::kLoopbackNet;
  loopback.bytes.at(3) = 1;
  std::optional<Result<std::shared_ptr<const AddressNameMap>>> names;
  const Ticket ticket = service().Resolve(
      {loopback}, kGeneration,
      [&names](std::uint64_t /*generation*/, Result<std::shared_ptr<const AddressNameMap>> done) {
        names = std::move(done);
      });
  DrainUntil([&names] { return names.has_value(); });
  const std::shared_ptr<const AddressNameMap> answered =
      names.value_or(std::shared_ptr<const AddressNameMap>()).value_or(nullptr);
  ASSERT_NE(answered, nullptr);
  ASSERT_EQ(answered->size(), 1U);
  EXPECT_EQ(answered->at(loopback).outcome, enrich::NameOutcome::kNotLookedUp);
}

TEST_F(NetworkServiceTest, ArrangeMarksNothingWithoutAPreviousSnapshot) {
  Result<native::testing::LoopbackSocket> listener = native::testing::LoopbackSocket::Listen(false);
  ASSERT_TRUE(listener) << listener.error().ToString();
  const Result<Snapshot> taken = Take();
  ASSERT_TRUE(taken) << taken.error().ToString();
  std::optional<Result<std::shared_ptr<const NetworkRows>>> rows;
  const Ticket ticket = service().Arrange(
      {.snapshot = *taken, .previous = nullptr, .filter = {.pid = GetCurrentProcessId()}},
      kGeneration, BusyGuard(),
      [&rows](std::uint64_t /*generation*/, Result<std::shared_ptr<const NetworkRows>> done) {
        rows = std::move(done);
      });
  DrainUntil([&rows] { return rows.has_value(); });
  const std::shared_ptr<const NetworkRows> arranged =
      rows.value_or(std::shared_ptr<const NetworkRows>()).value_or(nullptr);
  ASSERT_NE(arranged, nullptr);
  EXPECT_GE(arranged->endpoints, 1U);
  EXPECT_TRUE(std::ranges::all_of(arranged->rows, [](const ShownEndpoint& shown) {
    return shown.mark == EndpointMark::kNone && shown.row.pid == GetCurrentProcessId();
  }));
}

}  // namespace
}  // namespace qi::services
