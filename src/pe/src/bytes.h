#pragma once

#include <cstddef>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>

#include "qi/common/error.h"
#include "qi/pe/pe_image.h"

namespace qi::pe::detail {

// kErrorBadExeFormat, with what is malformed and where.
[[nodiscard]] inline Error BadImage(std::wstring what) {
  return Error::Win32(kErrorBadExeFormat, std::move(what));
}

// A T copied from `bytes` at `offset`; nullopt when it does not fit. Needs no alignment.
template <typename T>
  requires std::is_trivially_copyable_v<T>
[[nodiscard]] std::optional<T> ReadAt(std::span<const std::byte> bytes,
                                      std::size_t offset) noexcept {
  if (offset > bytes.size() || bytes.size() - offset < sizeof(T)) {
    return std::nullopt;
  }
  T value{};
  std::memcpy(&value, bytes.subspan(offset).data(), sizeof(T));
  return value;
}

// `size` bytes at `offset`, or nullopt when they do not fit.
[[nodiscard]] inline std::optional<std::span<const std::byte>> Slice(
    std::span<const std::byte> bytes, std::size_t offset, std::size_t size) noexcept {
  if (offset > bytes.size() || bytes.size() - offset < size) {
    return std::nullopt;
  }
  return bytes.subspan(offset, size);
}

}  // namespace qi::pe::detail
