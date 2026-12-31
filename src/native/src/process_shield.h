#pragma once

#include "qi/common/expected.h"

namespace qi::native {

// Closes this process and its token to a program that runs as the same user at a lower integrity
// level, as the symbol helper does. By default such a program may end this process and copy its
// token. For the life of the process:
//
// - The token refuses every access from a lower level.
// - An unelevated process refuses it too.
// - An elevated process instead limits the programs of the desktop, whatever their level, to its
//   basic facts and its end: the taskbar and task lists of unelevated programs go on naming it.
//   They could not read or change it before either.
//
// Call it before the program that must be kept out starts. A second call changes nothing.
[[nodiscard]] Result<void> ShieldThisProcess();

}  // namespace qi::native
