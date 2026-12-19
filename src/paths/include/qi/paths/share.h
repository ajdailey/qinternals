#pragma once

#include <string>
#include <string_view>

#include "qi/paths/local_devices.h"

namespace qi::paths {

// Whether an open of `path` can reach a server, which can hold it without end, or a pipe: true
// unless the path has a form known to stay on this computer. Those are, with or without
// \\?\GLOBALROOT before an NT path:
// - \Device\<name>\..., <name> the device of a fixed, removable, CD-ROM or RAM disk volume
//   (LocalDevices);
// - \SystemRoot\...;
// - a Win32 path that native::OnLocalDrive accepts, also after \??\, \GLOBAL??\ or \DosDevices\.
// Opens no file. A folder link on a local drive that leads to a share is not seen. A path a process
// states is held to native::OnLocalDrive alone.
[[nodiscard]] bool OnShare(std::wstring_view path);
// With `devices` in place of LocalDevices::System().
[[nodiscard]] bool OnShare(std::wstring_view path, LocalDevices& devices);

// `path`, as Windows gives a process's image path, in a form CreateFileW resolves by the drive
// letters of the whole computer: X:\... becomes \\?\GLOBALROOT\GLOBAL??\X:\.... Each process of
// this logon session can point a letter of the session elsewhere, and Windows looks there first. A
// letter the session alone has is not found. Every other form stays.
[[nodiscard]] std::wstring GlobalDrivePath(std::wstring_view path);

}  // namespace qi::paths
