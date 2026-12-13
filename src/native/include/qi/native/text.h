#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/expected.h"

namespace qi::native {

enum class InvalidText : std::uint8_t {
  kFail,     // ERROR_NO_UNICODE_TRANSLATION.
  kReplace,  // Each invalid sequence becomes U+FFFD.
};

// UTF-8 bytes to UTF-16. Fails with ERROR_NO_UNICODE_TRANSLATION on an invalid sequence (an
// overlong form, a surrogate, a code point past U+10FFFF), or ERROR_ARITHMETIC_OVERFLOW past
// 2^31 - 1 bytes.
[[nodiscard]] Result<std::wstring> Utf8ToUtf16(std::string_view bytes);
[[nodiscard]] Result<std::wstring> Utf8ToUtf16(std::span<const std::byte> bytes);

// UTF-16 to UTF-8. `invalid` decides what an unpaired surrogate does.
[[nodiscard]] Result<std::string> Utf16ToUtf8(std::wstring_view text,
                                              InvalidText invalid = InvalidText::kFail);

// Ordinal comparison ignoring case (CompareStringOrdinal), as NTFS and the registry compare names.
[[nodiscard]] bool EqualsIgnoringCase(std::wstring_view left, std::wstring_view right) noexcept;
// The same comparison's order.
[[nodiscard]] std::weak_ordering CompareIgnoringCase(std::wstring_view left,
                                                     std::wstring_view right) noexcept;
// Whether `text` holds `part` under the same comparison (FindStringOrdinal); true for an empty
// `part`.
[[nodiscard]] bool ContainsIgnoringCase(std::wstring_view text, std::wstring_view part) noexcept;

// The upper case of each UTF-16 code unit under the invariant locale (LCMapStringEx,
// LCMAP_UPPERCASE), indexed by code unit: 65,536 entries. A surrogate, and a code unit whose upper
// case is not one code unit, maps to itself.
[[nodiscard]] std::vector<wchar_t> UpperCaseTable();

}  // namespace qi::native
