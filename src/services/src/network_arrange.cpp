#include "network_arrange.h"

#include <algorithm>
#include <compare>
#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "qi/native/text.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/network_columns.h"

namespace qi::services::detail {
namespace {

using snapshot::EndpointId;
using snapshot::EndpointRow;

[[nodiscard]] bool HasPrefix(std::wstring_view name, std::wstring_view prefix) {
  return name.size() >= prefix.size() &&
         native::EqualsIgnoringCase(name.substr(0, prefix.size()), prefix);
}

[[nodiscard]] bool MatchesText(const EndpointRow& row, std::wstring_view text) {
  return native::ContainsIgnoringCase(row.process_name, text) ||
         native::ContainsIgnoringCase(snapshot::AddressText(row.local_address), text) ||
         native::ContainsIgnoringCase(snapshot::AddressText(row.remote_address), text) ||
         std::to_wstring(row.local_port).contains(text) ||
         std::to_wstring(row.remote_port).contains(text);
}

// How many rows of each id `Diff` reported: two sockets of one key can share a creation time.
using IdCounts = std::map<EndpointId, std::size_t>;

[[nodiscard]] IdCounts CountOf(const std::vector<EndpointId>& ids) {
  IdCounts counts;
  for (const EndpointId& id : ids) {
    ++counts[id];
  }
  return counts;
}

// Takes one of the id's marks; false once they are all taken.
[[nodiscard]] bool TakeMark(IdCounts& counts, const EndpointId& id) {
  const auto found = counts.find(id);
  if (found == counts.end() || found->second == 0) {
    return false;
  }
  --found->second;
  return true;
}

// The counts of `row` in `counters`; nullopt for none, which sorts first.
[[nodiscard]] std::optional<EndpointCounts> CountsOf(const NetworkCounterTable* counters,
                                                     const EndpointRow& row) {
  return counters != nullptr ? counters->Find(row) : std::nullopt;
}

template <typename Field>
[[nodiscard]] std::weak_ordering CompareCounts(const NetworkCounterTable* counters,
                                               const EndpointRow& left, const EndpointRow& right,
                                               Field field) {
  const std::optional<EndpointCounts> a = CountsOf(counters, left);
  const std::optional<EndpointCounts> b = CountsOf(counters, right);
  if (!a || !b) {
    return a.has_value() <=> b.has_value();
  }
  return std::invoke(field, *a) <=> std::invoke(field, *b);
}

[[nodiscard]] std::weak_ordering Compare(const EndpointRow& left, const EndpointRow& right,
                                         snapshot::NetworkColumn column,
                                         const NetworkCounterTable* counters) {
  using snapshot::NetworkColumn;
  switch (column) {
    case NetworkColumn::kProcess:
      return native::CompareIgnoringCase(left.process_name, right.process_name);
    case NetworkColumn::kPid:
      return left.pid <=> right.pid;
    case NetworkColumn::kService:
      return native::CompareIgnoringCase(left.service, right.service);
    case NetworkColumn::kProtocol:
      return snapshot::FamilyOf(left) <=> snapshot::FamilyOf(right);
    case NetworkColumn::kLocal:
      return std::tie(left.local_address, left.local_port) <=>
             std::tie(right.local_address, right.local_port);
    case NetworkColumn::kRemote:
      return std::tie(left.remote_address, left.remote_port) <=>
             std::tie(right.remote_address, right.remote_port);
    case NetworkColumn::kState:
      return left.state <=> right.state;
    case NetworkColumn::kCreated:
      return left.created <=> right.created;
    case NetworkColumn::kSent:
      return CompareCounts(counters, left, right, &EndpointCounts::bytes_sent);
    case NetworkColumn::kReceived:
      return CompareCounts(counters, left, right, &EndpointCounts::bytes_received);
    case NetworkColumn::kSendRate:
      return CompareCounts(counters, left, right, &EndpointCounts::send_rate);
    case NetworkColumn::kReceiveRate:
      return CompareCounts(counters, left, right, &EndpointCounts::receive_rate);
    case NetworkColumn::kPacketsSent:
      return CompareCounts(counters, left, right, &EndpointCounts::packets_sent);
    case NetworkColumn::kPacketsReceived:
      return CompareCounts(counters, left, right, &EndpointCounts::packets_received);
  }
  return std::weak_ordering::equivalent;
}

}  // namespace

bool Passes(const NetworkFilter& filter, const EndpointRow& row) {
  const bool tcp = row.protocol == snapshot::Protocol::kTcp;
  if ((tcp && !filter.tcp) || (!tcp && !filter.udp) ||
      (tcp && row.state == snapshot::TcpState::kListen && !filter.listening)) {
    return false;
  }
  if ((filter.pid && row.pid != *filter.pid) ||
      (!filter.process.empty() && !HasPrefix(row.process_name, filter.process))) {
    return false;
  }
  return filter.text.empty() || MatchesText(row, filter.text);
}

NetworkRows ArrangeEndpoints(const NetworkArrangeRequest& request) {
  NetworkRows arranged{.snapshot = request.snapshot, .previous = request.previous};
  if (!request.snapshot) {
    return arranged;
  }
  // By row, not by key or id: each id marks as many rows as `Diff` reported for it.
  IdCounts added;
  IdCounts changed;
  IdCounts closed;
  if (request.previous) {
    const snapshot::EndpointDiff diff = snapshot::Diff(*request.previous, *request.snapshot);
    added = CountOf(diff.added);
    changed = CountOf(diff.changed);
    closed = CountOf(diff.closed);
  }
  for (const EndpointRow& row : request.snapshot->rows) {
    const EndpointId id = snapshot::IdOf(row);
    EndpointMark mark = EndpointMark::kNone;
    if (TakeMark(added, id)) {
      mark = EndpointMark::kNew;
    } else if (TakeMark(changed, id)) {
      mark = EndpointMark::kChanged;
    }
    if (!Passes(request.filter, row)) {
      continue;
    }
    if (mark == EndpointMark::kNew) {
      ++arranged.added;
    } else if (mark == EndpointMark::kChanged) {
      ++arranged.changed;
    }
    arranged.rows.push_back({.row = row, .mark = mark});
    ++arranged.endpoints;
  }
  if (request.previous) {
    for (const EndpointRow& row : request.previous->rows) {
      if (TakeMark(closed, snapshot::IdOf(row)) && Passes(request.filter, row)) {
        arranged.rows.push_back({.row = row, .mark = EndpointMark::kClosed});
        ++arranged.closed;
      }
    }
  }
  // A closed row goes before the rows of its key in `snapshot`, which stay in creation order.
  std::ranges::stable_sort(
      arranged.rows, [](const ShownEndpoint& left, const ShownEndpoint& right) {
        const auto order = snapshot::KeyOf(left.row) <=> snapshot::KeyOf(right.row);
        if (order != 0) {
          return order < 0;
        }
        return left.mark == EndpointMark::kClosed && right.mark != EndpointMark::kClosed;
      });
  if (request.order) {
    // Stable: rows equal in the column keep the key order, either direction.
    const NetworkOrder order = *request.order;
    const NetworkCounterTable* counters = request.counters.get();
    std::ranges::stable_sort(
        arranged.rows, [order, counters](const ShownEndpoint& left, const ShownEndpoint& right) {
          const std::weak_ordering compared = Compare(left.row, right.row, order.column, counters);
          return order.descending ? compared > 0 : compared < 0;
        });
  }
  return arranged;
}

}  // namespace qi::services::detail
