#include "qi/paths/local_devices.h"

#include <windows.h>

#include <chrono>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/native/devices.h"
#include "qi/native/text.h"

namespace qi::paths {
namespace {

constexpr std::wstring_view kDevice = L"\\Device\\";

}  // namespace

bool LocalDevices::IgnoringCase::operator()(std::wstring_view left, std::wstring_view right) const {
  return native::CompareIgnoringCase(left, right) < 0;
}

namespace {

[[nodiscard]] auto NamesOf(const std::vector<native::VolumeDevice>& volumes) {
  std::set<std::wstring, LocalDevices::IgnoringCase> names;
  for (const native::VolumeDevice& volume : volumes) {
    const bool local = volume.drive_type == DRIVE_FIXED || volume.drive_type == DRIVE_REMOVABLE ||
                       volume.drive_type == DRIVE_CDROM || volume.drive_type == DRIVE_RAMDISK;
    if (local && native::EqualsIgnoringCase(
                     std::wstring_view(volume.device).substr(0, kDevice.size()), kDevice)) {
      names.insert(volume.device.substr(kDevice.size()));
    }
  }
  return names;
}

}  // namespace

LocalDevices::LocalDevices(Read read, std::chrono::milliseconds min_refresh)
    : read_(std::move(read)), min_refresh_(min_refresh) {}

bool LocalDevices::Contains(std::wstring_view name) {
  const auto now = std::chrono::steady_clock::now();
  {
    const std::scoped_lock lock(mutex_);
    if (names_.contains(name)) {
      return true;
    }
    if (read_once_ && now - read_at_ < min_refresh_) {
      return false;
    }
    read_once_ = true;
    read_at_ = now;
  }
  auto names = NamesOf(read_());
  const std::scoped_lock lock(mutex_);
  names_ = std::move(names);
  return names_.contains(name);
}

LocalDevices& LocalDevices::System() {
  static LocalDevices devices(&native::QueryVolumeDevices);
  return devices;
}

}  // namespace qi::paths
