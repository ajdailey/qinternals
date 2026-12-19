#include "network_arrange.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "qi/native/text.h"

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
  return arranged;
}

}  // namespace qi::services::detail
