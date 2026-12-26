#include "qi/native/open_file.h"

#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "file_handles.h"
#include "final_path.h"

namespace qi::native {

struct OpenFile::State {
  wil::unique_hfile file;
  std::wstring path;
};

Result<OpenFile> OpenFile::Open(const std::wstring& path, Sharing sharing) {
  auto state = std::make_unique<State>();
  const DWORD share = sharing == Sharing::kAll
                          ? FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE
                          : FILE_SHARE_READ;
  state->file.reset(CreateFileW(path.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL | kIdentifyOnly, nullptr));
  if (!state->file) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, std::format(L"CreateFileW({}, read)", path)));
  }
  state->path = path;
  return OpenFile(std::move(state));
}

OpenFile::OpenFile(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
OpenFile::OpenFile(OpenFile&& other) noexcept = default;
OpenFile& OpenFile::operator=(OpenFile&& other) noexcept = default;
OpenFile::~OpenFile() = default;

Result<FileIdentityFields> OpenFile::Identity() const {
  return IdentityOfHandle(state_->file.get());
}

Result<std::wstring> OpenFile::FinalPath() const { return FinalPathOf(state_->file.get(), path()); }

Result<std::wstring> OpenFile::FinalNtPath() const {
  return FinalNtPathOf(state_->file.get(), path());
}

Result<std::wstring> OpenFile::VolumeName() const {
  // FILE_NAME_INFO: a DWORD length in bytes, then the name; grown on ERROR_MORE_DATA.
  constexpr std::size_t kFirstBytes = 512;
  constexpr std::size_t kMostBytes = 65536;
  for (std::size_t size = kFirstBytes; size <= kMostBytes; size *= 2) {
    std::vector<DWORD> buffer((size + sizeof(DWORD) - 1) / sizeof(DWORD));
    if (GetFileInformationByHandleEx(state_->file.get(), FileNameInfo, buffer.data(),
                                     static_cast<DWORD>(buffer.size() * sizeof(DWORD))) != FALSE) {
      const auto bytes = std::as_bytes(std::span(buffer));
      DWORD length = 0;
      std::memcpy(&length, bytes.data(), sizeof(length));
      const std::size_t chars =
          std::min<std::size_t>(length, bytes.size() - sizeof(DWORD)) / sizeof(wchar_t);
      std::wstring name(chars, L'\0');
      std::memcpy(name.data(), bytes.subspan(sizeof(DWORD)).data(), chars * sizeof(wchar_t));
      return name;
    }
    if (const DWORD error = GetLastError(); error != ERROR_MORE_DATA) {
      return std::unexpected(Error::Win32(error, std::format(L"FileNameInfo({})", path())));
    }
  }
  return std::unexpected(
      Error::Win32(ERROR_MORE_DATA, std::format(L"FileNameInfo({}): too long", path())));
}

Result<bool> OpenFile::EntryPlaceIds() const {
  Result<bool> entry_place =
      EntryPlaceIdsOf(state_->file.get(), WindowsIdentityReads().file_system);
  if (!entry_place) {
    return std::unexpected(Error::Win32(entry_place.error().code(),
                                        std::format(L"GetVolumeInformationByHandleW({})", path())));
  }
  return entry_place;
}

Result<std::uint64_t> OpenFile::Size() const { return SizeOf(state_->file.get(), path()); }

Result<std::vector<std::byte>> OpenFile::Read(ByteRange range) const {
  LARGE_INTEGER start{};
  start.QuadPart = static_cast<LONGLONG>(range.offset);
  if (SetFilePointerEx(state_->file.get(), start, nullptr, FILE_BEGIN) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, std::format(L"SetFilePointerEx({})", path())));
  }
  return ReadBytes(state_->file.get(), range.count, path());
}

const std::wstring& OpenFile::path() const noexcept { return state_->path; }
void* OpenFile::handle() const noexcept { return state_->file.get(); }

}  // namespace qi::native
