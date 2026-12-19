#include "qi/paths/share.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

#include "qi/native/files.h"
#include "qi/native/text.h"
#include "qi/paths/local_devices.h"

namespace qi::paths {
namespace {

constexpr std::wstring_view kDevice = L"\\Device\\";
constexpr std::array<std::wstring_view, 3> kDosFolders{L"\\??\\", L"\\GLOBAL??\\",
                                                       L"\\DosDevices\\"};
constexpr std::wstring_view kSystemRoot = L"\\SystemRoot\\";
constexpr std::wstring_view kGlobalRoot = L"\\\\?\\GLOBALROOT";
constexpr std::wstring_view kLongPrefix = L"\\\\?\\";
constexpr std::wstring_view kWin32 = L"\\\\";

[[nodiscard]] bool StartsWith(std::wstring_view text, std::wstring_view prefix) {
  return native::EqualsIgnoringCase(text.substr(0, prefix.size()), prefix);
}

}  // namespace

bool OnShare(std::wstring_view path) { return OnShare(path, LocalDevices::System()); }

bool OnShare(std::wstring_view path, LocalDevices& devices) {
  if (StartsWith(path, kGlobalRoot)) {
    path.remove_prefix(kGlobalRoot.size());
  } else if (!path.starts_with(L'\\') || path.starts_with(kWin32)) {
    return !native::OnLocalDrive(path);
  }
  for (const std::wstring_view folder : kDosFolders) {
    if (StartsWith(path, folder)) {
      return !native::OnLocalDrive(std::wstring(kLongPrefix).append(path.substr(folder.size())));
    }
  }
  if (StartsWith(path, kDevice)) {
    path.remove_prefix(kDevice.size());
    const std::size_t end = path.find(L'\\');
    return end == std::wstring_view::npos || !devices.Contains(path.substr(0, end));
  }
  return !StartsWith(path, kSystemRoot);
}

std::wstring GlobalDrivePath(std::wstring_view path) {
  constexpr std::size_t kDrive = 2;  // C:
  return path.substr(0, kDrive + 1).ends_with(L":\\")
             ? std::wstring(kGlobalRoot).append(kDosFolders.at(1)).append(path)
             : std::wstring(path);
}

}  // namespace qi::paths
