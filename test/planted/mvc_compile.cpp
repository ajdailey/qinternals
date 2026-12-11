// Planted: a core source calls MessageBoxW. Core targets compile with NOUSER, so the build
// fails with C3861 (identifier not found).

#include <windows.h>

namespace qi::planted {

int ShowMessage() { return MessageBoxW(nullptr, L"planted", L"planted", MB_OK); }

}  // namespace qi::planted
