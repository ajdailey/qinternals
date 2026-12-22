#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "qi/common/expected.h"
#include "qi/etw/payload_reader.h"
#include "qi/native/etw_calls.h"

namespace qi::capture::detail {

// The named fields of one payload, through etw::PayloadReader. A field the layout lacks is
// ERROR_NOT_FOUND from the required reads and nullopt from the optional ones; a field the reader
// cannot place fails both.
class PayloadFields {
 public:
  // `what` names the event in errors ("Kernel-File event 12"). The layout and payload outlive this.
  PayloadFields(const native::EtwLayout& layout, std::span<const std::byte> payload,
                std::size_t pointer_size, std::wstring_view what);

  // A little-endian unsigned integer of 1, 2, 4 or 8 bytes.
  [[nodiscard]] Result<std::uint64_t> Unsigned(std::wstring_view name) const;
  [[nodiscard]] Result<std::optional<std::uint64_t>> OptionalUnsigned(std::wstring_view name) const;
  // A string's bytes without its terminator or length prefix, or a binary field's bytes.
  [[nodiscard]] Result<std::span<const std::byte>> Text(std::wstring_view name) const;
  [[nodiscard]] Result<std::optional<std::span<const std::byte>>> OptionalText(
      std::wstring_view name) const;

 private:
  [[nodiscard]] const native::EtwField* Find(std::wstring_view name) const;

  const native::EtwLayout* layout_;
  etw::PayloadReader reader_;
  std::wstring_view what_;
};

}  // namespace qi::capture::detail
