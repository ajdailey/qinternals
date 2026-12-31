#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/found_symbol.h"

// The messages between a program and its symbol helper (symbol_helper.h). One request, then its
// reply. Each is a header of kMessageHeaderBytes and a body, little-endian, text as UTF-16 units
// without an end mark. Both sides treat the bytes as untrusted: a parser reads any input, and
// accepts only a message whose every length and value is in range and whose bytes are all used.

namespace qi::native {

inline constexpr std::size_t kMessageHeaderBytes = 16;
inline constexpr std::uint16_t kMessageVersion = 1;

// The longest path Windows takes, in UTF-16 units.
inline constexpr std::size_t kMostPathUnits = 32'767;
inline constexpr std::size_t kMostNameUnits = 2'000;  // MAX_SYM_NAME
inline constexpr std::size_t kMostErrorUnits = 4'096;

struct SymbolRequest {
  std::uint32_t id = 0;
  std::uint32_t rva = 0;
  // Handles of the helper's process: the image, open for reading, and the event it sets once the
  // reply is written.
  std::uint64_t image = 0;
  std::uint64_t replied = 0;
  std::wstring image_path{};  // For the image's name and folder; the file is read by handle.
  std::wstring pdb_folder{};

  friend bool operator==(const SymbolRequest&, const SymbolRequest&) = default;
};

// Why a reply names no symbol.
struct SymbolFailure {
  // The two DLLs did not load or a session did not start: the image was not read.
  bool no_session = false;
  Error error;

  friend bool operator==(const SymbolFailure&, const SymbolFailure&) = default;
};

using SymbolReply = std::variant<FoundSymbol, SymbolFailure>;

// The whole message. Fails with ERROR_INVALID_DATA for a request ParseRequest would refuse.
[[nodiscard]] Result<std::vector<std::byte>> EncodeRequest(const SymbolRequest& request);
// The whole message. A name or an error's operation past its limit is cut; a PDB path past its
// limit, or an offset past 32 bits, becomes a failure.
[[nodiscard]] std::vector<std::byte> EncodeReply(std::uint32_t id, const SymbolReply& reply);

enum class MessageKind : std::uint8_t { kRequest = 1, kReply = 2 };

inline constexpr std::size_t kMostRequestBody = 32 + (2 * kMostPathUnits * sizeof(std::uint16_t));
inline constexpr std::size_t kMostReplyBody =
    24 + ((kMostNameUnits + kMostPathUnits) * sizeof(std::uint16_t));

struct MessageHeader {
  std::uint32_t id = 0;
  std::size_t body = 0;  // Bytes that follow the header.
};

// nullopt for another mark, version or kind, or a body past the kind's limit.
[[nodiscard]] std::optional<MessageHeader> ParseMessageHeader(
    std::span<const std::byte, kMessageHeaderBytes> bytes, MessageKind kind);

// The request in `body`; nullopt unless it is whole and in range: an image and an event handle, an
// image path, and no NUL in either path.
[[nodiscard]] std::optional<SymbolRequest> ParseRequestBody(std::uint32_t id,
                                                            std::span<const std::byte> body);
// The reply in `body`; nullopt unless it is whole and in range. The text is as the helper sent it,
// but for its hidden characters, which are marks (VisibleText).
[[nodiscard]] std::optional<SymbolReply> ParseReplyBody(std::span<const std::byte> body);

}  // namespace qi::native
