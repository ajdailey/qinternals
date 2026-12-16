#pragma once

#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

#include "qi/common/expected.h"

namespace qi::native {

// SHA-256 in lowercase hexadecimal.
[[nodiscard]] Result<std::wstring> Sha256(std::span<const std::byte> bytes);

// A file whose content has an expected SHA-256, open for the life of the object with read sharing
// only: while it is held nobody writes, replaces, renames or deletes the file.
class PinnedFile {
 public:
  // Hashes the file through the handle it keeps. `path` is the final path, as
  // HeldDirectory::Child gives it. Fails with ERROR_REPARSE_POINT_ENCOUNTERED when the file is a
  // link; ERROR_INVALID_IMAGE_HASH, both hashes in the operation, for another content;
  // ERROR_SHARING_VIOLATION while a writer has it open.
  [[nodiscard]] static Result<PinnedFile> Open(const std::wstring& path, std::wstring_view sha256);

 private:
  explicit PinnedFile(wil::unique_hfile file) noexcept;

  wil::unique_hfile file_;
};

}  // namespace qi::native
