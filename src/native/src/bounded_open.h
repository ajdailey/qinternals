#pragma once

#include <wil/resource.h>
#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>

#include "nt/ntdll.h"
#include "qi/common/expected.h"

// Opens, renames and deletes of files by handle: a name is one component below a folder's handle,
// and an open ends within a bound.

namespace qi::native {
class HeldDirectory;
}  // namespace qi::native

namespace qi::native::detail {

struct FileOpening {
  ACCESS_MASK access = 0;  // FILE_READ_ATTRIBUTES and SYNCHRONIZE are added.
  ULONG share = 0;
  ULONG disposition = nt::kFileOpen;
  ULONG options = 0;                        // FILE_* create options; the synchronous one is added.
  PSECURITY_DESCRIPTOR security = nullptr;  // Of a new file or folder; null takes the parent's.
  // Tries again while a program that holds an opportunistic lock is asked to let go: 10 times,
  // 25 ms apart. Otherwise one try.
  bool wait_for_oplock = true;
};

// Whether `name` is one component of a path: not empty, "." or "..", and without a separator or a
// stream's colon.
[[nodiscard]] bool IsPlainName(std::wstring_view name) noexcept;

// NtCreateFile of `name` in `folder`. No reparse point is followed: a link at `name` is opened
// itself. Never waits in the kernel for another program's opportunistic lock
// (FILE_COMPLETE_IF_OPLOCKED): one not let go within the tries is ERROR_SHARING_VIOLATION. Errors
// are Win32 codes: ERROR_FILE_NOT_FOUND for a missing name, ERROR_FILE_EXISTS for a taken one,
// ERROR_INVALID_NAME unless IsPlainName.
// `path` is for the error.
[[nodiscard]] Result<wil::unique_hfile> OpenRelative(HANDLE folder, std::wstring_view name,
                                                     const std::wstring& path,
                                                     const FileOpening& opening);

// Opens the file or folder behind the handle `opened` once more, for access that handle does not
// have or for a file object of its own. Names no path, so it is the same one. `path` is for the
// error.
[[nodiscard]] Result<wil::unique_hfile> OpenAgain(HANDLE opened, const std::wstring& path,
                                                  const FileOpening& opening);

// OpenRelative for a whole path, as CreateFileW reads it; follows links unless `opening.options`
// has FILE_OPEN_REPARSE_POINT. A server behind a pipe's name can identify this program, not act as
// it.
[[nodiscard]] Result<wil::unique_hfile> OpenByPath(const std::wstring& path,
                                                   const FileOpening& opening);

// The NT name of a full DOS path (GetFullPathNameW's result).
[[nodiscard]] std::wstring NtPathOf(std::wstring_view full_path);

// `path` made full (GetFullPathNameW).
[[nodiscard]] Result<std::wstring> FullPathOf(const std::wstring& path);

struct Renaming {
  HANDLE file = nullptr;    // Open with DELETE access.
  HANDLE folder = nullptr;  // The folder the name is in; null: the file's own.
  std::wstring_view name{};
  bool replace = false;  // Over a file that has the name.
  // RenameWithin's error while another program has the file to be replaced open; the default is
  // MoveFileExW's.
  std::uint32_t in_use = ERROR_ACCESS_DENIED;
};

// Renames a file. Resolves no path. The NTSTATUS.
[[nodiscard]] NTSTATUS SetName(const Renaming& renaming);

// SetName within `folder`, not null, which holds the file. ERROR_SUCCESS or the Win32 error:
// `in_use` while another program has the file to be replaced open or mapped as an image, whatever
// its access, ERROR_ALREADY_EXISTS for a taken name without `replace`. A file to be replaced is
// first opened without sharing, so that one with an opportunistic lock does not hold the rename up;
// a lock taken between the two calls still can.
[[nodiscard]] std::uint32_t RenameWithin(const Renaming& renaming);

// Marks the open `file` (DELETE access) for deletion when its handles close.
[[nodiscard]] Result<void> DeleteByHandle(HANDLE file, const std::wstring& path);

// Deletes the file `name` in `folder`, one try; a link is deleted itself, never what it names.
[[nodiscard]] Result<void> RemoveRelative(HANDLE folder, std::wstring_view name,
                                          const std::wstring& path);

// `folder`\`name`.
[[nodiscard]] std::wstring JoinPath(std::wstring_view folder, std::wstring_view name);

// The handle a HeldDirectory owns. Defined in folders.cpp.
struct HeldDirectoryAccess {
  [[nodiscard]] static HANDLE HandleOf(const HeldDirectory& folder) noexcept;
  // Holds the open `folder` once more (OpenAgain); `path` is its final path.
  [[nodiscard]] static Result<HeldDirectory> HoldAgain(HANDLE folder, const std::wstring& path);
};

}  // namespace qi::native::detail
