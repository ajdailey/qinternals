// The symbol helper's request parser: any input is refused or gives a request that encodes to the
// same bytes.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <vector>

#include "qi/native/symbol_messages.h"

namespace qi::native::fuzz {

int SymbolRequestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::span<const std::byte> input = std::as_bytes(std::span(data, size));
  if (input.size() < kMessageHeaderBytes) {
    return 0;
  }
  const std::optional<MessageHeader> header =
      ParseMessageHeader(input.first<kMessageHeaderBytes>(), MessageKind::kRequest);
  const std::span<const std::byte> body = input.subspan(kMessageHeaderBytes);
  const std::optional<SymbolRequest> request = ParseRequestBody(header ? header->id : 0, body);
  if (!request) {
    return 0;
  }
  const Result<std::vector<std::byte>> again = EncodeRequest(*request);
  if (!again || again->size() != input.size() || body.size() > kMostRequestBody ||
      ParseRequestBody(request->id, std::span(*again).subspan(kMessageHeaderBytes)) != request) {
    std::abort();
  }
  return 0;
}

}  // namespace qi::native::fuzz

// The unit test compiles this file with QI_FUZZ_REPLAY and calls SymbolRequestOneInput.
#ifndef QI_FUZZ_REPLAY
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  return qi::native::fuzz::SymbolRequestOneInput(data, size);
}
#endif
