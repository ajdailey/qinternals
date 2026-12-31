#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "bounded_open.h"
#include "file_handles.h"
#include "image_origin.h"
#include "nt/ntdll.h"
#include "qi/native/files.h"
#include "qi/native/folders.h"
#include "qi/native/symbol_helper.h"

namespace qi::native {
namespace {

// Reads `size` bytes at `offset`; whether they are there.
[[nodiscard]] bool ReadAt(HANDLE file, DWORD offset, void* into, DWORD size) noexcept {
  const LARGE_INTEGER at{.QuadPart = offset};
  DWORD read = 0;
  return SetFilePointerEx(file, at, nullptr, FILE_BEGIN) != FALSE &&
         ReadFile(file, into, size, &read, nullptr) != FALSE && read == size;
}

// Whether `file` starts as a PE image does: "MZ", and "PE" where that header says.
[[nodiscard]] bool IsImage(HANDLE file) noexcept {
  IMAGE_DOS_HEADER header{};
  DWORD signature = 0;
  return ReadAt(file, 0, &header, sizeof(header)) && header.e_magic == IMAGE_DOS_SIGNATURE &&
         header.e_lfanew > 0 &&
         ReadAt(file, static_cast<DWORD>(header.e_lfanew), &signature, sizeof(signature)) &&
         signature == IMAGE_NT_SIGNATURE;
}

}  // namespace

Result<SymbolImage> SymbolImage::Open(const std::wstring& path) {
  if (!OnLocalDrive(path)) {
    return std::unexpected(
        Error::Win32(ERROR_NOT_SUPPORTED, std::format(L"{}: not on a local drive", path)));
  }
  Result<wil::unique_hfile> file =
      detail::OpenByPath(path, {.access = FILE_GENERIC_READ,
                                .share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                .options = nt::kFileNonDirectoryFile});
  if (!file) {
    return std::unexpected(file.error());
  }
  const Result<FileIdentityFields> identity = IdentityOfHandle(file->get());
  if (!identity) {
    return std::unexpected(identity.error());
  }
  if (!IsImage(file->get())) {
    return std::unexpected(
        Error::Win32(ERROR_BAD_EXE_FORMAT, std::format(L"{}: not a program image", path)));
  }
  std::wstring searched = path;
  std::optional<HeldDirectory> folder;
  Result<std::optional<SystemFile>> system =
      SystemFolders().and_then([&](const std::vector<SystemFolder>& folders) {
        return AsSystemFile(file->get(), path, folders);
      });
  if (!system) {
    return std::unexpected(system.error());
  }
  if (std::optional<SystemFile>& found = *system) {
    searched = std::move(found->path);
    folder = std::move(found->folder);
  }
  return SymbolImage(file->release(), std::move(searched),
                     {.volume_serial = identity->volume_serial, .file_id = identity->file_id},
                     std::move(folder));
}

SymbolImage::SymbolImage(void* file, std::wstring path, const FileKey& key,
                         std::optional<HeldDirectory> system_folder) noexcept
    : file_(file), path_(std::move(path)), key_(key), system_folder_(std::move(system_folder)) {}

SymbolImage::SymbolImage(SymbolImage&& other) noexcept
    : file_(std::exchange(other.file_, nullptr)),
      path_(std::move(other.path_)),
      key_(other.key_),
      system_folder_(std::move(other.system_folder_)) {}

SymbolImage& SymbolImage::operator=(SymbolImage&& other) noexcept {
  std::swap(file_, other.file_);
  std::swap(path_, other.path_);
  std::swap(key_, other.key_);
  std::swap(system_folder_, other.system_folder_);
  return *this;
}

SymbolImage::~SymbolImage() {
  if (file_ != nullptr) {
    static_cast<void>(CloseHandle(file_));
  }
}

}  // namespace qi::native
