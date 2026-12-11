// Version resource parser: any input parses or is refused with kErrorInvalidData, without a read
// outside it.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>

#include "qi/pe/pe_image.h"

namespace qi::pe::fuzz {

int VersionOneInput(const std::uint8_t* data, std::size_t size) {
  const Result<VersionInfo> parsed = ParseVersionResource(std::as_bytes(std::span(data, size)));
  if (!parsed && parsed.error().code() != kErrorInvalidData) {
    std::abort();
  }
  return 0;
}

}  // namespace qi::pe::fuzz

// The unit test compiles this file with QI_FUZZ_REPLAY and calls VersionOneInput, since it links
// both pe harnesses.
#ifndef QI_FUZZ_REPLAY
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  return qi::pe::fuzz::VersionOneInput(data, size);
}
#endif
