#include "qi/etw/payload_reader.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

#include "qi/common/expected.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

namespace in = native::etw_in_type;

constexpr std::uint32_t kErrorInvalidData = 13;   // ERROR_INVALID_DATA
constexpr std::uint32_t kErrorNotSupported = 50;  // ERROR_NOT_SUPPORTED
constexpr std::uint32_t kErrorNotFound = 1168;    // ERROR_NOT_FOUND
constexpr std::size_t kSidFixedBytes = 8;         // Revision, count, identifier authority.
constexpr std::size_t kSidSubAuthorityBytes = 4;
constexpr std::size_t kSidCountOffset = 1;
constexpr unsigned kByteBits = 8;
constexpr std::size_t kSixteenBytes = 16;  // A GUID; a SYSTEMTIME.

[[nodiscard]] Error Failure(std::uint32_t code, const native::EtwField& field,
                            std::wstring_view what) {
  return Error::Win32(code, std::format(L"event payload: field {}: {}", field.name, what));
}

// The little-endian value of `bytes` (at most 8).
[[nodiscard]] std::uint64_t LittleEndian(std::span<const std::byte> bytes) noexcept {
  std::uint64_t value = 0;
  for (const std::byte byte : std::views::reverse(bytes)) {
    value = (value << kByteBits) | static_cast<std::uint64_t>(byte);
  }
  return value;
}

// The size of an in-type whose size the type alone sets; 0 for any other.
[[nodiscard]] std::size_t FixedSize(const native::EtwField& field,
                                    std::size_t pointer_size) noexcept {
  switch (field.in_type) {
    case in::kInt8:
    case in::kUInt8:
    case in::kAnsiChar:
      return 1;
    case in::kInt16:
    case in::kUInt16:
    case in::kUnicodeChar:
      return sizeof(std::uint16_t);
    case in::kInt32:
    case in::kUInt32:
    case in::kFloat:
    case in::kBoolean:
    case in::kHexInt32:
      return sizeof(std::uint32_t);
    case in::kInt64:
    case in::kUInt64:
    case in::kDouble:
    case in::kFileTime:
    case in::kHexInt64:
      return sizeof(std::uint64_t);
    case in::kGuid:
    case in::kSystemTime:
      return kSixteenBytes;
    case in::kPointer:
    case in::kSizeT:
      return pointer_size;
    default:
      return 0;
  }
}

[[nodiscard]] bool IsInteger(std::uint16_t type) noexcept {
  return (type >= in::kInt8 && type <= in::kUInt64) || type == in::kHexInt32 ||
         type == in::kHexInt64;
}

}  // namespace

PayloadReader::PayloadReader(const native::EtwLayout& layout, std::span<const std::byte> payload,
                             std::size_t pointer_size)
    : layout_(&layout), payload_(payload), pointer_size_(pointer_size) {
  if (layout.fields.size() > kInlineFields) {
    overflow_.reserve(layout.fields.size() - kInlineFields);
  }
  for (std::size_t i = 0; i < layout.fields.size(); ++i) {
    Result<FieldExtent> extent = i > 0 && !At(i - 1) ? At(i - 1) : Locate(i);
    if (i < kInlineFields) {
      inline_.at(i) = std::move(extent);
    } else {
      overflow_.push_back(std::move(extent));
    }
    located_ = i + 1;
  }
}

const Result<FieldExtent>& PayloadReader::At(std::size_t index) const {
  return index < kInlineFields ? inline_.at(index) : overflow_.at(index - kInlineFields);
}

Result<FieldExtent> PayloadReader::Extent(std::wstring_view name) const {
  const auto& fields = layout_->fields;
  const auto found = std::ranges::find(fields, name, &native::EtwField::name);
  if (found == fields.end()) {
    return std::unexpected(
        Error::Win32(kErrorNotFound, std::format(L"event payload: no field {}", name)));
  }
  return At(static_cast<std::size_t>(found - fields.begin()));
}

Result<std::span<const std::byte>> PayloadReader::Bytes(std::wstring_view name) const {
  const Result<FieldExtent> extent = Extent(name);
  if (!extent) {
    return std::unexpected(extent.error());
  }
  return payload_.subspan(extent->offset, extent->size);
}

Result<std::uint32_t> PayloadReader::UInt32(std::wstring_view name) const {
  const Result<std::span<const std::byte>> bytes = Bytes(name);
  if (!bytes) {
    return std::unexpected(bytes.error());
  }
  if (bytes->size() != sizeof(std::uint32_t)) {
    return std::unexpected(Error::Win32(
        kErrorInvalidData,
        std::format(L"event payload: field {}: {} bytes, not 4", name, bytes->size())));
  }
  return static_cast<std::uint32_t>(LittleEndian(*bytes));
}

Result<FieldExtent> PayloadReader::Locate(std::size_t index) const {
  const native::EtwField& field = layout_->fields.at(index);
  const std::size_t offset = index == 0 ? 0 : At(index - 1)->offset + At(index - 1)->size;
  if (field.is_struct) {
    return std::unexpected(Failure(kErrorNotSupported, field, L"a struct"));
  }
  std::uint64_t count = field.count == 0 ? 1 : field.count;
  if (field.count_from) {
    if (*field.count_from >= index) {
      return std::unexpected(Failure(kErrorInvalidData, field, L"count from a later field"));
    }
    const Result<std::uint64_t> counted = IntegerAt(*field.count_from);
    if (!counted) {
      return std::unexpected(counted.error());
    }
    count = *counted;
  }
  std::size_t size = 0;
  for (std::uint64_t element = 0; element < count; ++element) {
    const Result<std::size_t> element_size = ElementSize(field, offset + size);
    if (!element_size) {
      return std::unexpected(element_size.error());
    }
    if (*element_size > payload_.size() - std::min(payload_.size(), offset + size)) {
      return std::unexpected(Failure(kErrorInvalidData, field, L"past the payload"));
    }
    if (*element_size == 0) {
      break;  // Every element is empty: the count adds nothing.
    }
    size += *element_size;
  }
  if (offset + size > payload_.size()) {
    return std::unexpected(Failure(kErrorInvalidData, field, L"past the payload"));
  }
  return FieldExtent{.offset = offset, .size = size};
}

Result<std::uint64_t> PayloadReader::IntegerAt(std::size_t index) const {
  const native::EtwField& field = layout_->fields.at(index);
  const Result<FieldExtent>& extent = At(index);
  if (!extent) {
    return std::unexpected(extent.error());
  }
  if (!IsInteger(field.in_type) || extent->size == 0 || extent->size > sizeof(std::uint64_t)) {
    return std::unexpected(Failure(kErrorInvalidData, field, L"not an integer"));
  }
  return LittleEndian(payload_.subspan(extent->offset, extent->size));
}

Result<std::size_t> PayloadReader::ElementSize(const native::EtwField& field,
                                               std::size_t offset) const {
  const std::size_t left = offset <= payload_.size() ? payload_.size() - offset : 0;
  const std::span<const std::byte> rest = payload_.subspan(payload_.size() - left);
  // The length a field names, or its fixed length; nullopt when it has neither.
  std::optional<std::uint64_t> length;
  if (field.length_from) {
    if (*field.length_from >= located_) {
      return std::unexpected(Failure(kErrorInvalidData, field, L"length from a later field"));
    }
    const Result<std::uint64_t> named = IntegerAt(*field.length_from);
    if (!named) {
      return std::unexpected(named.error());
    }
    length = *named;
  } else if (field.length != 0) {
    length = field.length;
  }
  const auto bounded = [&](std::uint64_t bytes) -> Result<std::size_t> {
    if (bytes > left) {
      return std::unexpected(Failure(kErrorInvalidData, field, L"past the payload"));
    }
    return static_cast<std::size_t>(bytes);
  };
  // A 16-bit or 32-bit byte count, then that many bytes.
  const auto counted = [&](std::size_t prefix) -> Result<std::size_t> {
    if (left < prefix) {
      return std::unexpected(Failure(kErrorInvalidData, field, L"past the payload"));
    }
    return bounded(prefix + LittleEndian(rest.first(prefix)));
  };
  // A NUL-terminated string of `unit`-byte characters, the terminator included.
  const auto terminated = [&](std::size_t unit) -> Result<std::size_t> {
    for (std::size_t at = 0; at + unit <= left; at += unit) {
      if (LittleEndian(rest.subspan(at, unit)) == 0) {
        return at + unit;
      }
    }
    return std::unexpected(Failure(kErrorInvalidData, field, L"no terminator"));
  };
  const auto sid = [&](std::size_t at) -> Result<std::size_t> {
    if (left < at + kSidFixedBytes) {
      return std::unexpected(Failure(kErrorInvalidData, field, L"past the payload"));
    }
    const auto sub_authorities =
        static_cast<std::size_t>(LittleEndian(rest.subspan(at + kSidCountOffset, 1)));
    return bounded(at + kSidFixedBytes + (sub_authorities * kSidSubAuthorityBytes));
  };
  switch (field.in_type) {
    case in::kBinary:
      if (!length) {
        return std::unexpected(Failure(kErrorNotSupported, field, L"binary without a length"));
      }
      return bounded(*length);
    case in::kUnicodeString:
      if (length && *length > left / sizeof(char16_t)) {
        return std::unexpected(Failure(kErrorInvalidData, field, L"past the payload"));
      }
      return length ? bounded(*length * sizeof(char16_t)) : terminated(sizeof(char16_t));
    case in::kAnsiString:
      return length ? bounded(*length) : terminated(1);
    case in::kManifestCountedString:
    case in::kManifestCountedAnsiString:
    case in::kManifestCountedBinary:
    case in::kCountedString:
    case in::kCountedAnsiString:
      return counted(sizeof(std::uint16_t));
    case in::kHexDump:
      return counted(sizeof(std::uint32_t));
    case in::kSid:
      return sid(0);
    case in::kWbemSid:
      return sid(2 * pointer_size_);
    default:
      break;
  }
  const std::size_t fixed = FixedSize(field, pointer_size_);
  if (fixed == 0) {
    return std::unexpected(
        Failure(kErrorNotSupported, field,
                std::format(L"in-type {}", static_cast<unsigned>(field.in_type))));
  }
  return bounded(fixed);
}

}  // namespace qi::etw
