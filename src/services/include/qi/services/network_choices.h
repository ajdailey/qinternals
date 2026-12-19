#pragma once

#include <optional>

#include "qi/services/network_service.h"
#include "qi/snapshot/network_columns.h"

namespace qi::services {

// What the Network tab keeps between runs.
struct NetworkViewChoice {
  bool resolve = true;  // Options > Resolve Addresses.
  snapshot::NetworkLayout columns{};
  std::optional<NetworkOrder> order{};  // None: key order.

  friend bool operator==(const NetworkViewChoice&, const NetworkViewChoice&) = default;
};

// Where a network list saves the choices the user makes: SettingsService in qinternals.exe; qi
// network, which keeps none, saves nothing. Called on the controller thread.
class NetworkChoices {
 public:
  NetworkChoices() = default;
  NetworkChoices(const NetworkChoices&) = delete;
  NetworkChoices& operator=(const NetworkChoices&) = delete;
  NetworkChoices(NetworkChoices&&) = delete;
  NetworkChoices& operator=(NetworkChoices&&) = delete;

  // Continuous: saves `resolve` as network.resolve.
  virtual void SaveResolve(bool resolve) = 0;
  // Continuous: saves the columns and the sort as network.columns and network.order.
  virtual void SaveNetworkColumns(const snapshot::NetworkLayout& columns,
                                  const std::optional<NetworkOrder>& order) = 0;

 protected:
  ~NetworkChoices() = default;
};

}  // namespace qi::services
