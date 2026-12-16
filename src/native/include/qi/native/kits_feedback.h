#pragma once

#include <cstdint>

namespace qi::native {

// The machine's opt-in to the Windows Kits feedback program: the OptIn value under
// HKLM\SOFTWARE\Microsoft\Windows Kits\Ceip and its Wow6432Node copy, which dbghelp.dll reads.
enum class KitsFeedback : std::uint8_t { kOff, kOn };

// kOff only when each of the two keys, or its OptIn value, is absent or the value is a REG_DWORD of
// 0. Anything else counts as on, a read that fails included.
[[nodiscard]] KitsFeedback QueryKitsFeedback() noexcept;

}  // namespace qi::native
