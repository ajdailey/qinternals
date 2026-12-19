// Paths that lead to a server or a pipe, in the spellings Windows takes and a process can state.

#pragma once

#include <array>

namespace qi::test_support {

inline constexpr std::array<const wchar_t*, 11> kRemoteSpellings{
    LR"(\\mockserver\share\a.dll)",
    LR"(\/mockserver\share\a.dll)",
    LR"(//mockserver/share/a.dll)",
    LR"(\\.\UNC\mockserver\share\a.dll)",
    LR"(\\?\UNC\mockserver\share\a.dll)",
    LR"(\\?\GLOBALROOT\GLOBAL??\UNC\mockserver\share\a.dll)",
    LR"(\\?\GLOBALROOT\DosDevices\UNC\mockserver\share\a.dll)",
    LR"(\\?\Global\UNC\mockserver\share\a.dll)",
    LR"(\\?\GLOBALROOT\Device\Mup\mockserver\share\a.dll)",
    LR"(\\?\pipe\mock)",
    LR"(\\?\GLOBALROOT\Device\NamedPipe\mock)"};

}  // namespace qi::test_support
