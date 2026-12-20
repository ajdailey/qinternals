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
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace qi::native {
namespace {

constexpr int kListAttempts = 4;  // The list can grow between the size query and the read.

struct OpenDisk {
  std::wstring path;
  wil::unique_hfile handle;
};

[[nodiscard]] Error ConfigRetError(CONFIGRET result, std::wstring_view operation) {
  return Error::Win32(CM_MapCrToWin32Err(result, ERROR_GEN_FAILURE),
                      std::format(L"{} (CONFIGRET {})", operation, result));
}

// The present disk interfaces' paths.
[[nodiscard]] Result<std::vector<std::wstring>> DiskInterfaces() {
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

[[nodiscard]] std::optional<DiskReading> ReadDisk(const OpenDisk& disk) {
  DISK_PERFORMANCE performance{};
  DWORD returned = 0;
  if (DeviceIoControl(disk.handle.get(), IOCTL_DISK_PERFORMANCE, nullptr, 0, &performance,
                      static_cast<DWORD>(sizeof(performance)), &returned, nullptr) == FALSE ||
      returned < sizeof(performance)) {
    return std::nullopt;
  }
  return DiskReading{.id = disk.path,
                     .idle_time = performance.IdleTime.QuadPart,
                     .query_time = performance.QueryTime.QuadPart};
}

}  // namespace

struct DiskCounters::State {
  std::vector<OpenDisk> disks;
  std::optional<std::chrono::steady_clock::time_point> listed;

  [[nodiscard]] Result<void> List(std::chrono::steady_clock::time_point now) {
    Result<std::vector<std::wstring>> paths = DiskInterfaces();
    if (!paths) {
      return std::unexpected(paths.error());
    }
    disks.clear();
    for (std::wstring& path : *paths) {
      wil::unique_hfile handle(CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                           nullptr, OPEN_EXISTING, 0, nullptr));
      if (handle) {
        disks.push_back(OpenDisk{.path = std::move(path), .handle = std::move(handle)});
      }
    }
    listed = now;
    return {};
  }

  // Each disk's reading; false when one failed.
  [[nodiscard]] bool ReadAll(std::vector<DiskReading>& readings) const {
    bool all = true;
    readings.clear();
    for (const OpenDisk& disk : disks) {
      if (std::optional<DiskReading> reading = ReadDisk(disk)) {
        readings.push_back(*std::move(reading));
      } else {
        all = false;
      }
    }
    return all;
  }
};

DiskCounters::DiskCounters() : state_(std::make_unique<State>()) {}
DiskCounters::DiskCounters(DiskCounters&&) noexcept = default;
DiskCounters& DiskCounters::operator=(DiskCounters&&) noexcept = default;
DiskCounters::~DiskCounters() = default;

Result<std::vector<DiskReading>> DiskCounters::Read(std::chrono::steady_clock::time_point now) {
  bool fresh = false;
  if (!state_->listed || now - *state_->listed >= kDiskRelist) {
    if (Result<void> listed = state_->List(now); !listed) {
      return std::unexpected(listed.error());
    }
    fresh = true;
  }
  std::vector<DiskReading> readings;
  if (!state_->ReadAll(readings) && !fresh) {
    if (Result<void> listed = state_->List(now); !listed) {
      return std::unexpected(listed.error());
    }
    static_cast<void>(state_->ReadAll(readings));
  }
  return readings;
}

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
