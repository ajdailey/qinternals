#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"

namespace qi::native {

class HeldDirectory;

// Where ReplacingFile::CommitOrKeep left the file.
struct PlacedFile {
  std::wstring path{};
  // `path` is the temporary name: another program has the file open, or no name could be had.
  bool held = false;

  friend bool operator==(const PlacedFile&, const PlacedFile&) = default;
};

// Who may open a file a ReplacingFile makes.
enum class Readers : std::uint8_t {
  kAsFolder,  // Whoever the folder's access list lets read a new file in it.
  // This process's user, the Administrators group and SYSTEM, with full access, and nobody else. A
  // file at the path whose access list lets in none but these, and lets the user read, hands its
  // own list on: it lets in the same accounts or fewer. As kAsFolder on a volume without access
  // lists (FAT, exFAT, some shares).
  kUserAndAdministrators,
};

// The bytes of a volume. `free` is what this user may still use of it, by a quota too.
struct VolumeSpace {
  std::uint64_t free = 0;
  std::uint64_t total = 0;

  friend bool operator==(const VolumeSpace&, const VolumeSpace&) = default;
};

// The calls of a ReplacingFile that can fail once it is made.
enum class ReplacingStep : std::uint8_t { kWrite, kRename };

struct ReplacingOptions {
  Readers readers = Readers::kAsFolder;
  // Gets a WARN with the name of a temporary file that stays; it must outlive the object.
  LogSink* log = nullptr;
  // Called before each WriteFile and each rename; an error other than ERROR_SUCCESS is that call's,
  // which is not made. Set by tests only.
  std::function<std::uint32_t(ReplacingStep step)> before_step{};
  // What Space gives. Set by tests only.
  std::function<VolumeSpace()> space{};
};

// A file written in parts and moved into place whole. Create holds the folder and makes a new file
// `<name>.<8 random hexadecimal digits>.tmp` in it, which no other program can open to read, write
// or delete until the commit; Commit gives it the name asked for. The file is created, renamed and
// deleted through the two handles: once Create returned, no change of a folder's name or link
// leads the file or the rename elsewhere. Until the commit the path is unchanged, and the
// destructor deletes the temporary file. One that a process ended first leaves or that
// CommitOrKeep keeps is not deleted later. Every call blocks: use it on a worker.
class ReplacingFile {
 public:
  // The file `path`; its folder is reached through links. ERROR_PATH_NOT_FOUND for a missing
  // folder, ERROR_INVALID_NAME for a path that names no file in a folder (a stream, a device).
  [[nodiscard]] static Result<ReplacingFile> Create(const std::wstring& path,
                                                    ReplacingOptions options = {});
  // The file `name` in `folder`, which can be closed before this object.
  [[nodiscard]] static Result<ReplacingFile> Create(const HeldDirectory& folder,
                                                    std::wstring_view name,
                                                    ReplacingOptions options = {});

  ReplacingFile(ReplacingFile&& other) noexcept;
  ReplacingFile& operator=(ReplacingFile&& other) noexcept;
  ReplacingFile(const ReplacingFile&) = delete;
  ReplacingFile& operator=(const ReplacingFile&) = delete;
  ~ReplacingFile();

  // Whether a Commit could replace what is at the path now: ERROR_FILE_READ_ONLY for a read-only
  // file, ERROR_DIRECTORY_NOT_SUPPORTED for a folder, else the error of opening it with DELETE
  // access and no sharing (ERROR_SHARING_VIOLATION for a file another program has open to read,
  // write or delete it, whatever it shares), tried as often as Commit tries its rename. Success
  // when nothing is there. A program that opens the file later, or has it open without such
  // access or mapped as an image now, still makes the Commit fail.
  [[nodiscard]] Result<void> CheckTarget() const;
  // The space of the file's volume now (GetDiskFreeSpaceExW).
  [[nodiscard]] Result<VolumeSpace> Space() const;

  // One WriteFile call. ERROR_FILE_TOO_LARGE for 4 GiB or more; ERROR_WRITE_FAULT when fewer bytes
  // were written. Flushes the file after each 16 MiB, so that Commit has little left to flush.
  [[nodiscard]] Result<void> Write(std::span<const std::byte> bytes);
  // Flushes the file and renames it to the path, over a file there. A rename that fails because
  // another program has that file open or mapped as an image, whatever its access and sharing, or
  // holds an opportunistic lock on it is tried 10 times, about 280 ms in all, and then
  // ERROR_SHARING_VIOLATION. `stop` is looked at after the flush and before each try:
  // ERROR_CANCELLED once requested. The last call: after a failure the path is unchanged and the
  // temporary file is deleted.
  [[nodiscard]] Result<void> Commit(const std::stop_token& stop = {});
  // Commit, but a file at the path that cannot be replaced does not lose this one: it is renamed to
  // the first free name of `<name> (2)<extension>` to `<name> (999)<extension>` in the same folder,
  // never over an existing file. Another name is taken only when the path itself is refused: after
  // Commit's tries, a rename that replaces nothing, and Commit's tries again if a file is there.
  // Each rename is tried as Commit's. While the temporary file itself is in use (a file system
  // filter can have it open), a rename that replaces nothing is tried until 5 s after the first
  // one; the file then keeps its temporary name (PlacedFile::held). It keeps it too when each of
  // those names is taken or one is refused with ERROR_ACCESS_DENIED. Any other failure, such as a
  // full disk, and a stop (ERROR_CANCELLED) delete the file, as in Commit.
  [[nodiscard]] Result<PlacedFile> CommitOrKeep(const std::stop_token& stop = {});

  // Whether a Write, a flush or a rename of this file failed, a cancel included: tells a caller
  // that hands the object on, and reads this after it is gone, a failure of the file from another.
  [[nodiscard]] std::shared_ptr<const bool> failed() const noexcept;

  // Deletes the temporary file, as the destructor does, with the WARN to `log` instead: for a
  // thread that can outlive the log of the options. The last call.
  void Discard(LogSink& log) noexcept;

 private:
  struct State;
  explicit ReplacingFile(std::unique_ptr<State> state) noexcept;
  // Creates the temporary file of `state`, whose folder and names are set.
  [[nodiscard]] static Result<ReplacingFile> CreateIn(std::unique_ptr<State> state);
  // Flushes the file; what the renames work on. Its destructor deletes the file.
  [[nodiscard]] Result<std::unique_ptr<State>> Finish();

  std::unique_ptr<State> state_;
};

}  // namespace qi::native
