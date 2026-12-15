#include "qi/native/files.h"

#include <wil/resource.h>
#include <windows.h>
// aclapi.h needs windows.h first.
#include <aclapi.h>

#include <algorithm>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <utility>

#include "qi/native/folders.h"

namespace qi::native {
namespace {

constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
constexpr int kMoveTries = 10;
constexpr DWORD kMoveRetryMilliseconds = 25;
constexpr unsigned kFileTimeHighShift = 32;

[[nodiscard]] Error LastError(const std::wstring& operation) {
  const DWORD error = GetLastError();
  return Error::Win32(error, operation);
}

constexpr std::uint32_t kReparsePoint = ERROR_REPARSE_POINT_ENCOUNTERED;

// Fails unless `file` is a file with one name and no name-surrogate tag: a planted symbolic link,
// mount point or hard link would carry a read or write to another file. Another reparse tag (a
// OneDrive file) is read and written in place, as HeldDirectory treats folders.
[[nodiscard]] Result<void> CheckSingleFile(HANDLE file, const std::wstring& path) {
  FILE_ATTRIBUTE_TAG_INFO tag{};
  BY_HANDLE_FILE_INFORMATION information{};
  if (GetFileInformationByHandleEx(file, FileAttributeTagInfo, &tag, sizeof(tag)) == 0 ||
      GetFileInformationByHandle(file, &information) == 0) {
    return std::unexpected(LastError(std::format(L"file information ({})", path)));
  }
  const bool surrogate = IsLinkReparseTag(tag.FileAttributes, tag.ReparseTag);
  if (surrogate || (tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
      information.nNumberOfLinks != 1) {
    return std::unexpected(
        Error::Win32(kReparsePoint,
                     std::format(L"{}: a link, a folder or a file with another hard link", path)));
  }
  return {};
}

[[nodiscard]] Result<wil::unique_hfile> OpenForRead(const std::wstring& path) {
  wil::unique_hfile file(CreateFileW(path.c_str(), GENERIC_READ, kShareAll, nullptr, OPEN_EXISTING,
                                     FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                                     nullptr));
  if (!file) {
    return std::unexpected(LastError(std::format(L"CreateFileW({}, read)", path)));
  }
  if (Result<void> single = CheckSingleFile(file.get(), path); !single) {
    return std::unexpected(single.error());
  }
  return file;
}

[[nodiscard]] Result<std::uint64_t> SizeOf(HANDLE file, const std::wstring& path) {
  LARGE_INTEGER size{};
  if (GetFileSizeEx(file, &size) == 0) {
    return std::unexpected(LastError(std::format(L"GetFileSizeEx({})", path)));
  }
  return static_cast<std::uint64_t>(size.QuadPart);
}

// Reads `count` bytes from the file's current position; stops early at the end of the file.
[[nodiscard]] Result<std::vector<std::byte>> ReadBytes(HANDLE file, std::uint64_t count,
                                                       const std::wstring& path) {
  if (count > std::numeric_limits<std::size_t>::max()) {
    return std::unexpected(Error::Win32(ERROR_FILE_TOO_LARGE, std::format(L"read {}", path)));
  }
  std::vector<std::byte> bytes(static_cast<std::size_t>(count));
  std::size_t filled = 0;
  while (filled < bytes.size()) {
    const auto chunk = static_cast<DWORD>(
        std::min<std::size_t>(bytes.size() - filled, std::numeric_limits<DWORD>::max()));
    DWORD read = 0;
    if (ReadFile(file, std::span(bytes).subspan(filled).data(), chunk, &read, nullptr) == 0) {
      return std::unexpected(LastError(std::format(L"ReadFile({})", path)));
    }
    if (read == 0) {
      break;  // The file shrank since its size was read.
    }
    filled += read;
  }
  bytes.resize(filled);
  return bytes;
}

}  // namespace

struct AppendFile::State {
  wil::unique_hfile file;
  std::wstring path;
};

Result<AppendFile> AppendFile::Open(const std::wstring& path) {
  auto state = std::make_unique<State>();
  state->file.reset(CreateFileW(path.c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                                FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (!state->file) {
    return std::unexpected(LastError(std::format(L"CreateFileW({}, append)", path)));
  }
  if (Result<void> single = CheckSingleFile(state->file.get(), path); !single) {
    return std::unexpected(single.error());
  }
  state->path = path;
  return AppendFile(std::move(state));
}

AppendFile::AppendFile(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
AppendFile::AppendFile(AppendFile&& other) noexcept = default;
AppendFile& AppendFile::operator=(AppendFile&& other) noexcept = default;
AppendFile::~AppendFile() = default;

Result<void> AppendFile::Write(std::span<const std::byte> bytes) const {
  if (bytes.size() > std::numeric_limits<DWORD>::max()) {
    return std::unexpected(
        Error::Win32(ERROR_ARITHMETIC_OVERFLOW, std::format(L"WriteFile({})", state_->path)));
  }
  const auto count = static_cast<DWORD>(bytes.size());
  DWORD written = 0;
  if (WriteFile(state_->file.get(), bytes.data(), count, &written, nullptr) == 0) {
    return std::unexpected(LastError(std::format(L"WriteFile({})", state_->path)));
  }
  if (written != count) {
    return std::unexpected(
        Error::Win32(ERROR_WRITE_FAULT,
                     std::format(L"WriteFile({}): {} of {} bytes", state_->path, written, count)));
  }
  return {};
}

Result<std::uint64_t> AppendFile::Size() const { return SizeOf(state_->file.get(), state_->path); }

Result<std::vector<std::byte>> ReadFileCapped(const std::wstring& path, std::uint64_t cap) {
  Result<wil::unique_hfile> file = OpenForRead(path);
  if (!file) {
    return std::unexpected(file.error());
  }
  const Result<std::uint64_t> size = SizeOf(file->get(), path);
  if (!size) {
    return std::unexpected(size.error());
  }
  if (*size > cap) {
    return std::unexpected(Error::Win32(
        ERROR_FILE_TOO_LARGE, std::format(L"read {}: {} bytes, cap {}", path, *size, cap)));
  }
  return ReadBytes(file->get(), *size, path);
}

Result<std::vector<std::byte>> ReadFileTail(const std::wstring& path, std::uint64_t count) {
  Result<wil::unique_hfile> file = OpenForRead(path);
  if (!file) {
    return std::unexpected(file.error());
  }
  const Result<std::uint64_t> size = SizeOf(file->get(), path);
  if (!size) {
    return std::unexpected(size.error());
  }
  const std::uint64_t start = *size > count ? *size - count : 0;
  LARGE_INTEGER offset{};
  offset.QuadPart = static_cast<LONGLONG>(start);
  if (SetFilePointerEx(file->get(), offset, nullptr, FILE_BEGIN) == 0) {
    return std::unexpected(LastError(std::format(L"SetFilePointerEx({})", path)));
  }
  return ReadBytes(file->get(), *size - start, path);
}

Result<std::vector<std::byte>> ReadFileHead(const std::wstring& path, std::uint64_t count) {
  const wil::unique_hfile file(CreateFileW(path.c_str(), GENERIC_READ, kShareAll, nullptr,
                                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!file) {
    return std::unexpected(LastError(std::format(L"CreateFileW({}, read)", path)));
  }
  return ReadBytes(file.get(), count, path);
}

Result<void> WriteFileReplacing(const std::wstring& path, std::span<const std::byte> bytes) {
  if (bytes.size() > std::numeric_limits<DWORD>::max()) {
    return std::unexpected(Error::Win32(ERROR_FILE_TOO_LARGE, std::format(L"write {}", path)));
  }
  const std::wstring temporary = std::format(L"{}.{}.tmp", path, GetCurrentProcessId());
  {
    // CREATE_NEW, the name itself: a planted link at the temporary name is removed, never
    // written through.
    static_cast<void>(DeleteFileW(temporary.c_str()));
    const wil::unique_hfile file(
        CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!file) {
      return std::unexpected(LastError(std::format(L"CreateFileW({}, write)", temporary)));
    }
    const auto count = static_cast<DWORD>(bytes.size());
    DWORD written = 0;
    std::optional<Error> error;
    if (count != 0 && WriteFile(file.get(), bytes.data(), count, &written, nullptr) == 0) {
      error = LastError(std::format(L"WriteFile({})", temporary));
    } else if (written != count) {
      error = Error::Win32(ERROR_WRITE_FAULT, std::format(L"WriteFile({}): {} of {} bytes",
                                                          temporary, written, count));
    } else if (FlushFileBuffers(file.get()) == 0) {
      error = LastError(std::format(L"FlushFileBuffers({})", temporary));
    }
    if (error) {
      static_cast<void>(DeleteFileW(temporary.c_str()));
      return std::unexpected(*error);
    }
  }
  constexpr DWORD kFlags = MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH;
  for (int attempt = 1;; ++attempt) {
    if (MoveFileExW(temporary.c_str(), path.c_str(), kFlags) != 0) {
      return {};
    }
    const DWORD error = GetLastError();
    if ((error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED) ||
        attempt == kMoveTries) {
      static_cast<void>(DeleteFileW(temporary.c_str()));
      return std::unexpected(Error::Win32(error, std::format(L"MoveFileExW({})", path)));
    }
    Sleep(kMoveRetryMilliseconds);
  }
}

Result<void> MoveFileReplacing(const std::wstring& from, const std::wstring& to) {
  if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) == 0) {
    return std::unexpected(LastError(std::format(L"MoveFileExW({}, {})", from, to)));
  }
  return {};
}

Result<void> DeleteFileAt(const std::wstring& path) {
  if (DeleteFileW(path.c_str()) == 0) {
    return std::unexpected(LastError(std::format(L"DeleteFileW({})", path)));
  }
  return {};
}

Result<PathKind> QueryPathKind(const std::wstring& path) {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
      return PathKind::kMissing;
    }
    return std::unexpected(Error::Win32(error, std::format(L"GetFileAttributesW({})", path)));
  }
  return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ? PathKind::kDirectory : PathKind::kFile;
}

Result<std::vector<DirectoryEntry>> ListDirectory(const std::wstring& folder) {
  const std::wstring pattern = folder + L"\\*";
  WIN32_FIND_DATAW data{};
  const wil::unique_hfind find(
      FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0));
  if (!find) {
    return std::unexpected(LastError(std::format(L"FindFirstFileExW({})", pattern)));
  }
  std::vector<DirectoryEntry> entries;
  for (bool more = true; more; more = FindNextFileW(find.get(), &data) != 0) {
    const std::wstring_view name(static_cast<const wchar_t*>(data.cFileName));
    if (name == L"." || name == L"..") {
      continue;
    }
    const std::uint64_t ticks =
        (std::uint64_t{data.ftLastWriteTime.dwHighDateTime} << kFileTimeHighShift) |
        data.ftLastWriteTime.dwLowDateTime;
    // MSVC's file_clock counts FILETIME units (100 ns since 1601).
    entries.push_back(
        DirectoryEntry{.name = std::wstring(name),
                       .directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0,
                       .last_write = std::chrono::file_clock::time_point(
                           std::chrono::file_clock::duration(static_cast<std::int64_t>(ticks)))});
  }
  const DWORD error = GetLastError();
  if (error != ERROR_NO_MORE_FILES) {
    return std::unexpected(Error::Win32(error, std::format(L"FindNextFileW({})", pattern)));
  }
  return entries;
}

}  // namespace qi::native
