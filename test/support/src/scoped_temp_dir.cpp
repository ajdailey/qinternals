#include "qi/test_support/scoped_temp_dir.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <exception>
#include <format>
#include <random>
#include <string>
#include <system_error>
#include <utility>

namespace qi::test_support {
namespace {

// Attempts at a fresh name before giving up; a collision needs the same process id, counter
// and random value.
constexpr int kAttempts = 16;

// A number no other ScopedTempDir of this process has used.
[[nodiscard]] std::uint32_t NextId() noexcept {
  static std::atomic<std::uint32_t> next{0};
  return next++;
}

// `path` with each 8.3 short component expanded (GetLongPathNameW), the form the product reports.
// A hosted runner's temp directory is a short path (RUNNER~1).
[[nodiscard]] std::filesystem::path LongPath(const std::filesystem::path& path) {
  const std::wstring& name = path.native();
  const DWORD needed = GetLongPathNameW(name.c_str(), nullptr, 0);
  std::wstring result(needed, L'\0');
  const DWORD length = needed == 0 ? 0 : GetLongPathNameW(name.c_str(), result.data(), needed);
  if (length == 0 || length >= needed) {
    throw std::filesystem::filesystem_error(
        "GetLongPathNameW", path,
        std::error_code(static_cast<int>(GetLastError()), std::system_category()));
  }
  result.resize(length);
  return result;
}

}  // namespace

ScopedTempDir::ScopedTempDir() {
  const std::filesystem::path root = LongPath(std::filesystem::temp_directory_path());
  std::random_device random;
  for (int attempt = 0; attempt < kAttempts; ++attempt) {
    std::filesystem::path candidate =
        root / std::format(L"qi-test-{}-{}-{:08x}", GetCurrentProcessId(), NextId(), random());
    if (std::filesystem::create_directory(candidate)) {
      path_ = std::move(candidate);
      return;
    }
  }
  throw std::filesystem::filesystem_error("no unused temporary directory name", root,
                                          std::make_error_code(std::errc::file_exists));
}

ScopedTempDir::~ScopedTempDir() {
  try {
    std::error_code error;
    // The prefix takes a path of any length.
    std::filesystem::remove_all(LR"(\\?\)" + path_.wstring(), error);
    if (error) {
      ADD_FAILURE() << "cannot remove " << path_.wstring() << ": " << error.message();
    }
  } catch (...) {
    std::terminate();  // Out of memory while reporting: the test run cannot go on.
  }
}

}  // namespace qi::test_support
