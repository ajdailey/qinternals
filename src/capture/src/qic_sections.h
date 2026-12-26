#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <stop_token>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/compression.h"
#include "qi/native/replacing_file.h"
#include "qic_format.h"

namespace qi::capture::detail {

// What a section is, for its index entry.
struct SectionId {
  SectionKind kind = SectionKind::kHeader;
  std::uint32_t segment = 0;
  std::uint32_t count = 1;
};

// Writes the sections of a capture file in the order they are added, then index and trailer.
class QicSections {
 public:
  // `file` and `stop` outlive the object.
  QicSections(native::ReplacingFile& file, native::Compressor compressor,
              const std::stop_token& stop);

  // Writes a section of 1 to kSectionBytes, compressed when that makes it smaller; a header never
  // is. ERROR_CANCELLED once the stop is requested, looked at first.
  [[nodiscard]] Result<void> Add(const SectionId& id, std::span<const std::byte> content);
  // The last call.
  [[nodiscard]] Result<void> Finish();

 private:
  native::ReplacingFile* file_;
  native::Compressor compressor_;
  const std::stop_token* stop_;
  std::vector<std::byte> packed_;  // The compressed section.
  std::vector<IndexEntry> entries_;
  std::uint64_t offset_ = 0;
  std::uint64_t content_ = 0;  // Bytes of all sections, uncompressed.
};

}  // namespace qi::capture::detail
