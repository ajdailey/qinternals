// Synthetic ETW events for the decoder tests: a layout and its payload built together, field by
// field, in the shape TDH and the providers give them.

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/capture/decoders.h"
#include "qi/capture/raw_record.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/schema_cache.h"
#include "qi/native/etw_calls.h"

namespace qi::capture::test {

inline constexpr std::uint32_t kErrorNotFound = 1168;
inline constexpr std::uint32_t kMockPid = 4242;
inline constexpr std::uint32_t kMockTid = 77;
inline constexpr std::int64_t kMockTime = 123456789;
inline constexpr unsigned kByteBits = 8;
inline constexpr std::uint64_t kLowByte = 0xFF;

class EventBuilder {
 public:
  explicit EventBuilder(std::size_t pointer_size = sizeof(std::uint64_t))
      : pointer_size_(pointer_size) {}

  EventBuilder& U8(std::wstring_view name, std::uint8_t value) {
    return Integer<native::etw_in_type::kUInt8, sizeof(value)>(name, value);
  }
  EventBuilder& U16(std::wstring_view name, std::uint16_t value) {
    return Integer<native::etw_in_type::kUInt16, sizeof(value)>(name, value);
  }
  EventBuilder& U32(std::wstring_view name, std::uint32_t value) {
    return Integer<native::etw_in_type::kUInt32, sizeof(value)>(name, value);
  }
  EventBuilder& U64(std::wstring_view name, std::uint64_t value) {
    return Integer<native::etw_in_type::kUInt64, sizeof(value)>(name, value);
  }
  EventBuilder& Pointer(std::wstring_view name, std::uint64_t value) {
    return pointer_size_ == sizeof(std::uint64_t)
               ? Integer<native::etw_in_type::kPointer, sizeof(std::uint64_t)>(name, value)
               : Integer<native::etw_in_type::kPointer, sizeof(std::uint32_t)>(name, value);
  }
  // A NUL-terminated UTF-16 string.
  EventBuilder& Utf16(std::wstring_view name, std::u16string_view text) {
    Field(name, native::etw_in_type::kUnicodeString);
    for (const char16_t c : text) {
      Little<sizeof(c)>(c);
    }
    Little<sizeof(char16_t)>(0);
    return *this;
  }
  // A NUL-terminated ANSI string.
  EventBuilder& Ansi(std::wstring_view name, std::string_view text) {
    Field(name, native::etw_in_type::kAnsiString);
    for (const char c : text) {
      payload_.push_back(static_cast<std::byte>(c));
    }
    payload_.push_back(std::byte{0});
    return *this;
  }
  // Fixed-length binary bytes.
  EventBuilder& Binary(std::wstring_view name, std::span<const std::uint8_t> bytes) {
    native::EtwField& field = Field(name, native::etw_in_type::kBinary);
    field.length = static_cast<std::uint16_t>(bytes.size());
    for (const std::uint8_t b : bytes) {
      payload_.push_back(static_cast<std::byte>(b));
    }
    return *this;
  }
  // Payload bytes no field describes.
  EventBuilder& Raw(std::span<const std::byte> bytes) {
    payload_.insert(payload_.end(), bytes.begin(), bytes.end());
    return *this;
  }
  // Drops the last `bytes` of the payload: a cut event.
  EventBuilder& Cut(std::size_t bytes) {
    payload_.resize(payload_.size() > bytes ? payload_.size() - bytes : 0);
    return *this;
  }

  [[nodiscard]] const native::EtwLayout& layout() const noexcept { return layout_; }
  [[nodiscard]] std::span<const std::byte> payload() const noexcept { return payload_; }

  // A manifest event as the callback sees it, its payload viewing this builder's bytes.
  [[nodiscard]] native::EtwEvent Event(const native::Guid& provider, std::uint16_t id) const {
    native::EtwEvent event = Base(provider);
    event.id = id;
    return event;
  }
  // A classic event: id 0, told apart by `opcode`.
  [[nodiscard]] native::EtwEvent Classic(const native::Guid& provider, std::uint8_t opcode) const {
    native::EtwEvent event = Base(provider);
    event.opcode = opcode;
    return event;
  }

 private:
  [[nodiscard]] native::EtwEvent Base(const native::Guid& provider) const {
    native::EtwEvent event;
    event.provider = provider;
    event.pid = kMockPid;
    event.tid = kMockTid;
    event.timestamp = kMockTime;
    event.pointer_size = pointer_size_;
    event.payload = payload_;
    return event;
  }

  native::EtwField& Field(std::wstring_view name, std::uint16_t in_type) {
    native::EtwField field;
    field.name = std::wstring(name);
    field.in_type = in_type;
    layout_.fields.push_back(std::move(field));
    return layout_.fields.back();
  }
  template <std::uint16_t InType, std::size_t Bytes>
  EventBuilder& Integer(std::wstring_view name, std::uint64_t value) {
    Field(name, InType);
    Little<Bytes>(value);
    return *this;
  }
  template <std::size_t Bytes>
  void Little(std::uint64_t value) {
    for (std::size_t i = 0; i < Bytes; ++i) {
      payload_.push_back(static_cast<std::byte>((value >> (i * kByteBits)) & kLowByte));
    }
  }

  std::size_t pointer_size_;
  native::EtwLayout layout_;
  std::vector<std::byte> payload_;
};

// A lookup that answers every event with `layout`, or with ERROR_NOT_FOUND when it has none (an
// event version TDH does not know).
[[nodiscard]] inline etw::LayoutLookup LookupOf(const std::optional<native::EtwLayout>& layout) {
  return [kept = std::make_shared<const std::optional<native::EtwLayout>>(layout)](
             const native::EtwEvent&) -> Result<native::EtwLayout> {
    if (!*kept) {
      return std::unexpected(Error::Win32(kErrorNotFound, L"TdhGetEventInformation"));
    }
    return **kept;
  };
}

[[nodiscard]] inline etw::SchemaCache SchemasOf(const std::optional<native::EtwLayout>& layout) {
  return etw::SchemaCache(LookupOf(layout));
}

// The event decoded by the decoder that reads its provider.
[[nodiscard]] inline Result<std::optional<Draft>> DecodeWith(
    const std::vector<std::unique_ptr<Decoder>>& decoders, const native::EtwEvent& event,
    etw::SchemaCache& schemas) {
  for (const std::unique_ptr<Decoder>& decoder : decoders) {
    if (decoder->Reads(event.provider)) {
      return decoder->Decode(event, schemas);
    }
  }
  return std::nullopt;
}

// A part's bytes as UTF-16 text.
[[nodiscard]] inline std::wstring Utf16Of(std::span<const std::byte> bytes) {
  std::wstring text;
  for (std::size_t i = 0; i + 1 < bytes.size(); i += 2) {
    const std::span<const std::byte> unit = bytes.subspan(i, 2);
    text.push_back(static_cast<wchar_t>(static_cast<unsigned>(unit.front()) |
                                        (static_cast<unsigned>(unit.back()) << kByteBits)));
  }
  return text;
}

[[nodiscard]] inline std::wstring PartText(const Draft& draft, Part part) {
  return Utf16Of(draft.parts.at(PartIndex(part)));
}

}  // namespace qi::capture::test
