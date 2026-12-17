#include "image_headers.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <utility>
#include <vector>

namespace qi::enrich::detail {

Result<std::optional<pe::ImageHeaders>> ReadImageHeaders(std::uint64_t size,
                                                         const pe::ReadRange& read) {
  constexpr std::uint64_t kHeaderBytes = std::uint64_t{64} << 10U;
  const Result<std::vector<std::byte>> head =
      read({.offset = 0, .size = std::min(size, kHeaderBytes)});
  if (!head) {
    return std::unexpected(head.error());
  }
  Result<pe::ImageHeaders> headers = pe::ParseHeaders(*head);
  return headers ? std::optional(*std::move(headers)) : std::nullopt;
}

}  // namespace qi::enrich::detail
