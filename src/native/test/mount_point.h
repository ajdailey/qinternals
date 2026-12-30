#pragma once

// A folder made a mount point, and a plain folder again, by its reparse data: neither needs
// administrator rights.

#include <gtest/gtest.h>
#include <windows.h>
// winioctl.h needs windows.h first.
#include <wil/resource.h>
#include <winioctl.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace qi::native {

// The start of a mount point's reparse data, which the two names follow, each with its NUL.
struct MountPointHeader {
  std::uint32_t tag = IO_REPARSE_TAG_MOUNT_POINT;
  std::uint16_t data_bytes = 0;  // What follows `reserved`.
  std::uint16_t reserved = 0;
  std::uint16_t substitute_offset = 0;  // From the end of the header, as `print_offset`.
  std::uint16_t substitute_bytes = 0;
  std::uint16_t print_offset = 0;
  std::uint16_t print_bytes = 0;
};
inline constexpr std::size_t kMountPointHeaderBytes = 16;
static_assert(sizeof(MountPointHeader) == kMountPointHeaderBytes);

struct MountPoint {
  std::filesystem::path folder;  // Empty; it may be open.
  std::filesystem::path target;
};

// Makes the folder a mount point to the target; the error.
[[nodiscard]] inline DWORD SetMountPoint(const MountPoint& mount) {
  const std::wstring print = mount.target.wstring();
  const std::wstring substitute = LR"(\??\)" + print;
  const std::size_t substitute_size = (substitute.size() + 1) * sizeof(wchar_t);
  const std::size_t print_size = (print.size() + 1) * sizeof(wchar_t);
  std::vector<std::byte> buffer(sizeof(MountPointHeader) + substitute_size + print_size);
  const MountPointHeader header{
      .data_bytes =
          static_cast<std::uint16_t>(buffer.size() - offsetof(MountPointHeader, substitute_offset)),
      .substitute_bytes = static_cast<std::uint16_t>(substitute_size - sizeof(wchar_t)),
      .print_offset = static_cast<std::uint16_t>(substitute_size),
      .print_bytes = static_cast<std::uint16_t>(print_size - sizeof(wchar_t))};
  std::memcpy(buffer.data(), &header, sizeof(header));
  std::memcpy(&buffer.at(sizeof(header)), substitute.c_str(), substitute_size);
  std::memcpy(&buffer.at(sizeof(header) + substitute_size), print.c_str(), print_size);
  const wil::unique_hfile handle(
      CreateFileW(mount.folder.c_str(), FILE_WRITE_ATTRIBUTES,
                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                  FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (!handle) {
    return GetLastError();
  }
  DWORD returned = 0;
  return DeviceIoControl(handle.get(), FSCTL_SET_REPARSE_POINT, buffer.data(),
                         static_cast<DWORD>(buffer.size()), nullptr, 0, &returned, nullptr) != FALSE
             ? ERROR_SUCCESS
             : GetLastError();
}

// Makes `folder` a plain folder again, so that what is in it can be deleted.
inline void ClearMountPoint(const std::filesystem::path& folder) {
  constexpr std::size_t kHeader = 8;
  std::vector<std::byte> buffer(kHeader);
  const std::uint32_t tag = IO_REPARSE_TAG_MOUNT_POINT;
  std::memcpy(buffer.data(), &tag, sizeof(tag));
  const wil::unique_hfile handle(CreateFileW(
      folder.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
      nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  DWORD returned = 0;
  EXPECT_NE(DeviceIoControl(handle.get(), FSCTL_DELETE_REPARSE_POINT, buffer.data(),
                            static_cast<DWORD>(buffer.size()), nullptr, 0, &returned, nullptr),
            FALSE)
      << GetLastError();
}

}  // namespace qi::native
