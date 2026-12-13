#include "qi/native/text.h"

#include <windows.h>

#include <algorithm>
#include <compare>
#include <cstddef>
#include <expected>
#include <limits>
#include <string>
#include <vector>

namespace qi::native {

Result<std::wstring> Utf8ToUtf16(std::string_view bytes) {
  if (bytes.empty()) {
    return std::wstring();
  }
  if (bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return std::unexpected(Error::Win32(ERROR_ARITHMETIC_OVERFLOW, L"MultiByteToWideChar"));
  }
  // A copy for clang-tidy's bugprone-suspicious-stringview-data-usage: the converter receives an
  // explicit length and reads no terminator.
  const std::string owned(bytes);
  const int size = static_cast<int>(owned.size());
  const int count =
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, owned.c_str(), size, nullptr, 0);
  if (count <= 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"MultiByteToWideChar"));
  }
  std::wstring text(static_cast<std::size_t>(count), L'\0');
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, owned.c_str(), size, text.data(), count) !=
      count) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"MultiByteToWideChar"));
  }
  return text;
}

Result<std::wstring> Utf8ToUtf16(std::span<const std::byte> bytes) {
  return Utf8ToUtf16(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

Result<std::string> Utf16ToUtf8(std::wstring_view text, InvalidText invalid) {
  if (text.empty()) {
    return std::string();
  }
  if (text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return std::unexpected(Error::Win32(ERROR_ARITHMETIC_OVERFLOW, L"WideCharToMultiByte"));
  }
  const DWORD flags = invalid == InvalidText::kFail ? WC_ERR_INVALID_CHARS : 0;
  const std::wstring owned(text);
  const int size = static_cast<int>(owned.size());
  const int count =
      WideCharToMultiByte(CP_UTF8, flags, owned.c_str(), size, nullptr, 0, nullptr, nullptr);
  if (count <= 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"WideCharToMultiByte"));
  }
  std::string bytes(static_cast<std::size_t>(count), '\0');
  if (WideCharToMultiByte(CP_UTF8, flags, owned.c_str(), size, bytes.data(), count, nullptr,
                          nullptr) != count) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"WideCharToMultiByte"));
  }
  return bytes;
}

bool EqualsIgnoringCase(std::wstring_view left, std::wstring_view right) noexcept {
  if (left.size() != right.size()) {
    return false;
  }
  if (left.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return false;
  }
  return CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(),
                              static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

std::weak_ordering CompareIgnoringCase(std::wstring_view left, std::wstring_view right) noexcept {
  if (std::max(left.size(), right.size()) >
      static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return left <=> right;
  }
  const int order = CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(),
                                         static_cast<int>(right.size()), TRUE);
  return order == CSTR_LESS_THAN      ? std::weak_ordering::less
         : order == CSTR_GREATER_THAN ? std::weak_ordering::greater
                                      : std::weak_ordering::equivalent;
}

bool ContainsIgnoringCase(std::wstring_view text, std::wstring_view part) noexcept {
  if (part.empty()) {
    return true;
  }
  if (part.size() > text.size() ||
      text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return false;
  }
  return FindStringOrdinal(FIND_FROMSTART, text.data(), static_cast<int>(text.size()), part.data(),
                           static_cast<int>(part.size()), TRUE) >= 0;
}

namespace {

// Maps code units [first, last] of `table` to their upper case in one LCMapStringEx call, or one
// call per code unit when the call does not keep the length.
void MapUpperCase(std::vector<wchar_t>& table, std::size_t first, std::size_t last) {
  const std::wstring source(table.begin() + static_cast<std::ptrdiff_t>(first),
                            table.begin() + static_cast<std::ptrdiff_t>(last) + 1);
  std::wstring upper(source.size(), L'\0');
  const int size = static_cast<int>(source.size());
  if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, source.data(), size, upper.data(), size,
                    nullptr, nullptr, 0) == size) {
    std::ranges::copy(upper, table.begin() + static_cast<std::ptrdiff_t>(first));
    return;
  }
  for (std::size_t unit = first; unit <= last; ++unit) {
    wchar_t mapped = L'\0';
    const wchar_t original = table.at(unit);
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, &original, 1, &mapped, 1, nullptr,
                      nullptr, 0) == 1) {
      table.at(unit) = mapped;
    }
  }
}

}  // namespace

std::vector<wchar_t> UpperCaseTable() {
  constexpr std::size_t kUnits = 0x10000;
  constexpr std::size_t kFirstSurrogate = 0xD800;
  constexpr std::size_t kLastSurrogate = 0xDFFF;
  std::vector<wchar_t> table(kUnits);
  for (std::size_t unit = 0; unit < kUnits; ++unit) {
    table.at(unit) = static_cast<wchar_t>(unit);
  }
  MapUpperCase(table, 1, kFirstSurrogate - 1);
  MapUpperCase(table, kLastSurrogate + 1, kUnits - 1);
  return table;
}

}  // namespace qi::native
