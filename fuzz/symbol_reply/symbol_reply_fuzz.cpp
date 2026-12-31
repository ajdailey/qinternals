// The parser of the symbol helper's replies: any input is refused or gives a reply within the
// limits, whose text holds no hidden character and which reads the same once encoded again.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "qi/common/visible_text.h"
#include "qi/native/symbol_messages.h"

namespace qi::native::fuzz {
namespace {

[[nodiscard]] bool Good(const std::wstring& text, std::size_t most) {
  return text.size() <= most && VisibleText(text) == text;
}

[[nodiscard]] bool Good(const SymbolReply& reply) {
  if (const auto* found = std::get_if<FoundSymbol>(&reply)) {
    return Good(found->name, kMostNameUnits) && Good(found->pdb, kMostPathUnits);
  }
  return Good(std::get<SymbolFailure>(reply).error.operation(), kMostErrorUnits);
}

}  // namespace

int SymbolReplyOneInput(const std::uint8_t* data, std::size_t size) {
  const std::span<const std::byte> input = std::as_bytes(std::span(data, size));
  if (input.size() < kMessageHeaderBytes) {
    return 0;
  }
  const std::optional<MessageHeader> header =
      ParseMessageHeader(input.first<kMessageHeaderBytes>(), MessageKind::kReply);
  if (header && header->body > kMostReplyBody) {
    std::abort();
  }
  const std::optional<SymbolReply> reply = ParseReplyBody(input.subspan(kMessageHeaderBytes));
  if (!reply) {
    return 0;
  }
  const std::vector<std::byte> again = EncodeReply(1, *reply);
  if (!Good(*reply) || again.size() != input.size() ||
      ParseReplyBody(std::span(again).subspan(kMessageHeaderBytes)) != reply) {
    std::abort();
  }
  return 0;
}

}  // namespace qi::native::fuzz

// The unit test compiles this file with QI_FUZZ_REPLAY and calls SymbolReplyOneInput.
#ifndef QI_FUZZ_REPLAY
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  return qi::native::fuzz::SymbolReplyOneInput(data, size);
}
#endif
