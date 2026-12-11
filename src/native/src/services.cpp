#include "qi/native/services.h"

#include <wil/resource.h>
#include <windows.h>
// winsvc.h needs windows.h first.
#include <winsvc.h>

#include <cstddef>
#include <expected>
#include <span>
#include <vector>

namespace qi::native {
namespace {

// The largest buffer EnumServicesStatusExW takes (Documented).
constexpr std::size_t kServiceBuffer = std::size_t{256} << 10U;

}  // namespace

Result<std::vector<ServiceProcess>> ActiveServices() {
  const wil::unique_schandle manager(
      OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE));
  if (!manager) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"OpenSCManagerW"));
  }
  std::vector<ServiceProcess> services;
  // ENUM_SERVICE_STATUS_PROCESSW holds pointers: the buffer is pointer-aligned.
  std::vector<void*> buffer(kServiceBuffer / sizeof(void*));
  DWORD resume = 0;
  for (bool more = true; more;) {
    DWORD needed = 0;
    DWORD count = 0;
    const BOOL complete = EnumServicesStatusExW(
        manager.get(), SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE,
        reinterpret_cast<BYTE*>(buffer.data()), static_cast<DWORD>(kServiceBuffer), &needed, &count,
        &resume, nullptr);
    const DWORD error = complete != FALSE ? ERROR_SUCCESS : GetLastError();
    if (error != ERROR_SUCCESS && error != ERROR_MORE_DATA) {
      return std::unexpected(Error::Win32(error, L"EnumServicesStatusExW"));
    }
    const std::span entries(reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(buffer.data()),
                            count);
    for (const ENUM_SERVICE_STATUS_PROCESSW& entry : entries) {
      const DWORD pid = entry.ServiceStatusProcess.dwProcessId;
      if (pid != 0 && entry.lpServiceName != nullptr) {
        services.push_back({.pid = pid, .name = entry.lpServiceName});
      }
    }
    // ERROR_MORE_DATA: the next call goes on from `resume`. None returned would repeat for ever.
    more = error == ERROR_MORE_DATA && count != 0;
  }
  return services;
}

}  // namespace qi::native
