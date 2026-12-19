#include "qi/etw/session_name.h"

#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

#include "qi/common/process_key.h"

namespace qi::etw {
namespace {

constexpr std::uint64_t kDecimalBase = 10;

[[nodiscard]] bool IsLowerLetter(wchar_t c) noexcept { return c >= L'a' && c <= L'z'; }

// `text` as a decimal number no greater than `limit`: digits only, no leading zero but "0".
[[nodiscard]] std::optional<std::uint64_t> ParseDecimal(std::wstring_view text,
                                                        std::uint64_t limit) {
  if (text.empty() || (text.size() > 1 && text.front() == L'0')) {
    return std::nullopt;
  }
  std::uint64_t value = 0;
  for (const wchar_t c : text) {
    if (c < L'0' || c > L'9') {
      return std::nullopt;
    }
    const auto digit = static_cast<std::uint64_t>(c - L'0');
    if (value > (limit - digit) / kDecimalBase) {
      return std::nullopt;
    }
    value = (value * kDecimalBase) + digit;
  }
  return value;
}

}  // namespace

std::wstring SessionName(std::wstring_view kind, const ProcessKey& owner) {
  return std::format(L"{}{}-{}-{}", kSessionPrefix, kind, owner.pid, owner.create_time);
}

std::optional<SessionOwner> ParseSessionName(std::wstring_view name) {
  if (!name.starts_with(kSessionPrefix)) {
    return std::nullopt;
  }
  name.remove_prefix(kSessionPrefix.size());
  const std::size_t kind_end = name.find(L'-');
  if (kind_end == 0 || kind_end == std::wstring_view::npos) {
    return std::nullopt;
  }
  const std::wstring_view kind = name.substr(0, kind_end);
  for (const wchar_t c : kind) {
    if (!IsLowerLetter(c)) {
      return std::nullopt;
    }
  }
  const std::wstring_view numbers = name.substr(kind_end + 1);
  const std::size_t pid_end = numbers.find(L'-');
  if (pid_end == std::wstring_view::npos) {
    return std::nullopt;
  }
  const std::optional<std::uint64_t> pid =
      ParseDecimal(numbers.substr(0, pid_end), std::numeric_limits<std::uint32_t>::max());
  const std::optional<std::uint64_t> created =
      ParseDecimal(numbers.substr(pid_end + 1), std::numeric_limits<std::uint64_t>::max());
  if (!pid || !created) {
    return std::nullopt;
  }
  return SessionOwner{
      .kind = std::wstring(kind),
      .owner = ProcessKey{.pid = static_cast<std::uint32_t>(*pid), .create_time = *created}};
}

}  // namespace qi::etw
