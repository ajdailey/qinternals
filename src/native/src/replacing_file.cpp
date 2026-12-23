#include "qi/native/replacing_file.h"

#include <wil/resource.h>
#include <windows.h>

#include <chrono>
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
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "replace_tries.h"

namespace qi::native {
namespace {

constexpr int kFirstBeside = 2;
constexpr int kLastBeside = 999;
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

// One move of `from` to `to`. ERROR_SUCCESS or its error.
[[nodiscard]] std::uint32_t Move(const std::wstring& from, const std::wstring& to, bool replace) {
  const DWORD over = replace ? DWORD{MOVEFILE_REPLACE_EXISTING} : DWORD{0};
  return MoveFileExW(from.c_str(), to.c_str(), over | MOVEFILE_WRITE_THROUGH) != FALSE
             ? ERROR_SUCCESS
             : GetLastError();
}

[[nodiscard]] bool InUse(std::uint32_t code) noexcept {
  return code == ERROR_SHARING_VIOLATION || code == ERROR_ACCESS_DENIED;
}

[[nodiscard]] bool Exists(std::uint32_t code) noexcept {
  return code == ERROR_ALREADY_EXISTS || code == ERROR_FILE_EXISTS;
}

// `path` with " (number)" before its extension.
[[nodiscard]] std::wstring Numbered(const std::wstring& path, int number) {
  const std::size_t name = path.find_last_of(L"\\/") + 1;  // 0 without a folder.
  const std::size_t dot = path.find_last_of(L'.');
  const std::size_t end = dot == std::wstring::npos || dot <= name ? path.size() : dot;
  return std::format(L"{} ({}){}", path.substr(0, end), number, path.substr(end));
}

[[nodiscard]] Error MoveError(std::uint32_t code, const std::wstring& path) {
  return Error::Win32(code, std::format(L"MoveFileExW({})", path));
}

// TryWhileInUse for a move that replaces nothing: ERROR_SHARING_VIOLATION, the finished file in
// use, is tried again until `until` instead. The stop is looked at after the last try too.
[[nodiscard]] std::uint32_t TryUntilLetGo(const std::stop_token& stop,
                                          const std::function<std::uint32_t()>& attempt,
                                          const RetryClock& clock,
                                          std::chrono::steady_clock::time_point until) {
  int denied = 0;
  while (!stop.stop_requested()) {
    const std::uint32_t result = attempt();
    if (result == ERROR_SHARING_VIOLATION) {
      if (clock.now() >= until) {
        return stop.stop_requested() ? ERROR_CANCELLED : result;
      }
    } else if (result != ERROR_ACCESS_DENIED || ++denied == kReplaceTries) {
      return result;
    }
    clock.pause();
  }
  return ERROR_CANCELLED;
}

}  // namespace

void PauseBetweenTries() noexcept { Sleep(static_cast<DWORD>(kRetryPause.count())); }

std::uint32_t TryWhileInUse(const std::stop_token& stop,
                            const std::function<std::uint32_t()>& attempt,
                            const RetryClock& clock) {
  for (int tries = 1;; ++tries) {
    if (stop.stop_requested()) {
      return ERROR_CANCELLED;
    }
    const std::uint32_t result = attempt();
    if (!InUse(result) || tries == kReplaceTries) {
      return result;
    }
    clock.pause();
  }
}

Result<PlacedFile> MoveOrKeep(const FinishedFile& file, const std::wstring& path,
                              const std::stop_token& stop, const RetryClock& clock) {
  const std::chrono::steady_clock::time_point until = clock.now() + kHeldBound;
  const auto replace = [&] {
    return TryWhileInUse(stop, [&file, &path] { return file.move(path, true); }, clock);
  };
  const auto take = [&](const std::wstring& to) {
    return TryUntilLetGo(stop, [&file, &to] { return file.move(to, false); }, clock, until);
  };
  std::uint32_t refused = replace();
  if (InUse(refused)) {
    // The finished file or the one at `path` can be the one in use. A move that replaces nothing
    // tells which: it opens the finished file alone, and finds a file at `path` only once it has.
    const std::uint32_t moved = take(path);
    if (moved == ERROR_SHARING_VIOLATION) {
      return PlacedFile{.path = file.temporary, .held = true};
    }
    refused = Exists(moved) ? replace() : moved;
  }
  if (refused == ERROR_SUCCESS) {
    return PlacedFile{.path = path};
  }
  if (!InUse(refused)) {
    return std::unexpected(MoveError(refused, path));
  }
  for (int number = kFirstBeside; number <= kLastBeside; ++number) {
    std::wstring beside = Numbered(path, number);
    const std::uint32_t moved = take(beside);
    if (moved == ERROR_SUCCESS) {
      return PlacedFile{.path = std::move(beside)};
    }
    if (moved == ERROR_SHARING_VIOLATION) {
      return PlacedFile{.path = file.temporary, .held = true};
    }
    if (moved == ERROR_CANCELLED) {
      return std::unexpected(MoveError(moved, beside));
    }
    if (!Exists(moved)) {
      break;
    }
  }
  return std::unexpected(MoveError(refused, path));
}

struct ReplacingFile::State {
  State(std::wstring target, std::wstring beside, LogSink* sink)
      : path(std::move(target)), temporary(std::move(beside)), log(sink) {}
  State(const State&) = delete;
  State& operator=(const State&) = delete;
  State(State&&) = delete;
  State& operator=(State&&) = delete;
  ~State() {
    file.reset();
    if (created) {
      Delete();
    }
  }

  void Delete() const noexcept {
    try {
      const std::uint32_t deleted = TryWhileInUse({}, [this]() -> std::uint32_t {
        return DeleteFileW(temporary.c_str()) != FALSE ? ERROR_SUCCESS : GetLastError();
      });
      if (deleted != ERROR_SUCCESS && deleted != ERROR_FILE_NOT_FOUND && log != nullptr &&
          log->Enabled(LogLevel::kWarn)) {
        log->Write(
            LogLevel::kWarn, L"native",
            std::format(
                L"the temporary file stays: {}",
                Error::Win32(deleted, std::format(L"DeleteFileW({})", temporary)).ToString()));
      }
    } catch (...) {
      // No memory for the line or the tries.
      static_cast<void>(DeleteFileW(temporary.c_str()));
    }
  }

  std::wstring path;
  std::wstring temporary;
  LogSink* log;  // Null: a file that stays is not logged.
  wil::unique_hfile file;
  std::size_t unflushed = 0;  // Bytes written since the last flush.
  bool created = false;       // The temporary file is there, for the destructor to delete.
};

Result<ReplacingFile> ReplacingFile::Create(const std::wstring& path, LogSink* log) {
  auto state =
      std::make_unique<State>(path, std::format(L"{}.{}.tmp", path, GetCurrentProcessId()), log);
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

Result<std::unique_ptr<ReplacingFile::State>> ReplacingFile::Finish() {
  std::unique_ptr<State> state = std::move(state_);
  if (const Result<void> flushed = Flush(state->file.get(), state->temporary); !flushed) {
    return std::unexpected(flushed.error());
  }
  state->file.reset();
  return state;
}

Result<void> ReplacingFile::Commit(const std::stop_token& stop) {
  const Result<std::unique_ptr<State>> finished = Finish();
  if (!finished) {
    return std::unexpected(finished.error());
  }
  State& state = **finished;
  const std::uint32_t moved =
      TryWhileInUse(stop, [&state] { return Move(state.temporary, state.path, true); });
  if (moved != ERROR_SUCCESS) {
    return std::unexpected(MoveError(moved, state.path));
  }
  state.created = false;
  return {};
}

Result<PlacedFile> ReplacingFile::CommitOrKeep(const std::stop_token& stop) {
  const Result<std::unique_ptr<State>> finished = Finish();
  if (!finished) {
    return std::unexpected(finished.error());
  }
  State& state = **finished;
  Result<PlacedFile> put =
      MoveOrKeep({.temporary = state.temporary,
                  .move = [&state](const std::wstring& to,
                                   bool replace) { return Move(state.temporary, to, replace); }},
                 state.path, stop);
  state.created = !put;
  return put;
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
