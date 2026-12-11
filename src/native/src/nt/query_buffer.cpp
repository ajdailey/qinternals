#include "nt/query_buffer.h"

#include <bit>
#include <cstdint>

namespace qi::native::nt {

std::optional<std::wstring> ReadText(std::span<const std::byte> bytes, std::size_t offset,
                                     std::size_t length_bytes) {
  if (length_bytes % sizeof(wchar_t) != 0 || offset > bytes.size() ||
      bytes.size() - offset < length_bytes) {
    return std::nullopt;
  }
  std::wstring text(length_bytes / sizeof(wchar_t), L'\0');
  std::memcpy(text.data(), bytes.subspan(offset).data(), length_bytes);
  return text;
}

std::optional<std::wstring> StringInBuffer(std::span<const std::byte> bytes,
                                           const UNICODE_STRING& text) {
  if (text.Length == 0) {
    return std::wstring{};
  }
  const auto start = std::bit_cast<std::uintptr_t>(bytes.data());
  const auto address = std::bit_cast<std::uintptr_t>(text.Buffer);
  if (address < start) {
    return std::nullopt;
  }
  return ReadText(bytes, address - start, text.Length);
}

}  // namespace qi::native::nt
