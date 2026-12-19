#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "qi/common/process_key.h"

namespace qi::etw {

inline constexpr std::wstring_view kSessionPrefix = L"QInternals-";

// QInternals-<kind>-<pid>-<create time>: a session of `kind` (lower-case ASCII letters) that
// process `owner` started, both numbers in decimal.
[[nodiscard]] std::wstring SessionName(std::wstring_view kind, const ProcessKey& owner);

struct SessionOwner {
  std::wstring kind;
  ProcessKey owner{};

  friend bool operator==(const SessionOwner&, const SessionOwner&) = default;
};

// The kind and owner of a name SessionName writes; nullopt for any other name: QInternals-Boot,
// a test session, another program's, a kind that is not lower-case letters, a number with a
// sign, a leading zero or a value past its type.
[[nodiscard]] std::optional<SessionOwner> ParseSessionName(std::wstring_view name);

}  // namespace qi::etw
