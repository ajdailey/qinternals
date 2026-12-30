#include <windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "bounded_open.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/native/folders.h"

namespace qi::native {
namespace {

constexpr std::size_t kBufferBytes = std::size_t{64} << 10;
constexpr std::size_t kNameOffset = offsetof(FILE_FULL_DIR_INFO, FileName);

// Adds the entries of `buffer`, a chain of FILE_FULL_DIR_INFO, but "." and "..". False for an entry
// that is not whole in the buffer.
[[nodiscard]] bool AddEntries(std::span<const std::byte> buffer,
                              std::vector<DirectoryEntry>& entries) {
  for (;;) {
    if (buffer.size() < kNameOffset) {
      return false;
    }
    FILE_FULL_DIR_INFO info{};
    std::memcpy(&info, buffer.data(), kNameOffset);
    if (info.FileNameLength > buffer.size() - kNameOffset) {
      return false;
    }
    std::wstring name(info.FileNameLength / sizeof(wchar_t), L'\0');
    std::memcpy(name.data(), buffer.subspan(kNameOffset).data(), name.size() * sizeof(wchar_t));
    if (name != L"." && name != L"..") {
      // MSVC's file_clock counts FILETIME units (100 ns since 1601).
      entries.push_back({.name = std::move(name),
                         .directory = (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0,
                         .last_write = std::chrono::file_clock::time_point(
                             std::chrono::file_clock::duration(info.LastWriteTime.QuadPart))});
    }
    if (info.NextEntryOffset == 0) {
      return true;
    }
    if (info.NextEntryOffset > buffer.size()) {
      return false;
    }
    buffer = buffer.subspan(info.NextEntryOffset);
  }
}

}  // namespace

Result<std::vector<DirectoryEntry>> ListDirectory(const HeldDirectory& folder) {
  const HANDLE handle = detail::HeldDirectoryAccess::HandleOf(folder);
  std::vector<std::byte> buffer(kBufferBytes);
  std::vector<DirectoryEntry> entries;
  // The first call starts over, wherever an earlier listing through this handle ended.
  for (FILE_INFO_BY_HANDLE_CLASS part = FileFullDirectoryRestartInfo;;
       part = FileFullDirectoryInfo) {
    if (GetFileInformationByHandleEx(handle, part, buffer.data(),
                                     static_cast<DWORD>(buffer.size())) == 0) {
      const DWORD error = GetLastError();
      // ERROR_FILE_NOT_FOUND: an empty root folder, which has no "." entry.
      if (error == ERROR_NO_MORE_FILES ||
          (error == ERROR_FILE_NOT_FOUND && part == FileFullDirectoryRestartInfo)) {
        return entries;
      }
      return std::unexpected(Error::Win32(error, std::format(L"list {}", folder.path())));
    }
    if (!AddEntries(buffer, entries)) {
      return std::unexpected(
          Error::Win32(ERROR_INVALID_DATA, std::format(L"list {}", folder.path())));
    }
  }
}

}  // namespace qi::native
