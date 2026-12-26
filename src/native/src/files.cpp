#include "qi/native/files.h"

#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "bounded_open.h"
#include "file_handles.h"
#include "nt/ntdll.h"
#include "qi/native/folders.h"
#include "qi/native/open_file.h"
#include "qi/native/replacing_file.h"
#include "qi/native/text.h"

namespace qi::native {
namespace {

using detail::HeldDirectoryAccess;

constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
constexpr unsigned kFileTimeHighShift = 32;

[[nodiscard]] Error LastError(const std::wstring& operation) {
  const DWORD error = GetLastError();
  return Error::Win32(error, operation);
}

constexpr std::uint32_t kReparsePoint = ERROR_REPARSE_POINT_ENCOUNTERED;

// `opened`, unless it is a link or a file with a second name: a symbolic link, mount point
// or hard link would carry a read or write to another file. Another reparse tag (a OneDrive file)
// is read and written in place, as HeldDirectory treats folders.
[[nodiscard]] Result<wil::unique_hfile> Single(Result<wil::unique_hfile> opened,
                                               const std::wstring& path) {
  if (opened) {
    if (const Result<void> single = CheckSingleFile(opened->get(), path); !single) {
      return std::unexpected(single.error());
    }
  }
  return opened;
}

[[nodiscard]] Result<wil::unique_hfile> OpenForRead(const HeldDirectory& folder,
                                                    std::wstring_view name,
                                                    const std::wstring& path) {
  return Single(
      detail::OpenRelative(
          HeldDirectoryAccess::HandleOf(folder), name, path,
          {.access = FILE_GENERIC_READ, .share = kShareAll, .options = nt::kFileNonDirectoryFile}),
      path);
}

[[nodiscard]] Result<wil::unique_hfile> OpenForRead(const std::wstring& path) {
  return Single(
      detail::OpenByPath(path, {.access = FILE_GENERIC_READ,
                                .share = kShareAll,
                                .options = nt::kFileNonDirectoryFile | nt::kFileOpenReparsePoint}),
      path);
}

[[nodiscard]] Result<std::vector<std::byte>> ReadCapped(const Result<wil::unique_hfile>& file,
                                                        const std::wstring& path,
                                                        std::uint64_t cap) {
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

[[nodiscard]] Result<void> WriteAll(Result<ReplacingFile> file, std::span<const std::byte> bytes) {
  if (!file) {
    return std::unexpected(file.error());
  }
  return file->Write(bytes).and_then([&file] { return file->Commit(); });
}

[[nodiscard]] bool IsDriveLetter(wchar_t letter) noexcept {
  return (letter >= L'A' && letter <= L'Z') || (letter >= L'a' && letter <= L'z');
}

// The root of `path` as GetDriveTypeW takes it, for X:\... and \\?\Volume{...}\...; empty for
// every other form, which can lead to a server or a pipe.
[[nodiscard]] std::wstring RootOf(std::wstring_view path) {
  constexpr std::wstring_view kPrefix = LR"(\\?\)";
  constexpr std::wstring_view kVolume = L"Volume{";
  constexpr std::size_t kDriveRoot = 3;  // C:\.
  const bool prefixed = path.starts_with(kPrefix);
  const std::wstring_view rest = path.substr(prefixed ? kPrefix.size() : 0);
  if (rest.size() >= kDriveRoot && IsDriveLetter(rest.front()) &&
      rest.substr(1).starts_with(LR"(:\)")) {
    return std::wstring(rest.substr(0, kDriveRoot));
  }
  const std::wstring_view device = rest.substr(0, rest.find(L'\\'));
  const bool volume = prefixed && device.size() < rest.size() && device.ends_with(L'}') &&
                      EqualsIgnoringCase(device.substr(0, kVolume.size()), kVolume);
  return volume ? std::wstring(kPrefix).append(device) + L'\\' : std::wstring();
}

}  // namespace

Result<std::uint64_t> SizeOf(HANDLE file, const std::wstring& path) {
  LARGE_INTEGER size{};
  if (GetFileSizeEx(file, &size) == 0) {
    return std::unexpected(LastError(std::format(L"GetFileSizeEx({})", path)));
  }
  return static_cast<std::uint64_t>(size.QuadPart);
}

Result<std::vector<std::byte>> ReadBytes(HANDLE file, std::uint64_t count,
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

struct AppendFile::State {
  wil::unique_hfile file;
  std::wstring path;
};

Result<AppendFile> AppendFile::Open(const HeldDirectory& folder, std::wstring_view name) {
  auto state = std::make_unique<State>();
  state->path = folder.Child(name);
  Result<wil::unique_hfile> file =
      Single(detail::OpenRelative(HeldDirectoryAccess::HandleOf(folder), name, state->path,
                                  {.access = FILE_APPEND_DATA,
                                   .share = FILE_SHARE_READ | FILE_SHARE_DELETE,
                                   .disposition = nt::kFileOpenIf,
                                   .options = nt::kFileNonDirectoryFile}),
             state->path);
  if (!file) {
    return std::unexpected(file.error());
  }
  state->file = *std::move(file);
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
  return ReadCapped(OpenForRead(path), path, cap);
}

Result<std::vector<std::byte>> ReadFileCapped(const HeldDirectory& folder, std::wstring_view name,
                                              std::uint64_t cap) {
  const std::wstring path = folder.Child(name);
  return ReadCapped(OpenForRead(folder, name, path), path, cap);
}

Result<std::vector<std::byte>> ReadFileTail(const HeldDirectory& folder, std::wstring_view name,
                                            std::uint64_t count) {
  const std::wstring path = folder.Child(name);
  const Result<wil::unique_hfile> file = OpenForRead(folder, name, path);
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
  return ReadFileRange(path, {.offset = 0, .count = count});
}

Result<std::vector<std::byte>> ReadFileRange(const std::wstring& path, ByteRange range) {
  const Result<OpenFile> file = OpenFile::Open(path);
  if (!file) {
    return std::unexpected(file.error());
  }
  return file->Read(range);
}

bool OnLocalDrive(std::wstring_view path, const DriveTypeOf& drive_type) {
  const std::wstring root = RootOf(path);
  if (root.empty()) {
    return false;
  }
  // DRIVE_UNKNOWN and DRIVE_NO_ROOT_DIR include a letter pointed at a pipe.
  const unsigned int type = drive_type(root);
  return type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_CDROM ||
         type == DRIVE_RAMDISK;
}

bool OnLocalDrive(std::wstring_view path) {
  return OnLocalDrive(path, [](const std::wstring& root) { return GetDriveTypeW(root.c_str()); });
}

Result<FileStamp> QueryFileStamp(const std::wstring& path) {
  WIN32_FILE_ATTRIBUTE_DATA data{};
  if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) == 0) {
    return std::unexpected(LastError(std::format(L"GetFileAttributesExW({})", path)));
  }
  constexpr unsigned kHighShift = 32;
  return FileStamp{
      .size = (std::uint64_t{data.nFileSizeHigh} << kHighShift) | data.nFileSizeLow,
      .last_write = (std::uint64_t{data.ftLastWriteTime.dwHighDateTime} << kHighShift) |
                    data.ftLastWriteTime.dwLowDateTime};
}

Result<void> WriteFileReplacing(const std::wstring& path, std::span<const std::byte> bytes) {
  return WriteAll(ReplacingFile::Create(path), bytes);
}

Result<void> WriteFileReplacing(const HeldDirectory& folder, std::wstring_view name,
                                std::span<const std::byte> bytes) {
  return WriteAll(ReplacingFile::Create(folder, name), bytes);
}

Result<void> RenameReplacing(const HeldDirectory& folder, const NameChange& names) {
  const HANDLE held = HeldDirectoryAccess::HandleOf(folder);
  const std::wstring path = folder.Child(names.from);
  const Result<wil::unique_hfile> file =
      Single(detail::OpenRelative(
                 held, names.from, path,
                 {.access = DELETE, .share = kShareAll, .options = nt::kFileNonDirectoryFile}),
             path);
  if (!file) {
    return std::unexpected(file.error());
  }
  const std::uint32_t renamed = detail::RenameWithin(
      {.file = file->get(), .folder = held, .name = names.to, .replace = true});
  return renamed == ERROR_SUCCESS ? Result<void>()
                                  : std::unexpected(Error::Win32(
                                        renamed, std::format(L"rename {} to {}", path, names.to)));
}

Result<void> RemoveFile(const HeldDirectory& folder, std::wstring_view name) {
  return detail::RemoveRelative(HeldDirectoryAccess::HandleOf(folder), name, folder.Child(name));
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

Result<void> CheckSingleFile(HANDLE file, const std::wstring& path) {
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

}  // namespace qi::native
