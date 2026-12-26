#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/devices.h"

namespace qi::paths {

// What a PathMap is built from.
struct DeviceTable {
  std::vector<native::DriveDevice> drives;
  std::wstring windows_directory;  // Empty when unknown: \SystemRoot stays unmapped.
  std::wstring user_sid;           // Empty when unknown: HKCU and HKCR stay unmapped.
};

// The seam a PathMap reads its table through; tests substitute a fixed table.
class DeviceSource {
 public:
  DeviceSource() = default;
  DeviceSource(const DeviceSource&) = delete;
  DeviceSource& operator=(const DeviceSource&) = delete;
  DeviceSource(DeviceSource&&) = delete;
  DeviceSource& operator=(DeviceSource&&) = delete;
  virtual ~DeviceSource() = default;

  [[nodiscard]] virtual DeviceTable Read() = 0;
};

// QueryDosDeviceW over A: to Z:, GetWindowsDirectoryW and the process token's user.
class SystemDeviceSource final : public DeviceSource {
 public:
  [[nodiscard]] DeviceTable Read() override;
};

enum class PathStyle : std::uint8_t {
  kDisplay,  // Drive letters, UNC, HKLM/HKCU/HKCR/HKU.
  kNt,       // The NT path unchanged (the Show NT Paths option).
};

inline constexpr std::chrono::milliseconds kMinRebuildInterval{1000};

namespace detail {
struct PathTable;
}  // namespace detail

// Translates between NT paths and the Win32 and registry forms an operator reads. Built from its
// DeviceSource at construction; a miss (an NT path under \Device\ that no prefix covers, or a
// drive letter with no device) rebuilds the table, at most once per `min_rebuild`, and retries.
// Thread-safe: any number of threads call it at once; a rebuild runs on the thread that missed,
// outside the lock the readers take, and a concurrent miss waits for it and uses its table. A
// rebuild queries 26 DOS devices and the process token: call ToDisplay and ToNt from a worker,
// never the UI thread.
//
// NT prefixes, longest match first, on whole path components, ignoring case:
//   \Device\HarddiskVolume3 -> C:           (every drive letter's device)
//   \Device\Mup, \Device\LanmanRedirector -> \ (UNC: \\server\share)
//   \??\, \DosDevices\, \GLOBAL??\ -> the DOS form (C:\..., \\server\..., \\?\Volume{...}\...)
//   \REGISTRY\MACHINE -> HKLM, \REGISTRY\USER\<own SID> -> HKCU,
//   \REGISTRY\USER\<own SID>_Classes -> HKCR, \REGISTRY\USER -> HKU
//   \SystemRoot -> the Windows directory
class PathMap {
 public:
  explicit PathMap(std::unique_ptr<DeviceSource> source,
                   std::chrono::milliseconds min_rebuild = kMinRebuildInterval);

  // The display form of `nt_path`, or `nt_path` unchanged under kNt or when no prefix covers it.
  [[nodiscard]] std::wstring ToDisplay(std::wstring_view nt_path,
                                       PathStyle style = PathStyle::kDisplay) const;
  // The NT form of a Win32 path (drive, UNC, \\?\ and \\.\ forms) or a registry path under
  // HKLM, HKCU, HKCR or HKU. A substituted drive resolves to its target's device. Fails with
  // ERROR_PATH_NOT_FOUND for a drive letter with no device, ERROR_BAD_PATHNAME for a relative
  // path or an unknown root.
  [[nodiscard]] Result<std::wstring> ToNt(std::wstring_view win32_path) const;

  // What the table now in use was built from.
  [[nodiscard]] DeviceTable Devices() const;

  // How many times the table was rebuilt after construction.
  [[nodiscard]] std::size_t rebuilds() const noexcept { return rebuilds_.load(); }

 private:
  [[nodiscard]] std::shared_ptr<const detail::PathTable> Current() const;
  // After a miss in `missed`: waits for a rebuild in progress, then rebuilds when `missed` is still
  // the table and at least min_rebuild_ old. True when there is a newer table to retry with.
  [[nodiscard]] bool RebuiltSince(const std::shared_ptr<const detail::PathTable>& missed) const;

  std::unique_ptr<DeviceSource> source_;
  std::chrono::milliseconds min_rebuild_;
  mutable std::mutex table_mutex_;  // Guards table_; held only to copy or swap the pointer.
  mutable std::shared_ptr<const detail::PathTable> table_;
  mutable std::mutex rebuild_mutex_;  // Held by the one rebuilding thread; guards last_build_.
  mutable std::chrono::steady_clock::time_point last_build_;
  mutable std::atomic<std::size_t> rebuilds_{0};
};

}  // namespace qi::paths
