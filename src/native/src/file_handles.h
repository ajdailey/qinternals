#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/devices.h"

namespace qi::native {

// CreateFileW's flags for a path another process names: a server behind a name that turns out to be
// a pipe can identify this program, not act as it.
inline constexpr DWORD kIdentifyOnly = SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION;

// Reads of an open file, shared by the calls that open one. `path` is for the error.

[[nodiscard]] Result<std::uint64_t> SizeOf(HANDLE file, const std::wstring& path);

// `count` bytes from the current position; stops early at the end of the file.
[[nodiscard]] Result<std::vector<std::byte>> ReadBytes(HANDLE file, std::uint64_t count,
                                                       const std::wstring& path);

// Fails with ERROR_REPARSE_POINT_ENCOUNTERED for a link (a name-surrogate reparse tag), a folder or
// a file with a second hard link.
[[nodiscard]] Result<void> CheckSingleFile(HANDLE file, const std::wstring& path);

// Reads the file system name of the volume holding `file` into `chars` characters at `name`.
using ReadFileSystem = BOOL (*)(HANDLE file, wchar_t* name, DWORD chars);

// Calls that read one fact of an open file; each returns FALSE with the last error set on failure.
struct IdentityReads {
  BOOL (*file_id)(HANDLE file, FILE_ID_INFO* id);                    // FileIdInfo
  ReadFileSystem file_system;                                        // The volume's file system
  BOOL (*by_handle)(HANDLE file, BY_HANDLE_FILE_INFORMATION* info);  // GetFileInformationByHandle
};

// The Windows calls: GetFileInformationByHandleEx, GetVolumeInformationByHandleW and
// GetFileInformationByHandle.
[[nodiscard]] const IdentityReads& WindowsIdentityReads() noexcept;

// Whether the volume of `file` identifies a file by the place of its directory entry, which another
// file can take: FAT, FAT32 and exFAT, by the file system name `read_name` gives.
[[nodiscard]] Result<bool> EntryPlaceIdsOf(HANDLE file, ReadFileSystem read_name);

// The fields of QueryFileIdentity. The volume serial and file ID come from FileIdInfo. Where it
// fails with ERROR_INVALID_PARAMETER on a FAT, FAT32 or exFAT volume (EntryPlaceIdsOf), they come
// from GetFileInformationByHandle: the 32-bit serial and the 64-bit file index in the low 8 bytes
// of `file_id`. On any other volume that failure is the error, and so is a failed file system
// read. On a share the server answers both calls.
[[nodiscard]] Result<FileIdentityFields> IdentityOfHandle(HANDLE file);

// IdentityOfHandle through `reads`.
[[nodiscard]] Result<FileIdentityFields> IdentityOfHandle(HANDLE file, const IdentityReads& reads);

}  // namespace qi::native
