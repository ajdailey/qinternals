#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "qi/common/expected.h"

namespace qi::native {

// A drive letter and the NT path QueryDosDeviceW gives it ("C:" -> "\Device\HarddiskVolume3").
// A substituted drive reads "\??\C:\folder".
struct DriveDevice {
  wchar_t letter = L'\0';  // 'A' to 'Z'.
  std::wstring target;     // The first target of the multi-string.
};

// Every drive letter with a DOS device, A to Z. A letter whose query fails is left out.
[[nodiscard]] std::vector<DriveDevice> QueryDriveDevices();

// A volume Windows lists (FindFirstVolumeW) and its device ("\Device\HarddiskVolume3").
struct VolumeDevice {
  std::wstring device;
  unsigned int drive_type = 0;  // GetDriveTypeW of the device's root under \\?\GLOBALROOT.
};

// Every volume of this computer; a volume whose device query fails is left out.
[[nodiscard]] std::vector<VolumeDevice> QueryVolumeDevices();

// GetWindowsDirectoryW: "C:\Windows".
[[nodiscard]] Result<std::wstring> WindowsDirectory();

// The S-1-... string of this process token's user.
[[nodiscard]] Result<std::wstring> CurrentUserSidText();

// GetFileInformationByHandleEx (GetFileInformationByHandle for the ID on FAT, FAT32 or exFAT
// without FileIdInfo) on a handle opened with FILE_READ_ATTRIBUTES, every share mode and
// FILE_FLAG_BACKUP_SEMANTICS (folders open too).
inline constexpr std::size_t kFileIdBytes = 16;

struct FileIdentityFields {
  std::uint64_t volume_serial = 0;                   // FileIdInfo; on FAT, 32 bits
  std::array<std::uint8_t, kFileIdBytes> file_id{};  // FileIdInfo, 128 bits (ReFS); FAT: index
  std::uint64_t last_write = 0;                      // FileBasicInfo, FILETIME units
  std::uint64_t change_time = 0;                     // FileBasicInfo ChangeTime, the same
  std::uint64_t size = 0;                            // FileStandardInfo EndOfFile
};

[[nodiscard]] Result<FileIdentityFields> QueryFileIdentity(const std::wstring& path);

}  // namespace qi::native
