// NetworkCommand over a fake NetworkService: the rows printed once every name has its answer, the
// -p filter, -n, a failed snapshot or arrangement, a table that could not be read, the exit codes,
// and, in a child process, Ctrl+C through the console handler stopping the controller on the
// dispatcher thread.

#include "qi/cli/network_command.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "network_texts.h"
#include "qi/common/error.h"
#include "qi/enrich/address_name.h"
#include "qi/native/console_control.h"
#include "qi/services/busy.h"
#include "qi/services/network_service.h"
#include "qi/services/operation.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/test_support/child_process.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/console_dispatcher.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::cli {
namespace {

using Snapshot = std::shared_ptr<const snapshot::EndpointSnapshot>;
using Rows = std::shared_ptr<const services::NetworkRows>;
using Names = std::shared_ptr<const services::AddressNameMap>;

constexpr std::uint32_t kMockPid = 7710;
constexpr std::uint32_t kOtherPid = 7712;
constexpr std::uint16_t kLocalPort = 50312;
constexpr std::uint16_t kHttps = 443;
constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kErrorNotEnoughMemory = 8;
constexpr std::chrono::milliseconds kChildBound{60000};

constexpr std::array<std::uint8_t, 4> kRemoteBytes{198, 51, 100, 7};  // TEST-NET-2.

[[nodiscard]] snapshot::IpAddress Remote() {
  snapshot::IpAddress address;
  std::ranges::copy(kRemoteBytes, address.bytes.begin());
  return address;
}

[[nodiscard]] snapshot::EndpointRow RowOf(std::uint32_t pid, std::wstring name) {
  snapshot::EndpointRow row;
  row.local_port = kLocalPort;
  row.remote_address = Remote();
  row.remote_port = kHttps;
  row.state = snapshot::TcpState::kEstablished;
  row.pid = pid;
  row.process_name = std::move(name);
  return row;
}

[[nodiscard]] Snapshot MockSnapshot() {
  auto snapshot = std::make_shared<snapshot::EndpointSnapshot>();
  snapshot->sequence = 1;
  snapshot->rows = {RowOf(kMockPid, L"mockapp.exe"), RowOf(kOtherPid, L"other.exe")};
  return snapshot;
}

// A NetworkService whose Take posts `snapshot` at once, or never with `hold`; Arrange applies the
// pid and process filter, or fails with SetArrangeError's error; Resolve answers each address with
// `name`, or never with `hold`.
class FakeService final : public services::NetworkService {
 public:
  FakeService(workers::Dispatcher& dispatcher, Result<Snapshot> snapshot, bool hold = false)
      : dispatcher_(&dispatcher), snapshot_(std::move(snapshot)), hold_(hold) {}

  services::Ticket Take(std::uint64_t generation, services::BusyGuard busy,
                        services::Completion<Snapshot> done) override {
    take_thread_ = GetCurrentThreadId();
    if (!hold_) {
      Post<Snapshot>(generation, std::move(busy), std::move(done), snapshot_);
    } else {
      held_busy_ = std::move(busy);
    }
    return services::Ticket([this] { ++cancels_; });
  }
  void Watch(std::chrono::milliseconds /*interval*/, std::uint64_t /*generation*/,
             services::Updates<Snapshot> /*updates*/) override {
    ++watches_;
  }
  void StopWatching() override {}
  void Count(std::chrono::milliseconds /*interval*/, std::uint64_t /*generation*/,
             services::Updates<services::CounterUpdate> /*updates*/) override {
    ++counts_;
  }
  void StopCounting() override {}
  services::Ticket Arrange(services::NetworkArrangeRequest request, std::uint64_t generation,
                           services::BusyGuard busy, services::Completion<Rows> done) override {
    filter_ = request.filter;
    if (arrange_error_) {
      Post<Rows>(generation, std::move(busy), std::move(done), std::unexpected(*arrange_error_));
      return {};
    }
    auto rows = std::make_shared<services::NetworkRows>();
    rows->snapshot = request.snapshot;
    for (const snapshot::EndpointRow& row : request.snapshot->rows) {
      if ((!request.filter.pid || row.pid == *request.filter.pid) &&
          row.process_name.starts_with(request.filter.process)) {
        rows->rows.push_back({.row = row, .mark = services::EndpointMark::kNone});
      }
    }
    Post<Rows>(generation, std::move(busy), std::move(done), Rows(std::move(rows)));
    return {};
  }
  services::Ticket Resolve(std::vector<snapshot::IpAddress> addresses, std::uint64_t generation,
                           services::Completion<Names> done) override {
    ++resolves_;
    if (!hold_) {
      auto names = std::make_shared<services::AddressNameMap>();
      for (const snapshot::IpAddress& address : addresses) {
        names->emplace(address, outcome_ == enrich::NameOutcome::kNamed
                                    ? enrich::AddressName{.outcome = outcome_, .name = L"mock.test"}
                                    : enrich::AddressName{.outcome = outcome_});
      }
      Post<Names>(generation, services::BusyGuard(), std::move(done), Names(std::move(names)));
    }
    return {};
  }

  void SetArrangeError(Error error) { arrange_error_ = std::move(error); }
  // What Resolve answers.
  void SetOutcome(enrich::NameOutcome outcome) { outcome_ = outcome; }
  [[nodiscard]] const services::NetworkFilter& filter() const noexcept { return filter_; }
  [[nodiscard]] int resolves() const noexcept { return resolves_; }
  [[nodiscard]] int watches() const noexcept { return watches_; }
  [[nodiscard]] int counts() const noexcept { return counts_; }
  [[nodiscard]] int cancels() const noexcept { return cancels_; }
  [[nodiscard]] DWORD take_thread() const noexcept { return take_thread_; }

 private:
  template <typename T>
  void Post(std::uint64_t generation, services::BusyGuard busy, services::Completion<T> done,
            Result<T> result) {
    dispatcher_->Post(L"mock result", [busy = std::move(busy), done = std::move(done), generation,
                                       value = std::move(result)]() mutable {
      busy.Release();
      done(generation, std::move(value));
    });
  }

  workers::Dispatcher* dispatcher_;
  Result<Snapshot> snapshot_;
  bool hold_;
  services::BusyGuard held_busy_;
  services::NetworkFilter filter_;
  std::optional<Error> arrange_error_;
  enrich::NameOutcome outcome_ = enrich::NameOutcome::kNamed;
  int resolves_ = 0;
  int watches_ = 0;
  int counts_ = 0;
  int cancels_ = 0;
  DWORD take_thread_ = 0;
};

struct Printed {
  std::vector<std::wstring> out;
  std::vector<std::wstring> err;
};

[[nodiscard]] std::unique_ptr<NetworkCommand> MakeCommand(log::NetworkArguments arguments,
                                                          const std::shared_ptr<Printed>& printed) {
  return std::make_unique<NetworkCommand>(
      std::move(arguments), test::MockNetworkTexts(),
      [printed](std::wstring line) {
        printed->out.push_back(std::move(line));
        return true;
      },
      [printed](std::wstring line) {
        printed->err.push_back(std::move(line));
        return true;
      });
}

TEST(NetworkCommandTest, PrintsCsvRowsWithNamesOfOneProcessAndExitsZero) {
  test_support::ManualDispatcher dispatcher;
  FakeService service(dispatcher, MockSnapshot());
  const auto printed = std::make_shared<Printed>();
  const auto command = MakeCommand({.process = L"7710", .numeric = false, .csv = true}, printed);
  bool finished = false;
  command->Start(service, [&finished] { finished = true; });
  while (dispatcher.Drain() != 0) {
  }
  EXPECT_TRUE(finished);
  EXPECT_EQ(service.filter().pid, kMockPid);
  EXPECT_EQ(service.resolves(), 1);
  EXPECT_EQ(service.watches(), 0);
  EXPECT_EQ(service.counts(), 0);  // qi network starts no counters session.
  command->Finish();
  EXPECT_EQ(command->exit_code(), kHandlesOk);
  EXPECT_EQ(printed->out,
            (std::vector<std::wstring>{test::MockNetworkTexts().csv_header,
                                       L"mockapp.exe,7710,TCP,0.0.0.0,50312,mock.test,443,"
                                       L"ESTABLISHED,,"}));
  EXPECT_TRUE(printed->err.empty());
}

TEST(NetworkCommandTest, NumericPrintsWithoutALookup) {
  test_support::ManualDispatcher dispatcher;
  FakeService service(dispatcher, MockSnapshot());
  const auto printed = std::make_shared<Printed>();
  const auto command = MakeCommand({.process = L"other", .numeric = true, .csv = false}, printed);
  command->Start(service, [] {});
  while (dispatcher.Drain() != 0) {
  }
  command->Finish();
  EXPECT_EQ(command->exit_code(), kHandlesOk);
  EXPECT_EQ(service.filter().process, L"other");
  EXPECT_EQ(service.resolves(), 0);
  ASSERT_EQ(printed->out.size(), 1U);
  EXPECT_TRUE(printed->out.front().starts_with(L"other.exe")) << printed->out.front();
  EXPECT_NE(printed->out.front().find(L"198.51.100.7:443"), std::wstring::npos);
}

TEST(NetworkCommandTest, AnAbandonedLookupPrintsTheAddress) {
  test_support::ManualDispatcher dispatcher;
  FakeService service(dispatcher, MockSnapshot());
  service.SetOutcome(enrich::NameOutcome::kAbandoned);
  const auto printed = std::make_shared<Printed>();
  const auto command = MakeCommand({.process = L"7712", .numeric = false, .csv = true}, printed);
  command->Start(service, [] {});
  while (dispatcher.Drain() != 0) {
  }
  command->Finish();
  EXPECT_EQ(command->exit_code(), kHandlesOk);
  EXPECT_EQ(service.resolves(), 1);
  ASSERT_EQ(printed->out.size(), 2U);
  EXPECT_EQ(printed->out.back(),
            L"other.exe,7712,TCP,0.0.0.0,50312,198.51.100.7,443,ESTABLISHED,,");
}

TEST(NetworkCommandTest, AFailedSnapshotExitsOne) {
  test_support::ManualDispatcher dispatcher;
  FakeService service(dispatcher, std::unexpected(Error::Win32(kErrorAccessDenied, L"mock")));
  const auto printed = std::make_shared<Printed>();
  const auto command = MakeCommand({}, printed);
  bool finished = false;
  command->Start(service, [&finished] { finished = true; });
  while (dispatcher.Drain() != 0) {
  }
  EXPECT_TRUE(finished);
  command->Finish();
  EXPECT_EQ(command->exit_code(), kHandlesFailed);
  EXPECT_TRUE(printed->out.empty());
  EXPECT_EQ(printed->err, std::vector<std::wstring>{
                              L"qi: endpoint list failed: mock: Win32 error 5 (0x00000005)"});
}

TEST(NetworkCommandTest, ATableThatCouldNotBeReadExitsOneAfterTheRows) {
  test_support::ManualDispatcher dispatcher;
  auto snapshot = std::make_shared<snapshot::EndpointSnapshot>(*MockSnapshot());
  snapshot->failures.push_back({.family = snapshot::EndpointFamily::kUdp6,
                                .error = Error::Win32(kErrorAccessDenied, L"mock table")});
  FakeService service(dispatcher, Snapshot(std::move(snapshot)));
  const auto printed = std::make_shared<Printed>();
  const auto command = MakeCommand({.process = {}, .numeric = true, .csv = false}, printed);
  command->Start(service, [] {});
  while (dispatcher.Drain() != 0) {
  }
  command->Finish();
  EXPECT_EQ(command->exit_code(), kHandlesFailed);
  EXPECT_EQ(printed->out.size(), 2U);
  EXPECT_EQ(printed->err,
            std::vector<std::wstring>{
                L"qi: the UDP6 table could not be read: mock table: Win32 error 5 (0x00000005)"});
}

// An arrangement that fails ends the run: no rows, the failure on stderr, exit one.
TEST(NetworkCommandTest, AFailedArrangementExitsOne) {
  test_support::ManualDispatcher dispatcher;
  FakeService service(dispatcher, MockSnapshot());
  service.SetArrangeError(Error::Win32(kErrorNotEnoughMemory, L"mock arrangement"));
  const auto printed = std::make_shared<Printed>();
  const auto command = MakeCommand({}, printed);
  bool finished = false;
  command->Start(service, [&finished] { finished = true; });
  while (dispatcher.Drain() != 0) {
  }
  EXPECT_TRUE(finished);
  command->Finish();
  EXPECT_EQ(command->exit_code(), kHandlesFailed);
  EXPECT_TRUE(printed->out.empty());
  EXPECT_EQ(printed->err,
            std::vector<std::wstring>{
                L"qi: endpoint list failed: mock arrangement: Win32 error 8 (0x00000008)"});
}

// A snapshot that never comes; a stop then prints nothing and exits one.
TEST(NetworkCommandTest, AStopBeforeTheSnapshotPrintsNothing) {
  test_support::ManualDispatcher dispatcher;
  FakeService service(dispatcher, MockSnapshot(), true);
  const auto printed = std::make_shared<Printed>();
  const auto command = MakeCommand({}, printed);
  command->Start(service, [] {});
  while (dispatcher.Drain() != 0) {
  }
  command->Finish();
  EXPECT_EQ(service.cancels(), 1);
  EXPECT_EQ(command->exit_code(), kHandlesFailed);
  EXPECT_TRUE(printed->out.empty());
}

// Child: qi.exe's arrangement with a snapshot that never comes. Ctrl+C runs the shutdown on the
// system's handler thread; its step 1 closes the dispatcher, and the dispatcher thread then stops
// the controller.
TEST(NetworkCtrlCChild, DISABLED_StopsTheController) {
  ASSERT_NE(SetConsoleCtrlHandler(nullptr, FALSE), 0);  // Ctrl+C can be ignored by inheritance.
  test_support::RecordingLogSink log(true);
  workers::Workers workers({}, log);
  workers::ConsoleDispatcher dispatcher;
  workers.AddShutdownStep(workers::Phase::kStopNew, L"dispatcher",
                          [&dispatcher] { dispatcher.Close(); });
  Result<native::ConsoleControlHandler> handler = native::ConsoleControlHandler::Install(
      [&workers](native::ConsoleEvent event) { workers.Shutdown(workers::TriggerFor(event)); });
  ASSERT_TRUE(handler.has_value());
  FakeService service(dispatcher, MockSnapshot(), true);
  const auto printed = std::make_shared<Printed>();
  const auto command = MakeCommand({}, printed);
  command->Start(service, [&dispatcher] { dispatcher.Close(); });
  ASSERT_NE(command->controller(), nullptr);
  EXPECT_EQ(command->controller()->state().busy_count, 1U);
  ASSERT_NE(GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0), 0);
  dispatcher.Run();
  command->Finish();
  workers.Shutdown(workers::Trigger::kRunEnd);
  EXPECT_EQ(service.take_thread(), GetCurrentThreadId());
  EXPECT_EQ(service.cancels(), 1);
  EXPECT_FALSE(
      command->controller()->state().enablement.enabled(controllers::NetworkCommand::kRefreshNow));
  EXPECT_EQ(command->exit_code(), kHandlesFailed);
  EXPECT_TRUE(printed->out.empty());
  EXPECT_EQ(log.Count(L"INFO shutdown: Ctrl+C"), 1U);
}

TEST(NetworkCommandTest, CtrlCStopsTheControllerOnTheDispatcherThread) {
  const Result<test_support::ChildOutcome> child = test_support::RunThisExecutable(
      test_support::DisabledTestArguments(L"NetworkCtrlCChild", L"StopsTheController"),
      kChildBound);
  ASSERT_TRUE(child.has_value()) << ::testing::PrintToString(child.error().ToString());
  EXPECT_EQ(child->exit_code, 0U) << child->output;
  EXPECT_NE(child->output.find("INFO shutdown: Ctrl+C"), std::string::npos) << child->output;
}

}  // namespace
}  // namespace qi::cli
