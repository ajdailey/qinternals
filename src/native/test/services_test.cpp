#include "qi/native/services.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>
// winsvc.h needs windows.h first.
#include <winsvc.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <vector>

namespace qi::native {
namespace {

// The process the service control manager names for one service, EventLog, which always runs.
TEST(ActiveServicesTest, EventLogMapsToItsPid) {
  const wil::unique_schandle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
  ASSERT_TRUE(manager);
  const wil::unique_schandle service(
      OpenServiceW(manager.get(), L"EventLog", SERVICE_QUERY_STATUS));
  ASSERT_TRUE(service);
  std::array<BYTE, sizeof(SERVICE_STATUS_PROCESS)> bytes{};
  DWORD needed = 0;
  ASSERT_NE(QueryServiceStatusEx(service.get(), SC_STATUS_PROCESS_INFO, bytes.data(),
                                 static_cast<DWORD>(bytes.size()), &needed),
            FALSE);
  const auto status = std::bit_cast<SERVICE_STATUS_PROCESS>(bytes);
  const Result<std::vector<ServiceProcess>> services = ActiveServices();
  ASSERT_TRUE(services) << services.error().ToString();
  const auto found = std::ranges::find(*services, L"EventLog", &ServiceProcess::name);
  ASSERT_NE(found, services->end());
  EXPECT_EQ(found->pid, status.dwProcessId);
  EXPECT_TRUE(
      std::ranges::none_of(*services, [](const ServiceProcess& one) { return one.pid == 0; }));
}

}  // namespace
}  // namespace qi::native
