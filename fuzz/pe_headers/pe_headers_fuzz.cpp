// PE file parser, base relocations and function overrides included: any input parses or is
// refused, with the parser's documented error code, without a read outside it; a version resource
// found in an image lies inside the input, a packed sign names a section of the image, and the
// CodeView reader asks for ranges inside the input.

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "qi/pe/debug_info.h"
#include "qi/pe/packed_image.h"
#include "qi/pe/pe_image.h"

namespace qi::pe::fuzz {

int HeadersOneInput(const std::uint8_t* data, std::size_t size) {
  const std::span<const std::byte> image = std::as_bytes(std::span(data, size));
  const Result<ImageHeaders> headers = ParseHeaders(image);
  if (!headers) {
    return 0;
  }
  if (headers->sections.size() > kMaxSections) {
    std::abort();
  }
  if (const std::optional<PackedMatch> packed = FindPackedSign(*headers);
      packed && packed->section >= headers->sections.size()) {
    std::abort();
  }
  // Each parser fails only with its documented code.
  if (const Result<std::vector<std::string>> names = ExportNames(image, *headers);
      !names && names.error().code() != kErrorBadExeFormat) {
    std::abort();
  }
  // The export block alone: inside the input or refused, and read as a block.
  if (const std::optional<FileRange> range = ExportFileRange(*headers);
      range && range->offset <= image.size()) {
    const std::span<const std::byte> rest = image.subspan(static_cast<std::size_t>(range->offset));
    const std::span<const std::byte> block =
        rest.first(static_cast<std::size_t>(std::min<std::uint64_t>(rest.size(), range->size)));
    if (const Result<std::vector<std::string>> names = ExportNamesInBlock(block, *headers);
        !names && names.error().code() != kErrorBadExeFormat) {
      std::abort();
    }
  }
  const ReadRange read = [image](FileRange range) -> Result<std::vector<std::byte>> {
    if (range.offset > image.size() || image.size() - range.offset < range.size) {
      std::abort();
    }
    const std::span<const std::byte> part =
        image.subspan(static_cast<std::size_t>(range.offset), static_cast<std::size_t>(range.size));
    return std::vector<std::byte>(part.begin(), part.end());
  };
  if (const Result<PdbReference> pdb = ReadPdbReference(*headers, image.size(), read);
      !pdb && pdb.error().code() != kErrorBadExeFormat && pdb.error().code() != kErrorNotFound) {
    std::abort();
  }
  // The base relocations: parsed or refused with the parser's code.
  if (const std::optional<FileRange> range = FileRangeOf(*headers, headers->base_relocations);
      range && range->offset <= image.size()) {
    const std::span<const std::byte> rest = image.subspan(static_cast<std::size_t>(range->offset));
    const std::span<const std::byte> block =
        rest.first(static_cast<std::size_t>(std::min<std::uint64_t>(rest.size(), range->size)));
    if (const Result<std::vector<Relocation>> relocations = ParseRelocations(block);
        !relocations && relocations.error().code() != kErrorBadExeFormat) {
      std::abort();
    }
  }
  // The function overrides of the dynamic value relocation table the load configuration names.
  if (const std::optional<FileRange> range = FileRangeOf(*headers, headers->load_config);
      range && range->offset <= image.size()) {
    const std::span<const std::byte> rest = image.subspan(static_cast<std::size_t>(range->offset));
    const std::span<const std::byte> config =
        rest.first(static_cast<std::size_t>(std::min<std::uint64_t>(rest.size(), range->size)));
    if (const std::optional<std::uint64_t> table = DynamicRelocationsOffset(*headers, config);
        table && *table <= image.size()) {
      if (const Result<std::vector<Relocation>> overrides = FunctionOverrideRelocations(
              image.subspan(static_cast<std::size_t>(*table)), headers->pe32_plus);
          !overrides && overrides.error().code() != kErrorBadExeFormat) {
        std::abort();
      }
    }
  }
  const Result<std::span<const std::byte>> version = FindVersionResource(image, *headers);
  if (!version) {
    if (version.error().code() != kErrorBadExeFormat &&
        version.error().code() != kErrorResourceTypeNotFound) {
      std::abort();
    }
    return 0;
  }
  const auto start = std::bit_cast<std::uintptr_t>(image.data());
  const auto found = std::bit_cast<std::uintptr_t>(version->data());
  if (found < start || found - start > image.size() ||
      image.size() - (found - start) < version->size()) {
    std::abort();
  }
  if (const Result<VersionInfo> parsed = ParseVersionResource(*version);
      !parsed && parsed.error().code() != kErrorInvalidData) {
    std::abort();
  }
  return 0;
}

}  // namespace qi::pe::fuzz

// The unit test compiles this file with QI_FUZZ_REPLAY and calls HeadersOneInput, since it links
// the pe harnesses.
#ifndef QI_FUZZ_REPLAY
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  return qi::pe::fuzz::HeadersOneInput(data, size);
}
#endif
