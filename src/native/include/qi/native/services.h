#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "qi/common/expected.h"

namespace qi::native {

// A Win32 service that has a process, and that process.
struct ServiceProcess {
  std::uint32_t pid = 0;
  std::wstring name;  // The service name, not its display name.

  friend bool operator==(const ServiceProcess&, const ServiceProcess&) = default;
};

// The active Win32 services with a process (EnumServicesStatusExW), from a service control manager
// handle opened and closed by the call. The system leaves out, with no error, a service this
// process may not query. Blocks on the service control manager: call it on a worker.
[[nodiscard]] Result<std::vector<ServiceProcess>> ActiveServices();

}  // namespace qi::native
