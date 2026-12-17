#pragma once

#include <string_view>

namespace qi::paths {

// Whether the file at `path` is on a share or a mapped drive, whose server can hold an open of it
// without end. `path` is an NT path (under a network redirector: \Device\Mup or
// \Device\LanmanRedirector; or \??\ and a Win32 path), \\?\GLOBALROOT and an NT path, or a Win32
// path, told by native::OnLocalDrive. Opens no file. A folder link on a local drive that leads to a
// share is not seen.
[[nodiscard]] bool OnShare(std::wstring_view path);

}  // namespace qi::paths
