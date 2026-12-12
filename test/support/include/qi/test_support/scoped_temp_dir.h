#pragma once

#include <filesystem>

namespace qi::test_support {

// A new empty directory under the user's temp directory, in long form (no 8.3 components), removed
// with its contents when the object is destroyed. A removal that fails is reported as a test
// failure (ADD_FAILURE): a file held open without FILE_SHARE_DELETE, or the directory as a
// process's current directory. A handle opened with FILE_SHARE_DELETE does not stop the removal, so
// HandleCountGuard is the check for a leaked handle.
class ScopedTempDir {
 public:
  // Throws std::filesystem::filesystem_error when no directory can be created.
  ScopedTempDir();
  ScopedTempDir(const ScopedTempDir&) = delete;
  ScopedTempDir& operator=(const ScopedTempDir&) = delete;
  ScopedTempDir(ScopedTempDir&&) = delete;
  ScopedTempDir& operator=(ScopedTempDir&&) = delete;
  ~ScopedTempDir();

  [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

 private:
  std::filesystem::path path_;
};

}  // namespace qi::test_support
