#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/expected.h"

namespace qi::native {

// A file opened for appending (FILE_APPEND_DATA): every Write lands at the end of the file. The
// open shares read and delete access but not write, so a second AppendFile on the same path, in
// this process or another, fails with ERROR_SHARING_VIOLATION while this one is open. A symbolic
// link or mount point (a name-surrogate reparse tag) or a file with a second hard link is refused
// (ERROR_REPARSE_POINT_ENCOUNTERED), so a planted link cannot send the writes elsewhere; another
// reparse tag (a OneDrive file) is written in place.
class AppendFile {
 public:
  // Opens `path`, creating it when missing.
  [[nodiscard]] static Result<AppendFile> Open(const std::wstring& path);

  AppendFile(AppendFile&& other) noexcept;
  AppendFile& operator=(AppendFile&& other) noexcept;
  AppendFile(const AppendFile&) = delete;
  AppendFile& operator=(const AppendFile&) = delete;
  ~AppendFile();

  // One WriteFile call, no buffering in this process. A call that writes fewer bytes fails with
  // ERROR_WRITE_FAULT.
  [[nodiscard]] Result<void> Write(std::span<const std::byte> bytes) const;
  [[nodiscard]] Result<std::uint64_t> Size() const;

 private:
  struct State;
  explicit AppendFile(std::unique_ptr<State> state) noexcept;

  std::unique_ptr<State> state_;
};

// The whole file when it holds at most `cap` bytes, else ERROR_FILE_TOO_LARGE. The open shares
// read, write and delete access, so a file another program appends to is readable. A symbolic
// link or mount point or a file with a second hard link fails with
// ERROR_REPARSE_POINT_ENCOUNTERED; a folder fails at the open with ERROR_ACCESS_DENIED (no
// FILE_FLAG_BACKUP_SEMANTICS).
[[nodiscard]] Result<std::vector<std::byte>> ReadFileCapped(const std::wstring& path,
                                                            std::uint64_t cap);

// The last `count` bytes of the file, or the whole file when it is shorter; opened as
// ReadFileCapped.
[[nodiscard]] Result<std::vector<std::byte>> ReadFileTail(const std::wstring& path,
                                                          std::uint64_t count);

// Up to `count` bytes from the start of the file at `path`, fewer when the file is shorter. The
// open shares read, write and delete access and follows links, for a parse of the bytes only (the
// headers of a loaded image, which can be a hard link into WinSxS).
[[nodiscard]] Result<std::vector<std::byte>> ReadFileHead(const std::wstring& path,
                                                          std::uint64_t count);
struct ByteRange {
  std::uint64_t offset = 0;
  std::uint64_t count = 0;
};
// ReadFileHead from `range.offset`; empty past the end of the file.
[[nodiscard]] Result<std::vector<std::byte>> ReadFileRange(const std::wstring& path,
                                                           ByteRange range);

// A file's size and last write time (GetFileAttributesExW, which follows no link): either differs
// once the file is replaced or written.
struct FileStamp {
  std::uint64_t size = 0;
  std::uint64_t last_write = 0;  // FILETIME units.

  friend bool operator==(const FileStamp&, const FileStamp&) = default;
};
[[nodiscard]] Result<FileStamp> QueryFileStamp(const std::wstring& path);

// What GetDriveTypeW answers for a root such as C:\ or \\?\Volume{...}\.
using DriveTypeOf = std::function<unsigned int(const std::wstring& root)>;

// Whether `path` is X:\..., with or without the \\?\ prefix, or \\?\Volume{...}\..., on a drive of
// this computer. Every other form is not, and `drive_type` is not asked: Windows reads a server, a
// pipe or another device in many spellings. Reads no
// file; a folder link to a server is not seen. Only a fixed, removable, CD-ROM or RAM disk root is
// local.
[[nodiscard]] bool OnLocalDrive(std::wstring_view path, const DriveTypeOf& drive_type);
// With GetDriveTypeW.
[[nodiscard]] bool OnLocalDrive(std::wstring_view path);

// Writes `bytes` to a new `<path>.<pid>.tmp` in the same folder (a file or link already at that
// name is deleted first, never written through), flushes it, and moves it over `path`
// (MoveFileExW, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH). A move that fails with
// ERROR_SHARING_VIOLATION or ERROR_ACCESS_DENIED (a reader without delete sharing, a scanner) is
// retried every 25 ms for 250 ms. The temporary file is deleted when the write or move fails.
// Blocks: call it from a worker.
[[nodiscard]] Result<void> WriteFileReplacing(const std::wstring& path,
                                              std::span<const std::byte> bytes);

// MoveFileExW with MOVEFILE_REPLACE_EXISTING, one try. Fails with ERROR_SHARING_VIOLATION while
// another program holds `from` open without delete sharing.
[[nodiscard]] Result<void> MoveFileReplacing(const std::wstring& from, const std::wstring& to);

[[nodiscard]] Result<void> DeleteFileAt(const std::wstring& path);

enum class PathKind : std::uint8_t { kMissing, kFile, kDirectory };

// What `path` names (GetFileAttributesW). A missing file or folder on the way is kMissing.
[[nodiscard]] Result<PathKind> QueryPathKind(const std::wstring& path);

struct DirectoryEntry {
  std::wstring name;
  bool directory = false;
  std::chrono::file_clock::time_point last_write;
};

// The entries of `folder`, without "." and "..".
[[nodiscard]] Result<std::vector<DirectoryEntry>> ListDirectory(const std::wstring& folder);

}  // namespace qi::native
