#pragma once

#include <chrono>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "qi/native/devices.h"
#include "qi/paths/path_map.h"

namespace qi::paths {

// The devices of this computer's fixed, removable, CD-ROM and RAM disk volumes, by name
// ("HarddiskVolume3"):
// the devices under \Device\ whose files stay on this computer. Read at the first call, and again,
// at most once per `min_refresh`, when a name is not among them: a volume mounted later. Any
// thread; the read runs outside the lock.
class LocalDevices {
 public:
  using Read = std::function<std::vector<native::VolumeDevice>()>;
  explicit LocalDevices(Read read, std::chrono::milliseconds min_refresh = kMinRebuildInterval);

  [[nodiscard]] bool Contains(std::wstring_view name);

  // Over native::QueryVolumeDevices, for the program's life.
  [[nodiscard]] static LocalDevices& System();

  struct IgnoringCase {
    using is_transparent = void;
    [[nodiscard]] bool operator()(std::wstring_view left, std::wstring_view right) const;
  };

 private:
  Read read_;
  std::chrono::milliseconds min_refresh_;
  std::mutex mutex_;  // Guards the members below.
  std::set<std::wstring, IgnoringCase> names_;
  std::chrono::steady_clock::time_point read_at_{};
  bool read_once_ = false;
};

}  // namespace qi::paths
