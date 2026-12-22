#pragma once

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/values.h"

namespace qi::native {

// The disk listing and per-disk read that DiskCounters goes through.
class DiskDevices {
 public:
  DiskDevices() = default;
  DiskDevices(const DiskDevices&) = delete;
  DiskDevices& operator=(const DiskDevices&) = delete;
  DiskDevices(DiskDevices&&) = delete;
  DiskDevices& operator=(DiskDevices&&) = delete;
  virtual ~DiskDevices() = default;

  // The present disks' interface paths.
  [[nodiscard]] virtual Result<std::vector<std::wstring>> List() = 0;
  // The counters of the disk at `path`; nullopt when it fails to open or read. Holds no handle
  // after it returns.
  [[nodiscard]] virtual std::optional<DiskReading> Read(const std::wstring& path) = 0;
};

// List: the GUID_DEVINTERFACE_DISK interfaces (CM_Get_Device_Interface_ListW). Read: opens the
// interface with access 0 and FILE_SHARE_READ | FILE_SHARE_WRITE, which needs no elevation, sends
// IOCTL_DISK_PERFORMANCE and closes the handle.
class WindowsDiskDevices final : public DiskDevices {
 public:
  [[nodiscard]] Result<std::vector<std::wstring>> List() override;
  [[nodiscard]] std::optional<DiskReading> Read(const std::wstring& path) override;
};

// The physical disks' performance counters. Keeps the disk list, not handles, so a removable disk
// can be ejected between reads. One thread at a time.
class DiskCounters {
 public:
  // Over WindowsDiskDevices.
  DiskCounters();
  explicit DiskCounters(std::unique_ptr<DiskDevices> devices);

  // Lists the disks on the first read and once kDiskRelist has passed since the last listing,
  // then reads each listed disk. A disk that fails to open or read is left out of this read and
  // does not start a listing. Fails only when a listing fails.
  [[nodiscard]] Result<std::vector<DiskReading>> Read(std::chrono::steady_clock::time_point now);

 private:
  std::unique_ptr<DiskDevices> devices_;
  std::vector<std::wstring> paths_;
  std::optional<std::chrono::steady_clock::time_point> listed_;
};

inline constexpr std::chrono::seconds kDiskRelist{10};

// GetIfTable2: one row per network interface, filter layers included.
[[nodiscard]] Result<std::vector<AdapterReading>> ReadAdapters();

}  // namespace qi::native
