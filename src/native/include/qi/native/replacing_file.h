#pragma once

#include <cstddef>
#include <memory>
#include <span>
#include <string>

#include "qi/common/expected.h"

namespace qi::native {

// A file written in parts and moved into place whole. Create makes `<path>.<pid>.tmp` in the same
// folder (a file or link already at that name is deleted first, never written through); Commit
// moves it over `path`. Until then `path` is unchanged, and the destructor deletes the temporary
// file. Every call blocks: use it on a worker.
class ReplacingFile {
 public:
  [[nodiscard]] static Result<ReplacingFile> Create(const std::wstring& path);

  ReplacingFile(ReplacingFile&& other) noexcept;
  ReplacingFile& operator=(ReplacingFile&& other) noexcept;
  ReplacingFile(const ReplacingFile&) = delete;
  ReplacingFile& operator=(const ReplacingFile&) = delete;
  ~ReplacingFile();

  // One WriteFile call. ERROR_FILE_TOO_LARGE for 4 GiB or more; ERROR_WRITE_FAULT when fewer bytes
  // were written.
  [[nodiscard]] Result<void> Write(std::span<const std::byte> bytes);
  // Flushes the file and moves it over the path (MoveFileExW, MOVEFILE_REPLACE_EXISTING |
  // MOVEFILE_WRITE_THROUGH). A move that fails with ERROR_SHARING_VIOLATION or ERROR_ACCESS_DENIED
  // (a reader without delete sharing, a scanner) is retried every 25 ms for 250 ms. The last call:
  // after a failure the temporary file is deleted.
  [[nodiscard]] Result<void> Commit();

 private:
  struct State;
  explicit ReplacingFile(std::unique_ptr<State> state) noexcept;

  std::unique_ptr<State> state_;
};

}  // namespace qi::native
