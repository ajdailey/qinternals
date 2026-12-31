#pragma once

#include <windows.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/folders.h"

namespace qi::native {

struct SystemFolder {
  std::wstring path;  // The final one.
  std::uint64_t volume_serial = 0;

  friend bool operator==(const SystemFolder&, const SystemFolder&) = default;
};

// The folder `path`, links followed; nullopt when there is none. How other programs have it open
// does not matter.
[[nodiscard]] Result<std::optional<SystemFolder>> SystemFolderAt(const std::wstring& path);

// The Windows folder and the Program Files folders, from the system and its registry values, which
// only an administrator can change; never from the environment. An error when one that the computer
// has cannot be read.
[[nodiscard]] Result<std::vector<SystemFolder>> SystemFolders();

// A file of ImageOrigin::kSystem.
struct SystemFile {
  std::wstring path;  // The final one.
  // The file's. While it is held, only a system account changes what is in it.
  HeldDirectory folder;
};

// `file`, open with READ_CONTROL, when it is of kSystem and `folders` are the system's; nullopt
// when it is not, as a file on a volume without such a folder, or when this user may not read its
// folder. An error when it could be and the paths, an owner or its folder cannot be read or held
// for another reason: any program can cause that for a time. `name` is for the calls.
[[nodiscard]] Result<std::optional<SystemFile>> AsSystemFile(HANDLE file, const std::wstring& name,
                                                             std::span<const SystemFolder> folders);

}  // namespace qi::native
