// NetworkController on a ManualDispatcher with a fake service and view: snapshots arranged against
// the one shown while live, paused with the newest kept, hidden and shown again, a stale
// generation, a failed arrangement, Refresh Now and its cancel, the filter keeping the marks, the
// lookups and Stop.

#include "qi/controllers/network_controller.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "fakes.h"
#include "qi/common/expected.h"
#include "qi/enrich/address_name.h"
#include "qi/services/busy.h"
#include "qi/services/network_service.h"
#include "qi/services/operation.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/test_support/manual_dispatcher.h"
#include "shell_fakes.h"

namespace qi::controllers {
namespace {

using Snapshot = std::shared_ptr<const snapshot::EndpointSnapshot>;
using Rows = std::shared_ptr<const services::NetworkRows>;
using Names = std::shared_ptr<const services::AddressNameMap>;

constexpr std::chrono::milliseconds kInterval{2000};
constexpr std::chrono::milliseconds kOtherInterval{1000};
constexpr std::uint32_t kErrorCancelled = 1223;
constexpr std::uint8_t kTestNet = 192;  // 192.0.2.<n>, TEST-NET-1.
constexpr std::uint8_t kLoopbackNet = 127;
constexpr std::uint16_t kRemotePort = 443;
constexpr std::uint8_t kOtherHost = 7;

[[nodiscard]] snapshot::IpAddress TestNet(std::uint8_t host) {
  snapshot::IpAddress address;
  address.bytes.at(0) = kTestNet;
  address.bytes.at(2) = 2;
  address.bytes.at(3) = host;
  return address;
}

// A snapshot of one connection to `remote`.
[[nodiscard]] Snapshot SnapshotTo(std::uint64_t sequence, const snapshot::IpAddress& remote) {
  auto snapshot = std::make_shared<snapshot::EndpointSnapshot>();
  snapshot->sequence = sequence;
  snapshot::EndpointRow row;
  row.remote_address = remote;
  row.remote_port = kRemotePort;
  row.state = snapshot::TcpState::kEstablished;
  snapshot->rows.push_back(row);
  return snapshot;
}

// A snapshot of one connection to 192.0.2.1.
[[nodiscard]] Snapshot SnapshotOf(std::uint64_t sequence) {
  return SnapshotTo(sequence, TestNet(1));
}

class FakeNetworkService final : public services::NetworkService {
 public:
  FakeNetworkService(ThreadCheck& check, test_support::ManualDispatcher& dispatcher)
      : check_(&check), dispatcher_(&dispatcher) {}

  services::Ticket Take(std::uint64_t generation, services::BusyGuard busy,
                        services::Completion<Snapshot> done) override {
    check_->Check("Take");
    take_.Take(generation, std::move(busy), std::move(done));
    return take_.Ticket();
  }
  void Watch(std::chrono::milliseconds interval, std::uint64_t generation,
             services::Updates<Snapshot> updates) override {
    check_->Check("Watch");
    intervals_.push_back(interval);
    watch_generation_ = generation;
    updates_ = std::make_shared<services::Updates<Snapshot>>(std::move(updates));
    watching_ = true;
  }
  void StopWatching() override {
    check_->Check("StopWatching");
    watching_ = false;
    ++stops_;
  }
  services::Ticket Arrange(services::NetworkArrangeRequest request, std::uint64_t generation,
                           services::BusyGuard busy, services::Completion<Rows> done) override {
    check_->Check("Arrange");
    requests_.push_back(request);
    busy_.push_back(busy.raises_busy());
    arrangements_.push_back(std::make_unique<Pending<Rows>>());
    arrangements_.back()->Take(generation, std::move(busy), std::move(done));
    return arrangements_.back()->Ticket();
  }
  services::Ticket Resolve(std::vector<snapshot::IpAddress> addresses, std::uint64_t generation,
                           services::Completion<Names> done) override {
    check_->Check("Resolve");
    asked_.push_back(std::move(addresses));
    lookups_.push_back(std::make_unique<Pending<Names>>());
    lookups_.back()->Take(generation, services::BusyGuard(), std::move(done));
    return lookups_.back()->Ticket();
  }

  // Posts a watch delivery with the generation of the last Watch, as the coalesced watch does.
  void Deliver(Snapshot snapshot) {
    dispatcher_->Post(L"mock watch",
                      [updates = updates_, generation = watch_generation_,
                       taken = std::move(snapshot)] { (*updates)(generation, taken); });
  }
  // Posts arrangement `index`'s rows: its snapshot's rows, unmarked; none without a snapshot.
  void CompleteArrange(std::size_t index) {
    const services::NetworkArrangeRequest& request = requests_.at(index);
    auto rows = std::make_shared<services::NetworkRows>();
    rows->snapshot = request.snapshot;
    rows->previous = request.previous;
    if (request.snapshot) {
      for (const snapshot::EndpointRow& row : request.snapshot->rows) {
        rows->rows.push_back({.row = row, .mark = services::EndpointMark::kNone});
      }
    }
    rows->endpoints = rows->rows.size();
    static_cast<void>(arrangements_.at(index)->Complete(*dispatcher_, Rows(std::move(rows))));
  }
  void FailArrange(std::size_t index, const Error& error) {
    static_cast<void>(arrangements_.at(index)->Complete(*dispatcher_, std::unexpected(error)));
  }
  void CompleteTake(Result<Snapshot> result) {
    static_cast<void>(take_.Complete(*dispatcher_, std::move(result)));
  }
  void CompleteResolve(std::size_t index, services::AddressNameMap names) {
    static_cast<void>(lookups_.at(index)->Complete(
        *dispatcher_, Names(std::make_shared<const services::AddressNameMap>(std::move(names)))));
  }

  [[nodiscard]] const std::vector<services::NetworkArrangeRequest>& requests() const noexcept {
    return requests_;
  }
  [[nodiscard]] bool busy(std::size_t index) const { return busy_.at(index); }
  [[nodiscard]] int arrange_cancels(std::size_t index) const {
    return arrangements_.at(index)->cancels();
  }
  [[nodiscard]] const std::vector<std::vector<snapshot::IpAddress>>& asked() const noexcept {
    return asked_;
  }
  [[nodiscard]] int lookup_cancels(std::size_t index) const {
    return lookups_.at(index)->cancels();
  }
  [[nodiscard]] const Pending<Snapshot>& take() const noexcept { return take_; }
  [[nodiscard]] bool watching() const noexcept { return watching_; }
  [[nodiscard]] int stops() const noexcept { return stops_; }
  [[nodiscard]] const std::vector<std::chrono::milliseconds>& intervals() const noexcept {
    return intervals_;
  }

 private:
  ThreadCheck* check_;
  test_support::ManualDispatcher* dispatcher_;
  Pending<Snapshot> take_;
  std::shared_ptr<services::Updates<Snapshot>> updates_;
  std::uint64_t watch_generation_ = 0;
  bool watching_ = false;
  int stops_ = 0;
  std::vector<std::chrono::milliseconds> intervals_;
  std::vector<services::NetworkArrangeRequest> requests_;
  std::vector<bool> busy_;
  std::vector<std::unique_ptr<Pending<Rows>>> arrangements_;
  std::vector<std::vector<snapshot::IpAddress>> asked_;
  std::vector<std::unique_ptr<Pending<Names>>> lookups_;
};

class FakeNetworkView final : public NetworkView {
 public:
  explicit FakeNetworkView(ThreadCheck& check) : check_(&check) {}

  void ShowRows(const Rows& rows) override {
    check_->Check("ShowRows");
    rows_.push_back(rows);
  }
  void ShowNames(const Names& names) override {
    check_->Check("ShowNames");
    names_ = names;
  }
  void ShowState(const NetworkState& state) override {
    check_->Check("ShowState");
    states_.push_back(state);
  }

  [[nodiscard]] const std::vector<Rows>& rows() const noexcept { return rows_; }
  [[nodiscard]] const Names& names() const noexcept { return names_; }

 private:
  ThreadCheck* check_;
  std::vector<Rows> rows_;
  Names names_;
  std::vector<NetworkState> states_;
};

// Every member is public: the tests reach the fakes.
class NetworkControllerTest : public ::testing::Test {
 public:
  void TearDown() override { EXPECT_TRUE(check_.TakeViolations().empty()); }

  struct Options {
    bool visible = true;
    bool resolve = false;
    LookupScope scope = LookupScope::kOnScreen;
  };

  // A started controller.
  [[nodiscard]] std::unique_ptr<NetworkController> Make(const Options& options) {
    auto controller = std::make_unique<NetworkController>(service_, view_, kInterval,
                                                          options.resolve, options.scope);
    controller->Start();
    controller->SetVisible(options.visible);
    return controller;
  }
  // Delivers `snapshot` and shows the arrangement it starts.
  void Show(const Snapshot& snapshot) {
    service_.Deliver(snapshot);
    static_cast<void>(dispatcher_.Drain());
    service_.CompleteArrange(service_.requests().size() - 1);
    static_cast<void>(dispatcher_.Drain());
  }

  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  FakeNetworkService service_{check_, dispatcher_};
  FakeNetworkView view_{check_};
};

TEST_F(NetworkControllerTest, EachLiveSnapshotIsMarkedAgainstTheOneShown) {
  const auto controller = Make({});
  EXPECT_TRUE(service_.watching());
  EXPECT_EQ(service_.intervals(), std::vector<std::chrono::milliseconds>{kInterval});
  const Snapshot first = SnapshotOf(1);
  Show(first);
  ASSERT_EQ(service_.requests().size(), 1U);
  EXPECT_EQ(service_.requests().at(0).previous, nullptr);
  EXPECT_FALSE(service_.busy(0));
  const Snapshot second = SnapshotOf(2);
  Show(second);
  ASSERT_EQ(service_.requests().size(), 2U);
  EXPECT_EQ(service_.requests().at(1).snapshot, second);
  EXPECT_EQ(service_.requests().at(1).previous, first);
  EXPECT_EQ(view_.rows().size(), 2U);
  EXPECT_EQ(controller->state().snapshot, 2U);
  EXPECT_EQ(controller->state().busy_count, 0U);
  // A snapshot older than the newest is not shown.
  service_.Deliver(SnapshotOf(1));
  static_cast<void>(dispatcher_.Drain());
  EXPECT_EQ(service_.requests().size(), 2U);
}

TEST_F(NetworkControllerTest, PausedKeepsTheNewestAndAResumeMarksAgainstTheRowsShown) {
  const auto controller = Make({});
  const Snapshot first = SnapshotOf(1);
  Show(first);
  controller->TogglePause();
  EXPECT_EQ(controller->state().updates, UpdateMode::kPaused);
  service_.Deliver(SnapshotOf(2));
  const Snapshot third = SnapshotOf(3);
  service_.Deliver(third);
  static_cast<void>(dispatcher_.Drain());
  EXPECT_EQ(service_.requests().size(), 1U);
  controller->TogglePause();
  ASSERT_EQ(service_.requests().size(), 2U);
  EXPECT_EQ(service_.requests().at(1).snapshot, third);
  EXPECT_EQ(service_.requests().at(1).previous, first);
}

TEST_F(NetworkControllerTest, HiddenStopsTheWatchAndShownAgainMarksNothing) {
  const auto controller = Make({});
  Show(SnapshotOf(1));
  controller->SetVisible(false);
  EXPECT_FALSE(service_.watching());
  EXPECT_EQ(service_.stops(), 1);
  controller->SetVisible(true);
  EXPECT_TRUE(service_.watching());
  Show(SnapshotOf(2));
  ASSERT_EQ(service_.requests().size(), 2U);
  EXPECT_EQ(service_.requests().at(1).previous, nullptr);
}

// Shown again, nothing is arranged before the first snapshot: an arrangement of the snapshot shown
// before the hide would be the one the next snapshot is marked against.
TEST_F(NetworkControllerTest, ShownAgainNothingIsArrangedBeforeTheFirstSnapshot) {
  const auto controller = Make({});
  Show(SnapshotOf(1));
  service_.Deliver(SnapshotOf(2));
  static_cast<void>(dispatcher_.Drain());
  controller->SetFilter({.text = L"queued"});  // Queued behind the arrangement in flight.
  ASSERT_EQ(service_.requests().size(), 2U);
  controller->SetVisible(false);
  controller->SetVisible(true);
  service_.CompleteArrange(1);
  static_cast<void>(dispatcher_.Drain());
  controller->SetFilter({.text = L"mock"});
  EXPECT_EQ(service_.requests().size(), 2U);
  EXPECT_EQ(view_.rows().size(), 1U);
  EXPECT_EQ(controller->state().busy_count, 0U);
  Show(SnapshotOf(3));
  ASSERT_EQ(service_.requests().size(), 3U);
  EXPECT_EQ(service_.requests().at(2).previous, nullptr);
  EXPECT_EQ(service_.requests().at(2).filter.text, L"mock");
}

TEST_F(NetworkControllerTest, ShownAgainWhilePausedAFilterArrangesTheNewestUnmarked) {
  const auto controller = Make({});
  const Snapshot first = SnapshotOf(1);
  Show(first);
  controller->TogglePause();
  controller->SetVisible(false);
  controller->SetVisible(true);
  const Snapshot second = SnapshotOf(2);
  service_.Deliver(second);
  static_cast<void>(dispatcher_.Drain());
  EXPECT_EQ(service_.requests().size(), 1U);
  controller->SetFilter({.text = L"mock"});
  ASSERT_EQ(service_.requests().size(), 2U);
  EXPECT_EQ(service_.requests().at(1).snapshot, second);
  EXPECT_EQ(service_.requests().at(1).previous, nullptr);
  EXPECT_TRUE(service_.busy(1));
  service_.CompleteArrange(1);
  static_cast<void>(dispatcher_.Drain());
  // Still paused: a later snapshot is kept, and the next filter change arranges the rows shown.
  service_.Deliver(SnapshotOf(3));
  static_cast<void>(dispatcher_.Drain());
  controller->SetFilter({.text = L"other"});
  ASSERT_EQ(service_.requests().size(), 3U);
  EXPECT_EQ(service_.requests().at(2).snapshot, second);
  EXPECT_EQ(service_.requests().at(2).previous, nullptr);
}

TEST_F(NetworkControllerTest, AStartedHiddenListReadsNothing) {
  const auto controller = Make({.visible = false});
  EXPECT_FALSE(service_.watching());
  EXPECT_TRUE(service_.intervals().empty());
  controller->SetInterval(kOtherInterval);
  EXPECT_TRUE(service_.intervals().empty());
  controller->SetVisible(true);
  EXPECT_EQ(service_.intervals(), std::vector<std::chrono::milliseconds>{kOtherInterval});
}

TEST_F(NetworkControllerTest, AResultOfAStaleGenerationIsDropped) {
  const auto controller = Make({});
  service_.Deliver(SnapshotOf(1));
  static_cast<void>(dispatcher_.Drain());
  ASSERT_EQ(service_.requests().size(), 1U);
  controller->SetFilter({.text = L"mock"});
  EXPECT_EQ(service_.arrange_cancels(0), 1);
  EXPECT_EQ(controller->state().busy_count, 1U);
  service_.CompleteArrange(0);
  static_cast<void>(dispatcher_.Drain());
  EXPECT_TRUE(view_.rows().empty());
  ASSERT_EQ(service_.requests().size(), 2U);
  EXPECT_TRUE(service_.busy(1));
  EXPECT_EQ(service_.requests().at(1).filter.text, L"mock");
  service_.CompleteArrange(1);
  static_cast<void>(dispatcher_.Drain());
  EXPECT_EQ(view_.rows().size(), 1U);
  EXPECT_EQ(controller->state().busy_count, 0U);
}

TEST_F(NetworkControllerTest, AFailedArrangementIsTheFailure) {
  const auto controller = Make({});
  service_.Deliver(SnapshotOf(1));
  static_cast<void>(dispatcher_.Drain());
  service_.FailArrange(0, Error::Win32(kErrorCancelled, L"mock"));
  static_cast<void>(dispatcher_.Drain());
  EXPECT_TRUE(controller->state().failure.empty());
  service_.Deliver(SnapshotOf(2));
  static_cast<void>(dispatcher_.Drain());
  ASSERT_EQ(service_.requests().size(), 2U);
  service_.FailArrange(1, Error::Win32(1, L"mock arrangement"));
  static_cast<void>(dispatcher_.Drain());
  EXPECT_NE(controller->state().failure.find(L"mock arrangement"), std::wstring::npos);
  EXPECT_TRUE(view_.rows().empty());
}

TEST_F(NetworkControllerTest, AFilterOnTheRowsShownKeepsTheirMarks) {
  const auto controller = Make({});
  const Snapshot first = SnapshotOf(1);
  const Snapshot second = SnapshotOf(2);
  Show(first);
  Show(second);
  controller->SetFilter({.tcp = false});
  ASSERT_EQ(service_.requests().size(), 3U);
  EXPECT_EQ(service_.requests().at(2).snapshot, second);
  EXPECT_EQ(service_.requests().at(2).previous, first);
  EXPECT_TRUE(service_.busy(2));
}

TEST_F(NetworkControllerTest, RefreshNowIsBusyAndACanceledOneShowsNothing) {
  const auto controller = Make({.visible = false});
  controller->RefreshNow();
  EXPECT_TRUE(service_.take().raises_busy());
  EXPECT_EQ(controller->state().busy_count, 1U);
  EXPECT_TRUE(controller->state().enablement.enabled(NetworkCommand::kCancel));
  EXPECT_FALSE(controller->state().enablement.enabled(NetworkCommand::kRefreshNow));
  controller->Cancel();
  EXPECT_EQ(service_.take().cancels(), 1);
  service_.CompleteTake(SnapshotOf(1));
  static_cast<void>(dispatcher_.Drain());
  EXPECT_TRUE(service_.requests().empty());
  EXPECT_EQ(controller->state().busy_count, 0U);

  controller->RefreshNow();
  service_.CompleteTake(SnapshotOf(2));
  static_cast<void>(dispatcher_.Drain());
  ASSERT_EQ(service_.requests().size(), 1U);
  EXPECT_EQ(service_.requests().at(0).previous, nullptr);

  controller->RefreshNow();
  service_.CompleteTake(std::unexpected(Error::Win32(kErrorCancelled, L"mock")));
  static_cast<void>(dispatcher_.Drain());
  EXPECT_TRUE(controller->state().failure.empty());
  controller->RefreshNow();
  service_.CompleteTake(std::unexpected(Error::Win32(1, L"mock table")));
  static_cast<void>(dispatcher_.Drain());
  EXPECT_FALSE(controller->state().failure.empty());
}

TEST_F(NetworkControllerTest, OnlyTheRowsOnScreenAreLookedUp) {
  const auto controller = Make({.resolve = true});
  snapshot::IpAddress loopback;
  loopback.bytes.at(0) = kLoopbackNet;
  controller->ShowOnScreen({TestNet(1), loopback, TestNet(1)});
  ASSERT_EQ(service_.asked().size(), 1U);
  EXPECT_EQ(service_.asked().at(0), std::vector<snapshot::IpAddress>{TestNet(1)});
  EXPECT_TRUE(controller->state().resolving);
  controller->ShowOnScreen({TestNet(1)});
  EXPECT_EQ(service_.asked().size(), 1U);
  // Rows scrolled away: the request in flight is canceled, which drops its queued lookups.
  controller->ShowOnScreen({TestNet(2), TestNet(3)});
  EXPECT_EQ(service_.lookup_cancels(0), 1);
  ASSERT_EQ(service_.asked().size(), 2U);
  service_.CompleteResolve(
      0, {{TestNet(1), {.outcome = enrich::NameOutcome::kNamed, .name = L"stale.test"}}});
  static_cast<void>(dispatcher_.Drain());
  EXPECT_EQ(view_.names(), nullptr);
  service_.CompleteResolve(
      1, {{TestNet(2), {.outcome = enrich::NameOutcome::kNamed, .name = L"two.test"}},
          {TestNet(3), {.outcome = enrich::NameOutcome::kAbandoned}}});
  static_cast<void>(dispatcher_.Drain());
  ASSERT_NE(view_.names(), nullptr);
  EXPECT_EQ(view_.names()->at(TestNet(2)).name, L"two.test");
  EXPECT_FALSE(controller->state().resolving);
  // A named address is final; an abandoned one is asked again.
  controller->ShowOnScreen({TestNet(2), TestNet(3)});
  ASSERT_EQ(service_.asked().size(), 3U);
  EXPECT_EQ(service_.asked().at(2), std::vector<snapshot::IpAddress>{TestNet(3)});
  controller->SetResolve(false);
  EXPECT_EQ(service_.lookup_cancels(2), 1);
  EXPECT_FALSE(controller->state().resolving);
}

TEST_F(NetworkControllerTest, TheAllRowsScopeLooksUpEveryRowShown) {
  const auto controller = Make({.visible = false, .resolve = true, .scope = LookupScope::kAllRows});
  controller->RefreshNow();
  service_.CompleteTake(SnapshotTo(1, TestNet(kOtherHost)));
  static_cast<void>(dispatcher_.Drain());
  service_.CompleteArrange(0);
  static_cast<void>(dispatcher_.Drain());
  ASSERT_EQ(service_.asked().size(), 1U);
  EXPECT_EQ(service_.asked().at(0), std::vector<snapshot::IpAddress>{TestNet(kOtherHost)});
  EXPECT_TRUE(controller->state().resolving);
  service_.CompleteResolve(0, {{TestNet(kOtherHost), {.outcome = enrich::NameOutcome::kNoName}}});
  static_cast<void>(dispatcher_.Drain());
  EXPECT_FALSE(controller->state().resolving);
}

TEST_F(NetworkControllerTest, StopCancelsEverythingAndDisablesEveryCommand) {
  const auto controller = Make({.resolve = true});
  controller->RefreshNow();
  controller->ShowOnScreen({TestNet(1)});
  controller->Stop();
  EXPECT_EQ(service_.take().cancels(), 1);
  EXPECT_EQ(service_.lookup_cancels(0), 1);
  EXPECT_FALSE(service_.watching());
  for (std::size_t i = 0; i < kNetworkCommandCount; ++i) {
    EXPECT_FALSE(controller->state().enablement.enabled(static_cast<NetworkCommand>(i)));
  }
  service_.CompleteTake(SnapshotOf(1));
  static_cast<void>(dispatcher_.Drain());
  EXPECT_TRUE(service_.requests().empty());
}

}  // namespace
}  // namespace qi::controllers
