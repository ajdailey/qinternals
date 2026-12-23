#include "qi/native/replacing_file.h"

#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <utility>

#include "qi/common/error.h"
#include "replace_tries.h"

namespace qi::native {
namespace {

constexpr DWORD kRetryMilliseconds = 25;
constexpr std::size_t kFlushBytes = std::size_t{16} << 20;

[[nodiscard]] Error LastError(std::wstring operation) {
  const DWORD code = GetLastError();
  return Error::Win32(code, std::move(operation));
}

[[nodiscard]] Result<void> Flush(HANDLE file, const std::wstring& path) {
  return FlushFileBuffers(file) != FALSE
             ? Result<void>()
             : std::unexpected(LastError(std::format(L"FlushFileBuffers({})", path)));
}

}  // namespace

std::uint32_t TryWhileInUse(const std::stop_token& stop,
                            const std::function<std::uint32_t()>& attempt) {
  for (int tries = 1;; ++tries) {
    if (stop.stop_requested()) {
      return ERROR_CANCELLED;
    }
    const std::uint32_t result = attempt();
    if ((result != ERROR_SHARING_VIOLATION && result != ERROR_ACCESS_DENIED) ||
        tries == kReplaceTries) {
      return result;
    }
    Sleep(kRetryMilliseconds);
  }
}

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
  std::size_t unflushed = 0;  // Bytes written since the last flush.
  bool created = false;       // The temporary file is there, for the destructor to delete.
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
  state_->unflushed += count;
  if (state_->unflushed < kFlushBytes) {
    return {};
  }
  state_->unflushed = 0;
  return Flush(state_->file.get(), state_->temporary);
}

Result<void> ReplacingFile::Commit(const std::stop_token& stop) {
  const std::unique_ptr<State> state = std::move(state_);  // Deletes the file on a failure.
  if (Result<void> flushed = Flush(state->file.get(), state->temporary); !flushed) {
    return flushed;
  }
  state->file.reset();
  constexpr DWORD kFlags = MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH;
  const std::uint32_t moved = TryWhileInUse(stop, [&state]() -> std::uint32_t {
    return MoveFileExW(state->temporary.c_str(), state->path.c_str(), kFlags) != FALSE
               ? ERROR_SUCCESS
               : GetLastError();
  });
  if (moved != ERROR_SUCCESS) {
    return std::unexpected(Error::Win32(moved, std::format(L"MoveFileExW({})", state->path)));
  }
  state->created = false;
  return {};
}

Result<void> CheckReplaceable(const std::wstring& path) {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_READONLY) != 0) {
    return std::unexpected(Error::Win32(ERROR_FILE_READ_ONLY, path));
  }
  const std::uint32_t opened = TryWhileInUse({}, [&path]() -> std::uint32_t {
    // No sharing: the move fails beside any reader, also one that shares delete access. The name
    // itself, as the move takes it: a link's target is not opened.
    const wil::unique_hfile file(CreateFileW(path.c_str(), DELETE, 0, nullptr, OPEN_EXISTING,
                                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                                             nullptr));
    return file ? ERROR_SUCCESS : GetLastError();
  });
  if (opened == ERROR_SUCCESS || opened == ERROR_FILE_NOT_FOUND || opened == ERROR_PATH_NOT_FOUND) {
    return {};
  }
  return std::unexpected(Error::Win32(opened, std::format(L"CreateFileW({}, replace)", path)));
}

}  // namespace qi::native
