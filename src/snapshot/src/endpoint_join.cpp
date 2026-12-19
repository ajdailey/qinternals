#include "endpoint_join.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace qi::snapshot::detail {
namespace {

constexpr std::uint32_t kLastTcpState = 12;  // MIB_TCP_STATE_DELETE_TCB

[[nodiscard]] IpAddress AddressOf(const native::IpEndpoint& endpoint) {
  return {.ipv6 = endpoint.ipv6, .bytes = endpoint.address, .scope_id = endpoint.scope_id};
}

[[nodiscard]] bool IsTcp(native::EndpointFamily family) noexcept {
  return family == native::EndpointFamily::kTcp4 || family == native::EndpointFamily::kTcp6;
}

}  // namespace

EndpointRow RowOf(const native::EndpointEntry& entry) {
  const bool tcp = IsTcp(entry.family);
  EndpointRow row;
  row.protocol = tcp ? Protocol::kTcp : Protocol::kUdp;
  row.local_address = AddressOf(entry.local);
  row.local_port = entry.local.port;
  row.remote_address = AddressOf(entry.remote);
  row.remote_port = entry.remote.port;
  row.state = tcp && entry.state >= 1 && entry.state <= kLastTcpState
                  ? static_cast<TcpState>(entry.state)
                  : TcpState::kNone;
  row.pid = entry.pid;
  row.created = entry.create_time;
  return row;
}

void JoinOwners(std::span<EndpointRow> rows, std::span<const ProcessRow> processes) {
  std::vector<const ProcessRow*> by_key;
  by_key.reserve(processes.size());
  for (const ProcessRow& process : processes) {
    by_key.push_back(&process);
  }
  std::ranges::sort(by_key, {}, [](const ProcessRow* process) { return process->key; });
  for (EndpointRow& row : rows) {
    row.owner.reset();
    row.process_name.clear();
    row.owner_exited = false;
    if (row.pid == 0) {
      continue;
    }
    const auto [first, last] = std::ranges::equal_range(
        by_key, row.pid, {}, [](const ProcessRow* process) { return process->key.pid; });
    const ProcessRow* owner = nullptr;
    for (auto it = first; it != last; ++it) {  // By create time: the last that fits is the newest.
      const ProcessRow* process = *it;
      if (row.created == 0 || process->key.create_time == 0 ||
          process->key.create_time <= row.created) {
        owner = process;
      }
    }
    if (owner == nullptr) {
      row.owner_exited = true;
      continue;
    }
    row.owner = owner->key;
    row.process_name = owner->name;
  }
}

}  // namespace qi::snapshot::detail
