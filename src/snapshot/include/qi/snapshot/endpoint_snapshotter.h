#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <utility>

#include "qi/common/expected.h"
#include "qi/native/endpoints.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/sources.h"

namespace qi::snapshot {

// What an endpoint snapshot reads: the four tables, the owner lookup and the services database.
// Called from several threads at once.
class EndpointSource {
 public:
  EndpointSource() = default;
  EndpointSource(const EndpointSource&) = delete;
  EndpointSource& operator=(const EndpointSource&) = delete;
  EndpointSource(EndpointSource&&) = delete;
  EndpointSource& operator=(EndpointSource&&) = delete;
  virtual ~EndpointSource() = default;

  [[nodiscard]] virtual Result<native::EndpointTable> Read(native::EndpointFamily family) = 0;
  [[nodiscard]] virtual Result<native::OwnerModule> Owner(const native::EndpointEntry& entry) = 0;
  // The port's service name; empty when the database has none.
  [[nodiscard]] virtual Result<std::wstring> PortName(std::uint16_t port, bool udp) = 0;
};

// native::ReadEndpointTable from a first buffer of `first_buffer` bytes, native::ReadOwnerModule
// and native::PortServiceName, with Winsock started for the source's life. When Winsock does not
// start, every PortName fails with its error.
class SystemEndpointSource final : public EndpointSource {
 public:
  explicit SystemEndpointSource(std::size_t first_buffer = native::kFirstEndpointBuffer);

  [[nodiscard]] Result<native::EndpointTable> Read(native::EndpointFamily family) override;
  [[nodiscard]] Result<native::OwnerModule> Owner(const native::EndpointEntry& entry) override;
  [[nodiscard]] Result<std::wstring> PortName(std::uint16_t port, bool udp) override;

 private:
  std::size_t first_buffer_;
  Result<native::Winsock> winsock_;
};

// Takes endpoint snapshots: the four tables, a table that fails recorded in
// EndpointSnapshot::failures with its rows left out; each row's owner joined by PID to one process
// list read per snapshot; the owner module of a socket (EndpointId) absent from the previous
// snapshot looked up once and kept while the socket stays, a failed lookup as an empty name; the
// service names of the ports, each looked up once for the snapshotter's life. A TIME_WAIT row
// (PID 0) that SameSocket pairs with a connection row of the previous snapshot takes that row's
// PID, owner, process name and service while that owner is in this snapshot's process list, so it
// stays under its process; one with no earlier row, or whose owner has exited, keeps PID 0. A table
// that fails keeps its connection rows of the previous snapshot for the next one. Rows are sorted
// by IdOf. Take may run on several threads at once.
class EndpointSnapshotter {
 public:
  EndpointSnapshotter(std::unique_ptr<EndpointSource> source,
                      std::unique_ptr<ProcessList> processes,
                      std::unique_ptr<ProcessOpener> opener);

  // Fails only with ERROR_CANCELLED when `stop` is requested.
  [[nodiscard]] Result<std::shared_ptr<const EndpointSnapshot>> Take(const std::stop_token& stop);
  // Drops the connection rows kept for the next Take: a watch that stops calls it, so the first
  // snapshot after a pause in the snapshots pairs no TIME_WAIT row with a connection seen before
  // it. A Take running across the call keeps none of its connection rows.
  void ForgetConnections();

 private:
  std::unique_ptr<EndpointSource> source_;
  std::unique_ptr<ProcessList> processes_;
  ProcessHandleCache handles_;
  std::mutex mutex_;  // Guards the members below; held for no call.
  std::uint64_t sequence_ = 0;
  std::uint64_t forgotten_ = 0;                     // ForgetConnections calls.
  std::map<EndpointId, std::wstring> services_;     // Each socket of the last snapshot taken.
  std::map<EndpointKey, EndpointRow> connections_;  // Each TCP connection of the last snapshot.
  // Every port looked up: its name, or empty when it has none or the lookup failed.
  std::map<std::pair<Protocol, std::uint16_t>, std::wstring> port_names_;
};

}  // namespace qi::snapshot
