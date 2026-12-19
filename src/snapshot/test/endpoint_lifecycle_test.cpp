// Endpoint snapshots of this process's own loopback sockets through their lifecycle, with this
// system's process list: a connection is new once connected, changed once half closed, and once
// both ends close, the client's row changed to TIME_WAIT under this process and the server's
// closed; a UDP socket is new, then closed. Ephemeral ports only; no administrator rights. A state
// another thread or the TCP/IP driver produces is polled for, within a bound.

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/testing/loopback_sockets.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/endpoint_snapshotter.h"
#include "qi/snapshot/sources.h"

namespace qi::snapshot {
namespace {

using native::testing::LoopbackSocket;
using Snapshot = std::shared_ptr<const EndpointSnapshot>;

constexpr std::chrono::seconds kBound{10};
constexpr std::chrono::milliseconds kPollPause{20};

// This system's process list: a TIME_WAIT row takes its owner only while that process is listed.
[[nodiscard]] EndpointSnapshotter MakeSnapshotter() {
  return {std::make_unique<SystemEndpointSource>(), std::make_unique<NtProcessList>(),
          std::make_unique<NativeProcessOpener>()};
}

// This process's row of `protocol` with these ports in `snapshot`.
[[nodiscard]] std::optional<EndpointRow> OwnRow(const EndpointSnapshot& snapshot, Protocol protocol,
                                                std::uint16_t local_port,
                                                std::uint16_t remote_port) {
  const auto row = std::ranges::find_if(snapshot.rows, [&](const EndpointRow& candidate) {
    return candidate.pid == GetCurrentProcessId() && candidate.protocol == protocol &&
           candidate.local_port == local_port && candidate.remote_port == remote_port;
  });
  return row != snapshot.rows.end() ? std::optional(*row) : std::nullopt;
}

// The row of any PID under `key` in `snapshot`.
[[nodiscard]] std::optional<EndpointRow> RowOf(const EndpointSnapshot& snapshot,
                                               const EndpointKey& key) {
  const auto row = std::ranges::find(snapshot.rows, key, &KeyOf);
  return row != snapshot.rows.end() ? std::optional(*row) : std::nullopt;
}

// Snapshots until `done` holds of one, or kBound passes; the last snapshot.
[[nodiscard]] Snapshot TakeUntil(EndpointSnapshotter& snapshotter,
                                 const std::function<bool(const EndpointSnapshot&)>& done) {
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  for (;;) {
    Result<Snapshot> snapshot = snapshotter.Take(std::stop_token());
    if (!snapshot) {
      ADD_FAILURE() << snapshot.error().ToString();
      return nullptr;
    }
    if (done(**snapshot) || std::chrono::steady_clock::now() >= deadline) {
      return *std::move(snapshot);
    }
    std::this_thread::sleep_for(kPollPause);
  }
}

[[nodiscard]] bool Contains(const std::vector<EndpointId>& ids, const EndpointKey& key) {
  return std::ranges::find(ids, key, &EndpointId::key) != ids.end();
}

void RunTcpLifecycle(LoopbackSocket listener) {
  EndpointSnapshotter snapshotter = MakeSnapshotter();
  const std::uint16_t server_port = listener.port();
  const Snapshot listening = TakeUntil(snapshotter, [&](const EndpointSnapshot& snapshot) {
    return OwnRow(snapshot, Protocol::kTcp, server_port, 0).has_value();
  });
  ASSERT_NE(listening, nullptr);
  const std::optional<EndpointRow> listener_row =
      OwnRow(*listening, Protocol::kTcp, server_port, 0);
  ASSERT_TRUE(listener_row.has_value());
  EXPECT_EQ(listener_row.value_or(EndpointRow{}).state, TcpState::kListen);
  EXPECT_NE(listener_row.value_or(EndpointRow{}).created, 0U);

  Result<std::pair<LoopbackSocket, LoopbackSocket>> pair = LoopbackSocket::Connect(listener);
  ASSERT_TRUE(pair) << pair.error().ToString();
  auto& [client, server] = *pair;
  const std::uint16_t client_port = client.port();
  const auto rows = [&](const EndpointSnapshot& snapshot) {
    return std::pair(OwnRow(snapshot, Protocol::kTcp, client_port, server_port),
                     OwnRow(snapshot, Protocol::kTcp, server_port, client_port));
  };
  const Snapshot connected = TakeUntil(snapshotter, [&](const EndpointSnapshot& snapshot) {
    const auto [client_now, server_now] = rows(snapshot);
    return client_now.value_or(EndpointRow{}).state == TcpState::kEstablished &&
           server_now.value_or(EndpointRow{}).state == TcpState::kEstablished;
  });
  ASSERT_NE(connected, nullptr);
  const auto [client_found, server_found] = rows(*connected);
  ASSERT_TRUE(client_found.has_value() && server_found.has_value());
  const EndpointRow client_row = client_found.value_or(EndpointRow{});
  const EndpointRow server_row = server_found.value_or(EndpointRow{});
  const EndpointDiff joined = Diff(*listening, *connected);
  EXPECT_TRUE(Contains(joined.added, KeyOf(client_row)));
  EXPECT_TRUE(Contains(joined.added, KeyOf(server_row)));

  ASSERT_TRUE(client.ShutdownSend());
  const Snapshot half_closed = TakeUntil(snapshotter, [&](const EndpointSnapshot& snapshot) {
    const auto [client_now, server_now] = rows(snapshot);
    return client_now.has_value() &&
           client_now.value_or(EndpointRow{}).state != TcpState::kEstablished &&
           server_now.value_or(EndpointRow{}).state == TcpState::kCloseWait;
  });
  ASSERT_NE(half_closed, nullptr);
  const EndpointDiff changed = Diff(*connected, *half_closed);
  EXPECT_TRUE(Contains(changed.changed, KeyOf(client_row)));
  EXPECT_TRUE(Contains(changed.changed, KeyOf(server_row)));
  EXPECT_FALSE(Contains(changed.closed, KeyOf(client_row)));

  server.Close();
  client.Close();
  // The client sent the first FIN: its row stays in TIME_WAIT under its key, carried under this
  // process from the half-closed row of an earlier Take. The server's row passes through LAST_ACK,
  // of whatever PID, before it goes.
  const EndpointKey client_key = KeyOf(client_row);
  const EndpointKey server_key = KeyOf(server_row);
  const Snapshot closed = TakeUntil(snapshotter, [&](const EndpointSnapshot& snapshot) {
    return RowOf(snapshot, client_key).value_or(EndpointRow{}).state == TcpState::kTimeWait &&
           !RowOf(snapshot, server_key);
  });
  ASSERT_NE(closed, nullptr);
  // A failed process list leaves the row without the owner the PID check reads.
  for (const Snapshot& taken : {half_closed, closed}) {
    EXPECT_FALSE(taken->owners_failure.has_value())
        << (taken->owners_failure ? taken->owners_failure->ToString() : std::wstring());
  }
  EXPECT_EQ(RowOf(*closed, client_key).value_or(EndpointRow{}).state, TcpState::kTimeWait);
  EXPECT_EQ(RowOf(*closed, client_key).value_or(EndpointRow{}).pid, GetCurrentProcessId());
  EXPECT_FALSE(RowOf(*closed, server_key).has_value());
  const EndpointDiff ended = Diff(*half_closed, *closed);
  EXPECT_TRUE(Contains(ended.changed, client_key));
  EXPECT_FALSE(Contains(ended.closed, client_key));
  EXPECT_TRUE(Contains(ended.closed, server_key));
}

TEST(EndpointLifecycleTest, AnIpv4ConnectionIsNewThenChangedThenClosed) {
  Result<LoopbackSocket> listener = LoopbackSocket::Listen(false);
  ASSERT_TRUE(listener) << listener.error().ToString();
  RunTcpLifecycle(*std::move(listener));
}

TEST(EndpointLifecycleTest, AnIpv6ConnectionIsNewThenChangedThenClosed) {
  Result<LoopbackSocket> listener = LoopbackSocket::Listen(true);
  if (!listener) {
    GTEST_SKIP() << "::1 cannot be bound here: " << listener.error().ToString();
  }
  RunTcpLifecycle(*std::move(listener));
}

TEST(EndpointLifecycleTest, AUdpSocketIsNewThenClosed) {
  EndpointSnapshotter snapshotter = MakeSnapshotter();
  const Result<Snapshot> before = snapshotter.Take(std::stop_token());
  ASSERT_TRUE(before) << before.error().ToString();
  Result<LoopbackSocket> bound = LoopbackSocket::BindUdp(false);
  ASSERT_TRUE(bound) << bound.error().ToString();
  const std::uint16_t port = bound->port();
  const Snapshot open = TakeUntil(snapshotter, [port](const EndpointSnapshot& snapshot) {
    return OwnRow(snapshot, Protocol::kUdp, port, 0).has_value();
  });
  ASSERT_NE(open, nullptr);
  const std::optional<EndpointRow> found = OwnRow(*open, Protocol::kUdp, port, 0);
  ASSERT_TRUE(found.has_value());
  const EndpointRow row = found.value_or(EndpointRow{});
  EXPECT_EQ(row.state, TcpState::kNone);
  EXPECT_TRUE(Contains(Diff(**before, *open).added, KeyOf(row)));

  bound->Close();
  const Snapshot closed = TakeUntil(snapshotter, [port](const EndpointSnapshot& snapshot) {
    return !OwnRow(snapshot, Protocol::kUdp, port, 0).has_value();
  });
  ASSERT_NE(closed, nullptr);
  const EndpointDiff diff = Diff(*open, *closed);
  EXPECT_TRUE(Contains(diff.closed, KeyOf(row)));
  EXPECT_FALSE(Contains(diff.changed, KeyOf(row)));
}

}  // namespace
}  // namespace qi::snapshot
