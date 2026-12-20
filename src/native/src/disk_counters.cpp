#include <chrono>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/native/system_totals.h"

namespace qi::native {

DiskCounters::DiskCounters(std::unique_ptr<DiskDevices> devices) : devices_(std::move(devices)) {}

Result<std::vector<DiskReading>> DiskCounters::Read(std::chrono::steady_clock::time_point now) {
  if (!listed_ || now - *listed_ >= kDiskRelist) {
    Result<std::vector<std::wstring>> paths = devices_->List();
    if (!paths) {
      return std::unexpected(paths.error());
    }
    paths_ = *std::move(paths);
    listed_ = now;
  }
  std::vector<DiskReading> readings;
  readings.reserve(paths_.size());
  for (const std::wstring& path : paths_) {
    if (std::optional<DiskReading> reading = devices_->Read(path)) {
      readings.push_back(*std::move(reading));
    }
  }
  return readings;
}

}  // namespace qi::native
