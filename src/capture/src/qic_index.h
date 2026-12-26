#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qic_format.h"

namespace qi::capture::detail {

// The bytes of a capture file.
struct QicSource {
  std::uint64_t size = 0;
  // The bytes of a range inside `size`; fewer when the file ends before.
  std::function<Result<std::vector<std::byte>>(native::ByteRange range)> read{};
};

// ERROR_FILE_CORRUPT for the bytes at `offset`; `what` says what is wrong with them.
[[nodiscard]] Error CorruptAt(std::uint64_t offset, std::wstring_view what);
// As CorruptAt, with the section's kind and segment.
[[nodiscard]] Error CorruptSection(const IndexEntry& entry, std::wstring_view what);

// `count` bytes at `offset`, all of them.
[[nodiscard]] Result<std::vector<std::byte>> ReadExactly(const QicSource& source,
                                                         native::ByteRange range);

// The checked index: the sections cover the file from 0 to the index without a gap, in the order
// docs/qic-format.md gives, each with a count its uncompressed size allows, and together they hold
// at most `content_bytes`. Reads the file's first 16 bytes, its trailer and its index.
[[nodiscard]] Result<std::vector<IndexEntry>> ReadIndex(const QicSource& source,
                                                        std::uint64_t content_bytes);

}  // namespace qi::capture::detail
