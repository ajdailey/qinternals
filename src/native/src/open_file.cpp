#include "qi/native/open_file.h"

#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "file_handles.h"

namespace qi::native {

struct OpenFile::State {
  wil::unique_hfile file;
  std::wstring path;
};

Result<OpenFile> OpenFile::Open(const std::wstring& path) {
  auto state = std::make_unique<State>();
  state->file.reset(CreateFileW(path.c_str(), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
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
