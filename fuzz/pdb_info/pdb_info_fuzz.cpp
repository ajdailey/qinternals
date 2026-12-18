// PDB identity reader: any input is read or refused with kErrorInvalidData, and every range it asks
// for lies inside the input.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <vector>

#include "qi/pe/debug_info.h"
#include "qi/pe/pe_image.h"

namespace qi::pe::fuzz {

int PdbOneInput(const std::uint8_t* data, std::size_t size) {
  const std::span<const std::byte> file = std::as_bytes(std::span(data, size));
  const ReadRange read = [file](FileRange range) -> Result<std::vector<std::byte>> {
    if (range.offset > file.size() || file.size() - range.offset < range.size) {
      std::abort();
    }
    const auto part =
        file.subspan(static_cast<std::size_t>(range.offset), static_cast<std::size_t>(range.size));
    return std::vector<std::byte>(part.begin(), part.end());
  };
  const Result<PdbIdentity> identity = ReadPdbIdentity(file.size(), read);
  if (!identity && identity.error().code() != kErrorInvalidData) {
    std::abort();
  }
  return 0;
}

}  // namespace qi::pe::fuzz

// The unit test compiles this file with QI_FUZZ_REPLAY and calls PdbOneInput.
#ifndef QI_FUZZ_REPLAY
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  return qi::pe::fuzz::PdbOneInput(data, size);
}
#endif
