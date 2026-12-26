#include "payload_fields.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/payload_reader.h"
#include "qi/native/etw_calls.h"

namespace qi::capture::detail {
namespace {

constexpr std::uint32_t kErrorInvalidData = 13;  // ERROR_INVALID_DATA
constexpr std::uint32_t kErrorNotFound = 1168;   // ERROR_NOT_FOUND
constexpr std::size_t kMaxIntegerBytes = 8;
constexpr std::size_t kCountPrefixBytes = 2;
constexpr unsigned kByteBits = 8;

[[nodiscard]] bool NotFound(const Error& error) {
  return error.kind() == ErrorKind::kWin32 && error.code() == kErrorNotFound;
}

[[nodiscard]] bool AllZero(std::span<const std::byte> bytes) {
  return std::ranges::all_of(bytes, [](std::byte b) { return b == std::byte{0}; });
}

}  // namespace

std::wstring EventName::Text() const {
  return std::format(L"{} {} {} version {}", source, number_kind, number, version);
}

PayloadFields::PayloadFields(const native::EtwLayout& layout, std::span<const std::byte> payload,
                             std::size_t pointer_size, EventName what)
    : layout_(&layout), reader_(layout, payload, pointer_size), what_(what) {}

const native::EtwField* PayloadFields::Find(std::wstring_view name) const {
  const auto found = std::ranges::find(layout_->fields, name, &native::EtwField::name);
  return found != layout_->fields.end() ? &*found : nullptr;
}

Result<std::uint64_t> PayloadFields::Unsigned(std::wstring_view name) const {
  const Result<std::span<const std::byte>> bytes = reader_.Bytes(name);
  if (!bytes) {
    return std::unexpected(
        Error::Win32(bytes.error().code(),
                     std::format(L"{}: {}: {}", what_.Text(), name, bytes.error().operation())));
  }
  const std::size_t size = bytes->size();
  if (size != 1 && size != 2 && size != 4 && size != kMaxIntegerBytes) {
    return std::unexpected(
        Error::Win32(kErrorInvalidData,
                     std::format(L"{}: {} is {} bytes, not an integer", what_.Text(), name, size)));
  }
  std::uint64_t value = 0;
  for (const std::byte byte : *bytes | std::views::reverse) {
    value = (value << kByteBits) | static_cast<std::uint64_t>(byte);
  }
  return value;
}

Result<std::optional<std::uint64_t>> PayloadFields::OptionalUnsigned(std::wstring_view name) const {
  if (Find(name) == nullptr) {
    return std::nullopt;
  }
  const Result<std::uint64_t> value = Unsigned(name);
  if (!value) {
    return std::unexpected(value.error());
  }
  return *value;
}

Result<std::span<const std::byte>> PayloadFields::Text(std::wstring_view name) const {
  const native::EtwField* field = Find(name);
  const Result<std::span<const std::byte>> bytes = reader_.Bytes(name);
  if (field == nullptr || !bytes) {
    const std::uint32_t code = bytes ? kErrorNotFound : bytes.error().code();
    return std::unexpected(Error::Win32(code, std::format(L"{}: no field {}", what_.Text(), name)));
  }
  std::span<const std::byte> text = *bytes;
  namespace in = native::etw_in_type;
  switch (field->in_type) {
    case in::kUnicodeString:
      if (text.size() >= 2 && AllZero(text.last(2))) {
        text = text.first(text.size() - 2);
      }
      break;
    case in::kAnsiString:
      if (!text.empty() && AllZero(text.last(1))) {
        text = text.first(text.size() - 1);
      }
      break;
    case in::kCountedString:
    case in::kCountedAnsiString:
    case in::kManifestCountedString:
    case in::kManifestCountedAnsiString:
    case in::kManifestCountedBinary:
      text = text.subspan(std::min(text.size(), kCountPrefixBytes));
      break;
    default:
      break;
  }
  return text;
}

Result<std::optional<std::span<const std::byte>>> PayloadFields::OptionalText(
    std::wstring_view name) const {
  if (Find(name) == nullptr) {
    return std::nullopt;
  }
  const Result<std::span<const std::byte>> text = Text(name);
  if (!text) {
    return NotFound(text.error()) ? Result<std::optional<std::span<const std::byte>>>(std::nullopt)
                                  : std::unexpected(text.error());
  }
  return *text;
}

}  // namespace qi::capture::detail
