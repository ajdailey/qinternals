#include "image_headers.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/one_line.h"
#include "qi/pe/packed_image.h"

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

std::optional<PackedSign> PackedSignOf(const pe::ImageHeaders& headers) {
  const std::optional<pe::PackedMatch> match = pe::FindPackedSign(headers);
  if (!match) {
    return std::nullopt;
  }
  PackedSign sign;
  switch (match->rule) {
    case pe::PackedRule::kSectionName:
      sign.rule = PackedRule::kSectionName;
      break;
    case pe::PackedRule::kWritableEntryPoint:
      sign.rule = PackedRule::kWritableEntryPoint;
      break;
    case pe::PackedRule::kEmptyExecutableSection:
      sign.rule = PackedRule::kEmptyExecutableSection;
      break;
  }
  std::wstring name;
  for (const char c : headers.sections.at(match->section).name) {
    if (c == '\0') {
      break;
    }
    name.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
  }
  sign.section = OneLine(std::move(name));
  return sign;
}

}  // namespace qi::enrich::detail
