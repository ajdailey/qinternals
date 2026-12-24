#pragma once

#include <cstddef>
#include <memory>
#include <span>
#include <stop_token>
#include <string>

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"

namespace qi::native {

// Where ReplacingFile::CommitOrKeep left the file.
struct PlacedFile {
  std::wstring path{};
  bool held = false;  // `path` is the temporary name: another program has the file open.

  friend bool operator==(const PlacedFile&, const PlacedFile&) = default;
};

// A file written in parts and moved into place whole. Create makes `<path>.<pid>.tmp` in the same
// folder (a file or link already at that name is deleted first, never written through); Commit
// moves it over `path`. Until then `path` is unchanged, and the destructor deletes the temporary
// file, tried as Commit's move while another program has it open (about 280 ms). One that stays,
// that a process ended first leaves or that CommitOrKeep keeps is deleted later only by a Create
// for the same `path` in a process with the same PID, the same process included. Every call blocks:
// use it on a worker.
class ReplacingFile {
 public:
  // `log` gets a WARN with the name of a temporary file that stays; it must outlive the object.
  [[nodiscard]] static Result<ReplacingFile> Create(const std::wstring& path,
                                                    LogSink* log = nullptr);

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
  // (another program has the file open, whatever it shares) is tried 10 times, about 280 ms
  // in all.
  // `stop` is looked at after the flush and before each try: ERROR_CANCELLED once requested. The
  // last call: after a failure `path` is unchanged and the temporary file is deleted.
  [[nodiscard]] Result<void> Commit(const std::stop_token& stop = {});
  // Commit, but a file at `path` that cannot be replaced does not lose this one: it is moved to the
  // first free name of `<name> (2)<extension>` to `<name> (999)<extension>` in the same folder,
  // never over an existing file. Another name is taken only when `path` itself is refused: after
  // Commit's tries, a move that replaces nothing, and Commit's tries again if a file is there.
  // Each move is tried as Commit's. While another program has the temporary file open, a move that
  // replaces nothing is tried until 5 s after the first move; the file then keeps its temporary
  // name (PlacedFile::held). When no free name can be had, the error of the replace;
  // ERROR_CANCELLED as in Commit.
  [[nodiscard]] Result<PlacedFile> CommitOrKeep(const std::stop_token& stop = {});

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
