#pragma once

#include <chrono>
#include <memory>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/values.h"

namespace qi::native {

// The physical disks' performance counters, read through handles kept open between reads. Each
// GUID_DEVINTERFACE_DISK interface (CM_Get_Device_Interface_ListW) opens with access 0 and
// FILE_SHARE_READ | FILE_SHARE_WRITE, which needs no elevation. One thread at a time.
class DiskCounters {
 public:
  DiskCounters();
  DiskCounters(const DiskCounters&) = delete;
  DiskCounters& operator=(const DiskCounters&) = delete;
  DiskCounters(DiskCounters&&) noexcept;
  DiskCounters& operator=(DiskCounters&&) noexcept;
  ~DiskCounters();

  // IOCTL_DISK_PERFORMANCE on each disk. The disks are listed and opened again on the first read,
  // after a failed read, and once kDiskRelist has passed since the last listing, so an added or
  // removed disk shows. A disk that fails to open or read after a fresh listing is left out. Fails
  // only when the listing fails.
  [[nodiscard]] Result<std::vector<DiskReading>> Read(std::chrono::steady_clock::time_point now);

 private:
  struct State;
  std::unique_ptr<State> state_;
};

inline constexpr std::chrono::seconds kDiskRelist{10};

// GetIfTable2: one row per network interface, filter layers included.
[[nodiscard]] Result<std::vector<AdapterReading>> ReadAdapters();

}  // namespace qi::native
