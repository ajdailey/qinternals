#include "qi/paths/share.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

#include "qi/native/files.h"
#include "qi/native/text.h"

namespace qi::paths {
namespace {

constexpr std::array<std::wstring_view, 2> kRedirectors{L"\\Device\\Mup\\",
                                                        L"\\Device\\LanmanRedirector\\"};
constexpr std::wstring_view kDosDevices = L"\\??\\";
constexpr std::wstring_view kGlobalRoot = L"\\\\?\\GLOBALROOT";
constexpr std::wstring_view kWin32 = L"\\\\";

[[nodiscard]] bool StartsWith(std::wstring_view text, std::wstring_view prefix) {
  return native::EqualsIgnoringCase(text.substr(0, prefix.size()), prefix);
}

}  // namespace

bool OnShare(std::wstring_view path) {
  if (StartsWith(path, kGlobalRoot)) {
    path.remove_prefix(kGlobalRoot.size());
  } else if (!path.starts_with(L'\\') || path.starts_with(kWin32)) {
    return !native::OnLocalDrive(path);
  }
  if (path.starts_with(kDosDevices)) {  // A driver's path: \??\C:\... or \??\UNC\...
    return !native::OnLocalDrive(std::wstring(L"\\\\?\\").append(path.substr(kDosDevices.size())));
  }
  return std::ranges::any_of(kRedirectors,
                             [path](std::wstring_view prefix) { return StartsWith(path, prefix); });
}

}  // namespace qi::paths
