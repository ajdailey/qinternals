#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/files.h"

namespace qi::native {

class PrivateFile;
class RunUser;

// A folder held open whose security is checked: its owner is this process's user, SYSTEM or the
// Administrators group, and no other account can write, create or delete in it or change its
// security. Every folder and file below it is created and opened by handle relative to it
// (NtCreateFile with a root directory), so no path below it is resolved by name, and a reparse
// point is refused at each level. Folders and files it creates are owner-only; in a folder that
// fails CheckFolderOfUser (run_user.h) under Ancestors::kChecked, and at every level below it, they
// belong to the Administrators group instead and take the entries of the folder they are made in,
// so that a run as administrator gives the user no access there. Held without delete sharing: the
// folder cannot be renamed or deleted while the object lives. Blocks on the file system: call it
// from a worker.
class PrivateFolder {
 public:
  enum class Create : std::uint8_t { kNo, kIfMissing };
  // Whether the folders above it are checked too: kChecked refuses one that an untrusted account
  // owns, can delete or rename, or whose contents it can delete (CheckNoOtherRenamer), since that
  // account could rename the folder away and put another in its place.
  enum class Ancestors : std::uint8_t { kTrusted, kChecked };

  // Opens `path` (no junction or link on the way: the final path must name it) and checks it. With
  // kIfMissing a missing folder is created owner-only. A missing parent is created too, through the
  // folder above it: owner-only under kChecked, else with the security that folder gives it. Fails
  // with ERROR_FILE_NOT_FOUND or ERROR_PATH_NOT_FOUND for a missing folder under kNo,
  // ERROR_INVALID_OWNER for another owner, ERROR_ACCESS_DENIED naming the account that can write,
  // or under kChecked a folder above it that fails its check. Under kChecked the nearest existing
  // folder above a missing one must pass CheckFolderOfUser (run_user.h) for the process's user, on
  // the handle the missing folders are then made through: else kCannotMake, and nothing is made.
  [[nodiscard]] static Result<PrivateFolder> Open(const std::wstring& path, Create create,
                                                  Ancestors ancestors);
  // Open for `user`, for tests.
  [[nodiscard]] static Result<PrivateFolder> Open(const std::wstring& path, Create create,
                                                  Ancestors ancestors, const RunUser& user);
  static constexpr std::uint32_t kCannotMake = 82;  // ERROR_CANNOT_MAKE

  PrivateFolder(PrivateFolder&& other) noexcept;
  PrivateFolder& operator=(PrivateFolder&& other) noexcept;
  PrivateFolder(const PrivateFolder&) = delete;
  PrivateFolder& operator=(const PrivateFolder&) = delete;
  ~PrivateFolder();

  // The child folder `name`, a plain name with no separator, checked as Open checks; created
  // under kIfMissing, owner-only or with inherited entries as the class says. ERROR_FILE_NOT_FOUND
  // when it is missing under kNo; ERROR_ACCESS_DENIED, nothing made, when the entries it would
  // inherit let another account write.
  [[nodiscard]] Result<PrivateFolder> Child(std::wstring_view name, Create create) const;
  // A new file `name` for writing and reading, with the security of a new child folder and its
  // refusal; ERROR_FILE_EXISTS when the name is taken.
  [[nodiscard]] Result<PrivateFile> NewFile(std::wstring_view name) const;
  // The file `name` for reading, checked: a link, a folder, a file with a second hard link or one
  // another account can write is refused. ERROR_FILE_NOT_FOUND when it is missing. Shared for read
  // only: while it is open nobody writes, renames, replaces or deletes the file.
  [[nodiscard]] Result<PrivateFile> ExistingFile(std::wstring_view name) const;
  // Deletes the file `name`; a link is deleted itself, never what it names.
  [[nodiscard]] Result<void> RemoveFile(std::wstring_view name) const;

  // The folder's path: the final path for the folder Open opened, and a child's name below it.
  [[nodiscard]] const std::wstring& path() const noexcept;

 private:
  friend class PrivateFile;
  struct State;
  explicit PrivateFolder(std::unique_ptr<State> state) noexcept;

  std::unique_ptr<State> state_;
};

// A file opened through a PrivateFolder.
class PrivateFile {
 public:
  PrivateFile(PrivateFile&& other) noexcept;
  PrivateFile& operator=(PrivateFile&& other) noexcept;
  PrivateFile(const PrivateFile&) = delete;
  PrivateFile& operator=(const PrivateFile&) = delete;
  ~PrivateFile();

  // Appends `bytes` (a file from NewFile).
  [[nodiscard]] Result<void> Write(std::span<const std::byte> bytes) const;
  // The bytes of `range`, fewer at the end of the file.
  [[nodiscard]] Result<std::vector<std::byte>> Read(ByteRange range) const;
  [[nodiscard]] Result<std::uint64_t> Size() const;
  // Renames the file (from NewFile) into `folder` as `name`, replacing a file there, through the
  // two handles (FileRenameInfo with the folder as its root directory). Its security stays.
  [[nodiscard]] Result<void> MoveInto(const PrivateFolder& folder, std::wstring_view name) const;
  // Deletes the file (from NewFile) when this handle closes.
  [[nodiscard]] Result<void> Delete() const;

 private:
  friend class PrivateFolder;
  struct State;
  explicit PrivateFile(std::unique_ptr<State> state) noexcept;

  std::unique_ptr<State> state_;
};

}  // namespace qi::native
