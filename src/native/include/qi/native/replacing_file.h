#pragma once

#include <cstddef>
#include <memory>
#include <span>
#include <stop_token>
#include <string>

#include "qi/common/expected.h"

namespace qi::native {

// A file written in parts and moved into place whole. Create makes `<path>.<pid>.tmp` in the same
// folder (a file or link already at that name is deleted first, never written through); Commit
// moves it over `path`. Until then `path` is unchanged, and the destructor deletes the temporary
// file; a process that ends first leaves it, and only a process with the same PID deletes it later.
// Every call blocks: use it on a worker.
class ReplacingFile {
 public:
  [[nodiscard]] static Result<ReplacingFile> Create(const std::wstring& path);

  ReplacingFile(ReplacingFile&& other) noexcept;
  ReplacingFile& operator=(ReplacingFile&& other) noexcept;
  ReplacingFile(const ReplacingFile&) = delete;
  ReplacingFile& operator=(const ReplacingFile&) = delete;
  ~ReplacingFile();

  // One WriteFile call. ERROR_FILE_TOO_LARGE for 4 GiB or more; ERROR_WRITE_FAULT when fewer bytes
  // were written. Flushes the file after each 16 MiB, so that Commit has little left to flush.
  [[nodiscard]] Result<void> Write(std::span<const std::byte> bytes);
  // Flushes the file and moves it over the path (MoveFileExW, MOVEFILE_REPLACE_EXISTING |
  // MOVEFILE_WRITE_THROUGH). A move that fails with ERROR_SHARING_VIOLATION or ERROR_ACCESS_DENIED
  // (another program has the file open, whatever it shares) is retried every 25 ms for 250 ms.
  // `stop` is looked at after the flush and before each try: ERROR_CANCELLED once requested. The
  // last call: after a failure `path` is unchanged and the temporary file is deleted.
  [[nodiscard]] Result<void> Commit(const std::stop_token& stop = {});
  // Commit, but a file that cannot be replaced after those tries does not lose this one: it is
  // moved to the first free name of `<name> (2)<extension>` to `<name> (999)<extension>` in the
  // same folder, each move tried as Commit's and never over an existing file. Returns the path the
  // file has. When that fails too, the error is the replace's; ERROR_CANCELLED as in Commit.
  [[nodiscard]] Result<std::wstring> CommitOrKeep(const std::stop_token& stop = {});

 private:
  struct State;
  explicit ReplacingFile(std::unique_ptr<State> state) noexcept;
  // Flushes and closes the file; what the moves work on. Its destructor deletes the file.
  [[nodiscard]] Result<std::unique_ptr<State>> Finish();

  std::unique_ptr<State> state_;
};

// Whether a Commit could replace what is at `path` now: ERROR_FILE_READ_ONLY for a read-only file,
// else the error of opening it with DELETE access and no sharing (ERROR_SHARING_VIOLATION for a
// file another program has open, whatever it shares), tried as often as Commit tries its move.
// Success when nothing is there. A program that opens the file later still makes the Commit fail.
// Blocks.
[[nodiscard]] Result<void> CheckReplaceable(const std::wstring& path);

}  // namespace qi::native
