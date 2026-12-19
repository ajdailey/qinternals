#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {

// Where one top-level field lies in a payload.
struct FieldExtent {
  std::size_t offset = 0;
  std::size_t size = 0;

  friend bool operator==(const FieldExtent&, const FieldExtent&) = default;
};

// The top-level fields of one event payload, located by walking `layout` in order: each field's
// size comes from its in-type, its fixed length or count, or the earlier field its length or count
// names. A pointer and a SIZE_T take `pointer_size` bytes. Every read is bounds-checked. A field
// fails, and so does every field after it:
//
// - ERROR_INVALID_DATA: it ends past the payload, a string has no terminator inside it, or its
//   length or count names a field that is not an earlier integer;
// - ERROR_NOT_SUPPORTED: it is a struct, or an in-type the reader does not size.
//
// The reader keeps views of `layout` and `payload`, which must outlive it.
class PayloadReader {
 public:
  PayloadReader(const native::EtwLayout& layout, std::span<const std::byte> payload,
                std::size_t pointer_size);

  // The extent of field `name`; ERROR_NOT_FOUND when the layout has none.
  [[nodiscard]] Result<FieldExtent> Extent(std::wstring_view name) const;
  // Its bytes.
  [[nodiscard]] Result<std::span<const std::byte>> Bytes(std::wstring_view name) const;
  // A little-endian integer of exactly that size; ERROR_INVALID_DATA for another size.
  [[nodiscard]] Result<std::uint32_t> UInt32(std::wstring_view name) const;

 private:
  // Field `index`, which starts where the one before it ends.
  [[nodiscard]] Result<FieldExtent> Locate(std::size_t index) const;
  [[nodiscard]] Result<std::uint64_t> IntegerAt(std::size_t index) const;
  [[nodiscard]] Result<std::size_t> ElementSize(const native::EtwField& field,
                                                std::size_t offset) const;

  const native::EtwLayout* layout_;
  std::span<const std::byte> payload_;
  std::size_t pointer_size_;
  std::vector<Result<FieldExtent>> extents_;  // One per field of the layout.
};

}  // namespace qi::etw
