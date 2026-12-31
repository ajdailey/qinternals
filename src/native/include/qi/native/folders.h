#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "qi/common/expected.h"

namespace qi::native {

// How HeldDirectory::Open checks where the handle landed.
enum class FinalPath : std::uint8_t {
  kMustMatch,  // The final path must name the path given: no junction or link on the way.
  kAccept,     // The final path is taken as the path; the folder itself is not a junction or link.
  kFollow,     // Reparse points are followed, the folder itself included; the final path is
               // taken as the path (the executable's own folder).
};

// Whether HeldDirectory::OpenIn creates a missing folder.
enum class IfMissing : std::uint8_t { kFail, kCreate };

namespace detail {
struct HeldDirectoryAccess;
}  // namespace detail

// A folder held open for the life of the object: FILE_LIST_DIRECTORY access, shared for read and
// write but not delete. While held, the folder refuses rename and delete, and so do the folders
// above it (NTFS refuses renaming a folder above an open handle). Except under kFollow, the open
// does not follow a reparse point. A process that can write to the folder can still make it a mount
// point while it is empty, so a name built from path() can lead elsewhere: files in a held folder
// are opened, created, renamed and deleted through its handle, by the calls that take a
// HeldDirectory and a name (files.h, replacing_file.h, OpenIn). An open that another program's
// opportunistic lock holds up ends after about 250 ms with ERROR_SHARING_VIOLATION.
// path() is the handle's final path (GetFinalPathNameByHandleW, normalized): the DOS form, or the
// \\?\Volume{guid} form for a volume mounted without a drive letter.
class HeldDirectory {
 public:
  // Fails with ERROR_REPARSE_POINT_ENCOUNTERED for a name-surrogate reparse point (a junction,
  // symbolic link or mount point; never under kFollow, which follows them) or, under kMustMatch,
  // a final path other than `path` (a junction in an earlier component); ERROR_DIRECTORY for a
  // file. A folder with another reparse tag (a OneDrive placeholder) is held in place.
  [[nodiscard]] static Result<HeldDirectory> Open(const std::wstring& path,
                                                  FinalPath check = FinalPath::kMustMatch);

  // The folder `name` in `parent`, created with the security `parent` gives it under kCreate.
  // Fails as Open for a junction, a link or a file; ERROR_FILE_NOT_FOUND when it is missing under
  // kFail.
  [[nodiscard]] static Result<HeldDirectory> OpenIn(const HeldDirectory& parent,
                                                    std::wstring_view name, IfMissing if_missing);

  // Creates `parent`\`name`, or takes an existing one, and holds it with an owner-only DACL:
  // protected from the parent's entries, one entry granting the process token's user full access,
  // inherited by the files and folders created in it. A new folder belongs to that user. An
  // existing folder is checked as Open does and its owner and DACL read, and the DACL set, through
  // the held handle; what the folder already holds keeps its own security. Fails with
  // ERROR_INVALID_OWNER, the folder unchanged, when its owner is not
  // the user, SYSTEM or the Administrators group; ERROR_ACCESS_DENIED when it admits neither this
  // user nor a read of its owner, as the folder CreateOwnerOnly made for another account does;
  // ERROR_INVALID_SECURITY_DESCR when the DACL does not read back owner-only.
  [[nodiscard]] static Result<HeldDirectory> CreateOwnerOnly(const HeldDirectory& parent,
                                                             std::wstring_view name);

  HeldDirectory(HeldDirectory&& other) noexcept;
  HeldDirectory& operator=(HeldDirectory&& other) noexcept;
  HeldDirectory(const HeldDirectory&) = delete;
  HeldDirectory& operator=(const HeldDirectory&) = delete;
  ~HeldDirectory();

  [[nodiscard]] const std::wstring& path() const noexcept;
  // Whether the folder's owner, read through the handle, is this process's user. A folder that
  // belongs to the Administrators group does not count, though an administrator made it.
  [[nodiscard]] Result<bool> BelongsToUser() const;
  // PathIsAtOrUnder for the two final paths: nullopt when they are in different forms.
  [[nodiscard]] std::optional<bool> IsAtOrUnder(const HeldDirectory& folder) const;
  // path()\name, for a message or a call that has no form with a HeldDirectory.
  [[nodiscard]] std::wstring Child(std::wstring_view name) const;

 private:
  friend struct detail::HeldDirectoryAccess;
  struct State;
  explicit HeldDirectory(std::unique_ptr<State> state) noexcept;

  std::unique_ptr<State> state_;
};

// Deletes the empty folder `name` in `parent` through its handle, one try. Fails with
// ERROR_DIR_NOT_EMPTY for a folder that holds anything, ERROR_REPARSE_POINT_ENCOUNTERED for a
// junction or link, which stays, and ERROR_SHARING_VIOLATION at once for a folder another program
// has open, with an opportunistic lock or without.
[[nodiscard]] Result<void> RemoveEmptyFolder(const HeldDirectory& parent, std::wstring_view name);

// Whether `path` is `folder` or below it, comparing whole components with case ignored; nullopt
// when one is a \\?\Volume{guid} name and the other a DOS name, which cannot be compared. A
// caller that guards on the answer refuses on nullopt.
[[nodiscard]] std::optional<bool> PathIsAtOrUnder(std::wstring_view path, std::wstring_view folder);

// Whether a file or folder with these attributes and reparse tag is a link QInternals refuses: a
// reparse point with a name-surrogate tag (junction, symbolic link, mount point). Another tag (a
// OneDrive placeholder, a deduplicated file) is used in place.
[[nodiscard]] bool IsLinkReparseTag(std::uint32_t attributes, std::uint32_t tag) noexcept;

// Whether `folder`'s DACL is protected and holds exactly one entry: an allow entry for the
// process token's user with FILE_ALL_ACCESS, inherited by files and folders. Fails as
// HeldDirectory::Open for a junction, a link or a file.
[[nodiscard]] Result<bool> HasOwnerOnlyAcl(const std::wstring& folder);

}  // namespace qi::native
