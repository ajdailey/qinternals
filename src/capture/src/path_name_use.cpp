#include "path_name_use.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "qi/capture/capture_file.h"
#include "qi/capture/qic_writer.h"
#include "qi/native/text.h"
#include "qic_format.h"

namespace qi::capture::detail {
namespace {

constexpr std::wstring_view kDevices = L"\\Device\\";
// Shown as \\server\share without a drive.
constexpr std::array<std::wstring_view, 2> kNetwork{L"\\Device\\Mup",
                                                    L"\\Device\\LanmanRedirector"};
constexpr std::wstring_view kSystemRoot = L"\\SystemRoot";
constexpr std::wstring_view kUsers = L"\\REGISTRY\\USER\\";
constexpr std::wstring_view kClasses = L"_Classes";

[[nodiscard]] bool StartsWith(std::wstring_view text, std::wstring_view prefix) {
  return text.size() >= prefix.size() &&
         native::EqualsIgnoringCase(text.substr(0, prefix.size()), prefix);
}

// `prefix` is `path` or a folder on its way.
[[nodiscard]] bool Covers(std::wstring_view path, std::wstring_view prefix) {
  return StartsWith(path, prefix) &&
         (path.size() == prefix.size() || path.at(prefix.size()) == L'\\');
}

}  // namespace

PathNameUse::PathNameUse(PathNameSource source) : source_(std::move(source)) {
  if (source_) {
    known_ = source_({});
  }
}

void PathNameUse::See(std::wstring_view text) {
  if (!source_ || !text.starts_with(L'\\')) {
    return;
  }
  if (StartsWith(text, kDevices)) {
    std::optional<std::size_t> found = DriveOf(text);
    const auto covers = [text](std::wstring_view prefix) { return Covers(text, prefix); };
    if (!found && std::ranges::none_of(kNetwork, covers)) {
      known_ = source_(text);
      found = DriveOf(text);
    }
    if (found) {
      const DriveName& drive = known_.drives.at(*found);
      if (used_.drives.size() < kMostDrives && drive.device.size() <= kMostDeviceUnits &&
          !std::ranges::contains(used_.drives, drive)) {
        used_.drives.push_back(drive);
      }
    }
    return;
  }
  if (Covers(text, kSystemRoot) && known_.windows_directory.size() <= kMostFolderUnits) {
    used_.windows_directory = known_.windows_directory;
  }
  if (StartsWith(text, kUsers) && !known_.user_sid.empty() &&
      known_.user_sid.size() <= kMostSidUnits) {
    const std::wstring_view user = text.substr(kUsers.size());
    if (Covers(user, known_.user_sid) || Covers(user, known_.user_sid + std::wstring(kClasses))) {
      used_.user_sid = known_.user_sid;
    }
  }
}

std::optional<std::size_t> PathNameUse::DriveOf(std::wstring_view path) const {
  std::optional<std::size_t> found;
  std::size_t longest = 0;
  for (std::size_t i = 0; i < known_.drives.size(); ++i) {
    const std::wstring& device = known_.drives.at(i).device;
    if (device.size() > longest && Covers(path, device)) {
      longest = device.size();
      found = i;
    }
  }
  return found;
}

}  // namespace qi::capture::detail
