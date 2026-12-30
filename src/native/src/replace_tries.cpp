#include "replace_tries.h"

#include <windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <stop_token>
#include <string>
#include <utility>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/replacing_file.h"

namespace qi::native {
namespace {

constexpr int kFirstBeside = 2;
constexpr int kLastBeside = 999;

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
  return Error::Win32(code, std::format(L"rename to {}", path));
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
    if (InUse(moved)) {
      break;
    }
    if (!Exists(moved)) {
      return std::unexpected(MoveError(refused, path));
    }
  }
  if (stop.stop_requested()) {
    return std::unexpected(MoveError(ERROR_CANCELLED, path));
  }
  return PlacedFile{.path = file.temporary, .held = true};
}

}  // namespace qi::native
