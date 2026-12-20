#include "qi/native/system_totals.h"

// clang-format off
#include <winsock2.h>
#include <ws2tcpip.h>
// iphlpapi.h needs winsock2.h first; wil defines unique_mib_iftable once netioapi.h is in.
#include <iphlpapi.h>
#include <wil/resource.h>
// GUID_DEVINTERFACE_DISK is defined here, not imported.
#include <initguid.h>
#include <cfgmgr32.h>
#include <winioctl.h>
// clang-format on

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace qi::native {
namespace {

constexpr int kListAttempts = 4;  // The list can grow between the size query and the read.

[[nodiscard]] Error ConfigRetError(CONFIGRET result, std::wstring_view operation) {
  return Error::Win32(CM_MapCrToWin32Err(result, ERROR_GEN_FAILURE),
                      std::format(L"{} (CONFIGRET {})", operation, result));
}

}  // namespace

Result<std::vector<std::wstring>> WindowsDiskDevices::List() {
  GUID disk = GUID_DEVINTERFACE_DISK;
  std::vector<wchar_t> list;
  CONFIGRET result = CR_BUFFER_SMALL;
  for (int attempt = 0; attempt < kListAttempts && result == CR_BUFFER_SMALL; ++attempt) {
    ULONG length = 0;
    result = CM_Get_Device_Interface_List_SizeW(&length, &disk, nullptr,
                                                CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (result != CR_SUCCESS) {
      return std::unexpected(ConfigRetError(result, L"CM_Get_Device_Interface_List_SizeW(disk)"));
    }
    list.assign(length, L'\0');
    result = CM_Get_Device_Interface_ListW(&disk, nullptr, list.data(), length,
                                           CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
  }
  if (result != CR_SUCCESS) {
    return std::unexpected(ConfigRetError(result, L"CM_Get_Device_Interface_ListW(disk)"));
  }
  std::vector<std::wstring> paths;
  // A multi-string: each path ends in a null, and an empty string ends the list.
  const std::wstring_view all(list.data(), list.size());
  for (std::size_t at = 0; at < all.size() && all.at(at) != L'\0';) {
    const std::size_t end = std::min(all.find(L'\0', at), all.size());
    paths.emplace_back(all.substr(at, end - at));
    at = end + 1;
  }
  return paths;
}

std::optional<DiskReading> WindowsDiskDevices::Read(const std::wstring& path) {
  const wil::unique_hfile disk(CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                           nullptr, OPEN_EXISTING, 0, nullptr));
  if (!disk) {
    return std::nullopt;
  }
  DISK_PERFORMANCE performance{};
  DWORD returned = 0;
  if (DeviceIoControl(disk.get(), IOCTL_DISK_PERFORMANCE, nullptr, 0, &performance,
                      static_cast<DWORD>(sizeof(performance)), &returned, nullptr) == FALSE ||
      returned < sizeof(performance)) {
    return std::nullopt;
  }
  return DiskReading{.id = path,
                     .idle_time = performance.IdleTime.QuadPart,
                     .query_time = performance.QueryTime.QuadPart};
}

DiskCounters::DiskCounters() : DiskCounters(std::make_unique<WindowsDiskDevices>()) {}

Result<std::vector<AdapterReading>> ReadAdapters() {
  wil::unique_mib_iftable table;
  const DWORD status = GetIfTable2(table.put());
  if (status != NO_ERROR) {
    return std::unexpected(Error::Win32(status, L"GetIfTable2"));
  }
  const std::span<const MIB_IF_ROW2> rows(std::data(table.get()->Table), table.get()->NumEntries);
  std::vector<AdapterReading> readings;
  readings.reserve(rows.size());
  for (const MIB_IF_ROW2& row : rows) {
    readings.push_back(
        AdapterReading{.luid = row.InterfaceLuid.Value,
                       .in_octets = row.InOctets,
                       .out_octets = row.OutOctets,
                       .type = row.Type,
                       .up = row.OperStatus == IfOperStatusUp,
                       .connected = row.MediaConnectState == MediaConnectStateConnected,
                       .hardware = row.InterfaceAndOperStatusFlags.HardwareInterface != FALSE,
                       .filter = row.InterfaceAndOperStatusFlags.FilterInterface != FALSE});
  }
  return readings;
}

}  // namespace qi::native
