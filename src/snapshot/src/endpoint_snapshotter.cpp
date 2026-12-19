#include "qi/snapshot/endpoint_snapshotter.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "endpoint_join.h"
#include "qi/common/process_key.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {
namespace {

constexpr std::array kFamilies{native::EndpointFamily::kTcp4, native::EndpointFamily::kTcp6,
                               native::EndpointFamily::kUdp4, native::EndpointFamily::kUdp6};

[[nodiscard]] EndpointFamily FamilyOf(native::EndpointFamily family) noexcept {
  switch (family) {
    case native::EndpointFamily::kTcp4:
      return EndpointFamily::kTcp4;
    case native::EndpointFamily::kTcp6:
      return EndpointFamily::kTcp6;
    case native::EndpointFamily::kUdp4:
      return EndpointFamily::kUdp4;
    case native::EndpointFamily::kUdp6:
      return EndpointFamily::kUdp6;
  }
  return EndpointFamily::kTcp4;
}

[[nodiscard]] Error Canceled() {
  return Error::Win32(kErrorCancelled, L"endpoint snapshot canceled");
}

using PortKey = std::pair<Protocol, std::uint16_t>;

}  // namespace

SystemEndpointSource::SystemEndpointSource(std::size_t first_buffer)
    : first_buffer_(first_buffer), winsock_(native::Winsock::Start()) {}

Result<native::EndpointTable> SystemEndpointSource::Read(native::EndpointFamily family) {
  return native::ReadEndpointTable(family, first_buffer_);
}

Result<native::OwnerModule> SystemEndpointSource::Owner(const native::EndpointEntry& entry) {
  return native::ReadOwnerModule(entry);
}

Result<std::wstring> SystemEndpointSource::PortName(std::uint16_t port, bool udp) {
  if (!winsock_) {
    return std::unexpected(winsock_.error());
  }
  return native::PortServiceName(port, udp);
}

EndpointSnapshotter::EndpointSnapshotter(std::unique_ptr<EndpointSource> source,
                                         std::unique_ptr<ProcessList> processes,
                                         std::unique_ptr<ProcessOpener> opener)
    : source_(std::move(source)), processes_(std::move(processes)), handles_(std::move(opener)) {}

Result<std::shared_ptr<const EndpointSnapshot>> EndpointSnapshotter::Take(
    const std::stop_token& stop) {
  // A ForgetConnections during this Take leaves connections_ as it set them.
  std::uint64_t forgotten = 0;
  {
    const std::scoped_lock lock(mutex_);
    forgotten = forgotten_;
  }
  auto snapshot = std::make_shared<EndpointSnapshot>();
  snapshot->taken = std::chrono::system_clock::now();
  std::vector<native::EndpointEntry> entries;  // Parallel to the rows until they are sorted.
  for (const native::EndpointFamily family : kFamilies) {
    if (stop.stop_requested()) {
      return std::unexpected(Canceled());
    }
    Result<native::EndpointTable> table = source_->Read(family);
    if (!table) {
      snapshot->failures.push_back({.family = FamilyOf(family), .error = table.error()});
      continue;
    }
    for (const native::EndpointEntry& entry : table->rows) {
      snapshot->rows.push_back(detail::RowOf(entry));
      entries.push_back(entry);
    }
  }

  // One process list for every row's owner. A list that opens processes keeps no handle after it.
  const Result<RawProcesses> processes = processes_->Take(handles_);
  handles_.Clear();
  if (processes) {
    detail::JoinOwners(snapshot->rows, processes->rows);
  } else {
    snapshot->owners_failure = processes.error();
  }

  // Owner modules: a socket the last snapshot had keeps its name.
  std::vector<std::size_t> unknown;
  {
    const std::scoped_lock lock(mutex_);
    for (std::size_t i = 0; i < snapshot->rows.size(); ++i) {
      EndpointRow& row = snapshot->rows.at(i);
      const auto known = services_.find(IdOf(row));
      if (known != services_.end()) {
        row.service = known->second;
      } else if (row.pid != 0) {
        unknown.push_back(i);
      }
    }
  }
  for (const std::size_t i : unknown) {
    if (stop.stop_requested()) {
      return std::unexpected(Canceled());
    }
    const Result<native::OwnerModule> owner = source_->Owner(entries.at(i));
    snapshot->rows.at(i).service = owner ? owner->name : std::wstring();
  }

  // A TIME_WAIT row reads PID 0: it takes the owner of the connection row it follows while that
  // process is still in this snapshot's list, so a reused PID never shows it under another process.
  {
    const std::scoped_lock lock(mutex_);
    const auto running = [&processes](const std::optional<ProcessKey>& owner) {
      return owner && processes && std::ranges::contains(processes->rows, *owner, &ProcessRow::key);
    };
    for (EndpointRow& row : snapshot->rows) {
      if (row.protocol != Protocol::kTcp || row.state != TcpState::kTimeWait || row.pid != 0) {
        continue;
      }
      const auto earlier = connections_.find(KeyOf(row));
      if (earlier != connections_.end() && SameSocket(earlier->second, row) &&
          running(earlier->second.owner)) {
        row.pid = earlier->second.pid;
        row.owner = earlier->second.owner;
        row.process_name = earlier->second.process_name;
        row.owner_exited = earlier->second.owner_exited;
        row.service = earlier->second.service;
      }
    }
  }

  // Port names: each port looked up once.
  std::set<PortKey> ports;
  for (const EndpointRow& row : snapshot->rows) {
    ports.emplace(row.protocol, row.local_port);
    if (row.remote_port != 0) {
      ports.emplace(row.protocol, row.remote_port);
    }
  }
  std::vector<PortKey> missing;
  {
    const std::scoped_lock lock(mutex_);
    std::ranges::copy_if(ports, std::back_inserter(missing),
                         [this](const PortKey& port) { return !port_names_.contains(port); });
  }
  std::map<PortKey, std::wstring> found;
  for (const PortKey& port : missing) {
    const Result<std::wstring> name = source_->PortName(port.second, port.first == Protocol::kUdp);
    found.emplace(port, name.value_or(std::wstring()));
  }

  std::ranges::stable_sort(snapshot->rows, {}, [](const EndpointRow& row) { return IdOf(row); });
  const std::scoped_lock lock(mutex_);
  port_names_.merge(found);
  for (const PortKey& port : ports) {  // In order: the names come out sorted.
    const auto name = port_names_.find(port);
    if (name != port_names_.end() && !name->second.empty()) {
      snapshot->port_names.push_back(
          {.protocol = port.first, .port = port.second, .name = name->second});
    }
  }
  std::map<EndpointId, std::wstring> services;
  for (const EndpointRow& row : snapshot->rows) {
    services.emplace(IdOf(row), row.service);
  }
  services_ = std::move(services);
  snapshot->sequence = ++sequence_;
  if (forgotten != forgotten_) {
    return std::shared_ptr<const EndpointSnapshot>(std::move(snapshot));
  }
  // A table that failed keeps its connections of the snapshot before, for its TIME_WAIT rows.
  std::map<EndpointKey, EndpointRow> connections;
  for (const auto& [key, row] : connections_) {
    if (snapshot->Failed(FamilyOf(row))) {
      connections.emplace(key, row);
    }
  }
  for (const EndpointRow& row : snapshot->rows) {
    if (row.protocol == Protocol::kTcp && row.state != TcpState::kListen) {
      connections.insert_or_assign(KeyOf(row), row);
    }
  }
  connections_ = std::move(connections);
  return std::shared_ptr<const EndpointSnapshot>(std::move(snapshot));
}

void EndpointSnapshotter::ForgetConnections() {
  const std::scoped_lock lock(mutex_);
  connections_.clear();
  ++forgotten_;
}

}  // namespace qi::snapshot
