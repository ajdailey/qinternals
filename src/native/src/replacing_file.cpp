#include "qi/native/replacing_file.h"

#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <utility>

#include "qi/common/error.h"

namespace qi::native {
namespace {

constexpr int kMoveTries = 10;
constexpr DWORD kMoveRetryMilliseconds = 25;

[[nodiscard]] Error LastError(std::wstring operation) {
  const DWORD code = GetLastError();
  return Error::Win32(code, std::move(operation));
}

}  // namespace

struct ReplacingFile::State {
  State(std::wstring target, std::wstring beside)
      : path(std::move(target)), temporary(std::move(beside)) {}
  State(const State&) = delete;
  State& operator=(const State&) = delete;
  State(State&&) = delete;
  State& operator=(State&&) = delete;
  ~State() {
    file.reset();
    if (created) {
      static_cast<void>(DeleteFileW(temporary.c_str()));
    }
  }

  std::wstring path;
  std::wstring temporary;
  wil::unique_hfile file;
  bool created = false;  // The temporary file is there, for the destructor to delete.
};

Result<ReplacingFile> ReplacingFile::Create(const std::wstring& path) {
  auto state =
      std::make_unique<State>(path, std::format(L"{}.{}.tmp", path, GetCurrentProcessId()));
  // CREATE_NEW, the name itself: a planted link at the temporary name is removed, never written
  // through.
  static_cast<void>(DeleteFileW(state->temporary.c_str()));
  state->file.reset(CreateFileW(state->temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (!state->file) {
    return std::unexpected(LastError(std::format(L"CreateFileW({}, write)", state->temporary)));
  }
  state->created = true;
  return ReplacingFile(std::move(state));
}

ReplacingFile::ReplacingFile(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
ReplacingFile::ReplacingFile(ReplacingFile&& other) noexcept = default;
ReplacingFile& ReplacingFile::operator=(ReplacingFile&& other) noexcept = default;
ReplacingFile::~ReplacingFile() = default;

Result<void> ReplacingFile::Write(std::span<const std::byte> bytes) {
  if (bytes.size() > std::numeric_limits<DWORD>::max()) {
    return std::unexpected(
        Error::Win32(ERROR_FILE_TOO_LARGE, std::format(L"write {}", state_->path)));
  }
  const auto count = static_cast<DWORD>(bytes.size());
  DWORD written = 0;
  if (count != 0 &&
      WriteFile(state_->file.get(), bytes.data(), count, &written, nullptr) == FALSE) {
    return std::unexpected(LastError(std::format(L"WriteFile({})", state_->temporary)));
  }
  if (written != count) {
    return std::unexpected(Error::Win32(
        ERROR_WRITE_FAULT,
        std::format(L"WriteFile({}): {} of {} bytes", state_->temporary, written, count)));
  }
  return {};
}

Result<void> ReplacingFile::Commit() {
  const std::unique_ptr<State> state = std::move(state_);  // Deletes the file on a failure.
  if (FlushFileBuffers(state->file.get()) == FALSE) {
    return std::unexpected(LastError(std::format(L"FlushFileBuffers({})", state->temporary)));
  }
  state->file.reset();
  constexpr DWORD kFlags = MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH;
  for (int attempt = 1;; ++attempt) {
    if (MoveFileExW(state->temporary.c_str(), state->path.c_str(), kFlags) != FALSE) {
      state->created = false;
      return {};
    }
    const DWORD error = GetLastError();
    if ((error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED) ||
        attempt == kMoveTries) {
      return std::unexpected(Error::Win32(error, std::format(L"MoveFileExW({})", state->path)));
    }
    Sleep(kMoveRetryMilliseconds);
  }
}

}  // namespace qi::native
