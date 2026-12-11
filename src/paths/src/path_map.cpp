#include "qi/paths/path_map.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/native/text.h"

namespace qi::paths {
namespace {

constexpr std::uint32_t kErrorPathNotFound = 3;   // ERROR_PATH_NOT_FOUND
constexpr std::uint32_t kErrorBadPathname = 161;  // ERROR_BAD_PATHNAME
// A substituted drive can point at another substituted drive; deeper chains fail.
constexpr int kMaxSubstDepth = 4;

constexpr std::wstring_view kDevicePrefix = L"\\Device\\";
constexpr std::wstring_view kMup = L"\\Device\\Mup";
constexpr std::wstring_view kMupDevice = L"\\Device\\Mup\\";
constexpr std::wstring_view kRedirector = L"\\Device\\LanmanRedirector";
constexpr std::wstring_view kRegistryMachine = L"\\REGISTRY\\MACHINE";
constexpr std::wstring_view kRegistryUser = L"\\REGISTRY\\USER";
constexpr std::wstring_view kSystemRoot = L"\\SystemRoot";
constexpr std::wstring_view kClassesSuffix = L"_Classes";
constexpr std::wstring_view kDosDevices = L"\\??\\";
constexpr std::array<std::wstring_view, 3> kDosPrefixes = {L"\\??\\", L"\\DosDevices\\",
                                                           L"\\GLOBAL??\\"};
constexpr std::wstring_view kLongPrefix = L"\\\\?\\";
constexpr std::wstring_view kDevicePathPrefix = L"\\\\.\\";
constexpr std::wstring_view kUncPrefix = L"UNC\\";

[[nodiscard]] bool StartsWithIgnoringCase(std::wstring_view text, std::wstring_view prefix) {
  return text.size() >= prefix.size() &&
         native::EqualsIgnoringCase(text.substr(0, prefix.size()), prefix);
}

// `prefix` covers `path` on a whole component: equal, or followed by a backslash.
[[nodiscard]] bool CoversComponent(std::wstring_view path, std::wstring_view prefix) {
  return StartsWithIgnoringCase(path, prefix) &&
         (path.size() == prefix.size() || path.at(prefix.size()) == L'\\');
}

[[nodiscard]] bool IsDriveLetter(wchar_t c) noexcept {
  return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
}

[[nodiscard]] wchar_t Upper(wchar_t c) noexcept {
  constexpr wchar_t kCaseOffset = L'a' - L'A';
  return (c >= L'a' && c <= L'z') ? static_cast<wchar_t>(c - kCaseOffset) : c;
}

// "X:" or "X:\..." at the start of `path`.
[[nodiscard]] bool StartsWithDrive(std::wstring_view path) noexcept {
  return path.size() >= 2 && IsDriveLetter(path.at(0)) && path.at(1) == L':' &&
         (path.size() == 2 || path.at(2) == L'\\');
}

struct Prefix {
  std::wstring nt;
  std::wstring display;
};

}  // namespace

namespace detail {
struct PathTable {
  std::vector<Prefix> prefixes;             // Longest NT prefix first.
  std::vector<native::DriveDevice> drives;  // Letter to target, for ToNt.
  std::wstring user_sid;
};
}  // namespace detail

namespace {

using detail::PathTable;

[[nodiscard]] std::shared_ptr<const PathTable> BuildTable(DeviceTable devices) {
  auto table = std::make_shared<PathTable>();
  for (const native::DriveDevice& drive : devices.drives) {
    // A substituted drive's target is a DOS path; the kernel never reports one.
    if (StartsWithIgnoringCase(drive.target, kDevicePrefix)) {
      table->prefixes.push_back(
          Prefix{.nt = drive.target, .display = std::wstring{Upper(drive.letter), L':'}});
    }
  }
  table->prefixes.push_back(Prefix{.nt = std::wstring(kMup), .display = L"\\"});
  table->prefixes.push_back(Prefix{.nt = std::wstring(kRedirector), .display = L"\\"});
  table->prefixes.push_back(Prefix{.nt = std::wstring(kRegistryMachine), .display = L"HKLM"});
  if (!devices.user_sid.empty()) {
    const std::wstring user = std::format(L"{}\\{}", kRegistryUser, devices.user_sid);
    table->prefixes.push_back(
        Prefix{.nt = user + std::wstring(kClassesSuffix), .display = L"HKCR"});
    table->prefixes.push_back(Prefix{.nt = user, .display = L"HKCU"});
  }
  table->prefixes.push_back(Prefix{.nt = std::wstring(kRegistryUser), .display = L"HKU"});
  if (!devices.windows_directory.empty()) {
    table->prefixes.push_back(
        Prefix{.nt = std::wstring(kSystemRoot), .display = std::move(devices.windows_directory)});
  }
  // Longest first; equal lengths keep their order, so the first drive letter of a device wins.
  std::ranges::stable_sort(table->prefixes, std::ranges::greater{},
                           [](const Prefix& prefix) { return prefix.nt.size(); });
  table->drives = std::move(devices.drives);
  table->user_sid = std::move(devices.user_sid);
  return table;
}

// The DOS form of the part after \??\: a drive path stays, UNC\ becomes \\, the rest (a volume
// GUID name, a device) gets \\?\.
[[nodiscard]] std::wstring DosForm(std::wstring_view rest) {
  if (StartsWithDrive(rest)) {
    return std::wstring(rest);
  }
  if (StartsWithIgnoringCase(rest, kUncPrefix)) {
    return std::format(L"\\\\{}", rest.substr(kUncPrefix.size()));
  }
  return std::format(L"{}{}", kLongPrefix, rest);
}

// The display form through `table`; nullopt when no prefix covers `path`.
[[nodiscard]] std::optional<std::wstring> Display(const PathTable& table, std::wstring_view path) {
  for (const std::wstring_view dos : kDosPrefixes) {
    if (StartsWithIgnoringCase(path, dos)) {
      return DosForm(path.substr(dos.size()));
    }
  }
  for (const Prefix& prefix : table.prefixes) {
    if (CoversComponent(path, prefix.nt)) {
      return prefix.display + std::wstring(path.substr(prefix.nt.size()));
    }
  }
  return std::nullopt;
}

// The target of a drive substituted for a root (C:\ with its backslash), ready for a rest that
// starts with one.
[[nodiscard]] std::wstring WithoutLastBackslash(std::wstring target) {
  if (target.ends_with(L'\\')) {
    target.pop_back();
  }
  return target;
}

[[nodiscard]] Error BadPath(std::wstring_view path) {
  return Error::Win32(kErrorBadPathname, std::format(L"ToNt({})", path));
}

// The NT form of `path` through `table`; `depth` counts substituted drives followed.
[[nodiscard]] Result<std::wstring> ToNtWith(const PathTable& table, std::wstring_view path,
                                            int depth) {
  if (StartsWithIgnoringCase(path, kLongPrefix)) {
    const std::wstring_view rest = path.substr(kLongPrefix.size());
    if (StartsWithIgnoringCase(rest, kUncPrefix)) {
      return std::format(L"{}{}", kMupDevice, rest.substr(kUncPrefix.size()));
    }
    if (StartsWithDrive(rest)) {
      return ToNtWith(table, rest, depth);
    }
    return std::format(L"{}{}", kDosDevices, rest);
  }
  if (StartsWithIgnoringCase(path, kDevicePathPrefix)) {
    return std::format(L"{}{}", kDosDevices, path.substr(kDevicePathPrefix.size()));
  }
  if (path.starts_with(L"\\\\")) {
    return std::format(L"{}{}", kMupDevice, path.substr(2));
  }
  if (StartsWithDrive(path)) {
    const wchar_t letter = Upper(path.at(0));
    const auto drive = std::ranges::find_if(
        table.drives, [letter](const native::DriveDevice& d) { return Upper(d.letter) == letter; });
    if (drive == table.drives.end()) {
      return std::unexpected(Error::Win32(kErrorPathNotFound, std::format(L"ToNt({})", path)));
    }
    const std::wstring_view rest = path.substr(2);
    for (const std::wstring_view dos : kDosPrefixes) {
      if (StartsWithIgnoringCase(drive->target, dos)) {
        // A substituted drive: resolve its DOS target.
        if (depth >= kMaxSubstDepth) {
          return std::unexpected(BadPath(path));
        }
        return ToNtWith(
            table,
            WithoutLastBackslash(DosForm(std::wstring_view(drive->target).substr(dos.size()))) +
                std::wstring(rest),
            depth + 1);
      }
    }
    return drive->target + std::wstring(rest);
  }
  struct Root {
    std::wstring_view name;
    std::wstring nt;
  };
  const std::wstring user = table.user_sid.empty()
                                ? std::wstring()
                                : std::format(L"{}\\{}", kRegistryUser, table.user_sid);
  const std::array roots = {
      Root{.name = L"HKLM", .nt = std::wstring(kRegistryMachine)},
      Root{.name = L"HKEY_LOCAL_MACHINE", .nt = std::wstring(kRegistryMachine)},
      Root{.name = L"HKU", .nt = std::wstring(kRegistryUser)},
      Root{.name = L"HKEY_USERS", .nt = std::wstring(kRegistryUser)},
      Root{.name = L"HKCU", .nt = user},
      Root{.name = L"HKEY_CURRENT_USER", .nt = user},
      Root{.name = L"HKCR", .nt = user.empty() ? user : user + std::wstring(kClassesSuffix)},
      Root{.name = L"HKEY_CLASSES_ROOT",
           .nt = user.empty() ? user : user + std::wstring(kClassesSuffix)},
  };
  for (const Root& root : roots) {
    if (CoversComponent(path, root.name)) {
      if (root.nt.empty()) {
        return std::unexpected(BadPath(path));
      }
      return root.nt + std::wstring(path.substr(root.name.size()));
    }
  }
  return std::unexpected(BadPath(path));
}

}  // namespace

DeviceTable SystemDeviceSource::Read() {
  DeviceTable table{.drives = native::QueryDriveDevices(), .windows_directory = {}, .user_sid = {}};
  if (Result<std::wstring> windows = native::WindowsDirectory()) {
    table.windows_directory = std::move(*windows);
  }
  if (Result<std::wstring> sid = native::CurrentUserSidText()) {
    table.user_sid = std::move(*sid);
  }
  return table;
}

PathMap::PathMap(std::unique_ptr<DeviceSource> source, std::chrono::milliseconds min_rebuild)
    : source_(std::move(source)),
      min_rebuild_(min_rebuild),
      table_(BuildTable(source_->Read())),
      last_build_(std::chrono::steady_clock::now()) {}

std::shared_ptr<const PathTable> PathMap::Current() const {
  const std::scoped_lock lock(table_mutex_);
  return table_;
}

bool PathMap::RebuiltSince(const std::shared_ptr<const PathTable>& missed) const {
  const std::scoped_lock rebuilding(rebuild_mutex_);
  if (Current() != missed) {
    return true;
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - last_build_ < min_rebuild_) {
    return false;
  }
  last_build_ = now;
  std::shared_ptr<const PathTable> table = BuildTable(source_->Read());
  {
    const std::scoped_lock lock(table_mutex_);
    table_.swap(table);
  }
  ++rebuilds_;
  // `table` now holds the old table, released here outside the lock.
  return true;
}

std::wstring PathMap::ToDisplay(std::wstring_view nt_path, PathStyle style) const {
  if (style == PathStyle::kNt) {
    return std::wstring(nt_path);
  }
  const std::shared_ptr<const PathTable> table = Current();
  if (std::optional<std::wstring> display = Display(*table, nt_path)) {
    return std::move(*display);
  }
  if (StartsWithIgnoringCase(nt_path, kDevicePrefix) && RebuiltSince(table)) {
    if (std::optional<std::wstring> display = Display(*Current(), nt_path)) {
      return std::move(*display);
    }
  }
  return std::wstring(nt_path);
}

Result<std::wstring> PathMap::ToNt(std::wstring_view win32_path) const {
  const std::shared_ptr<const PathTable> table = Current();
  Result<std::wstring> nt = ToNtWith(*table, win32_path, 0);
  if (!nt && nt.error().code() == kErrorPathNotFound && RebuiltSince(table)) {
    nt = ToNtWith(*Current(), win32_path, 0);
  }
  return nt;
}

}  // namespace qi::paths
