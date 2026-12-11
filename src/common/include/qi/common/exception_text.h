#pragma once

#include <string>

namespace qi {

// The text of the exception in flight, for a catch (...) block. Narrow text is in no known code
// page, so each byte past ASCII becomes '?'.
[[nodiscard]] std::wstring CurrentExceptionText();

}  // namespace qi
