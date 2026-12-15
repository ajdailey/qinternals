#include "pid_text.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace qi::cli::detail {

std::optional<std::uint32_t> PidOf(const std::wstring& text) {
  constexpr std::size_t kMaxDigits = 9;
  constexpr std::uint32_t kDecimal = 10;
  if (text.empty() || text.size() > kMaxDigits ||
      !std::ranges::all_of(text, [](wchar_t c) { return c >= L'0' && c <= L'9'; })) {
    return std::nullopt;
  }
  std::uint32_t pid = 0;
  for (const wchar_t c : text) {
    pid = (pid * kDecimal) + static_cast<std::uint32_t>(c - L'0');
  }
  return pid;
}

}  // namespace qi::cli::detail
