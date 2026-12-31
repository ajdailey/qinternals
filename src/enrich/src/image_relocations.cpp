#include "image_relocations.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/pe/pe_image.h"

namespace qi::enrich::detail {
namespace {

constexpr std::uint64_t kMostRelocationBytes = std::uint64_t{16} << 20U;

[[nodiscard]] Result<std::vector<pe::Relocation>> ReadBaseRelocations(
    const pe::ImageHeaders& headers, std::uint64_t file_size, const pe::ReadRange& read) {
  const std::optional<pe::FileRange> range = pe::FileRangeOf(headers, headers.base_relocations);
  if (!range) {
    return std::vector<pe::Relocation>{};
  }
  if (range->size > kMostRelocationBytes || range->offset + range->size > file_size) {
    return std::unexpected(BadImage(L"base relocations: past the end of the file"));
  }
  const Result<std::vector<std::byte>> block = read(*range);
  if (!block) {
    return std::unexpected(block.error());
  }
  return pe::ParseRelocations(*block);
}

[[nodiscard]] Result<std::vector<pe::Relocation>> ReadFunctionOverrides(
    const pe::ImageHeaders& headers, std::uint64_t file_size, const pe::ReadRange& read) {
  constexpr std::uint64_t kMostLoadConfigBytes = 0x1000;
  constexpr std::uint64_t kTableHeader = 8;
  const std::optional<pe::FileRange> range = pe::FileRangeOf(headers, headers.load_config);
  if (!range || range->offset >= file_size) {
    return std::vector<pe::Relocation>{};
  }
  const Result<std::vector<std::byte>> config =
      read({.offset = range->offset,
            .size = std::min({range->size, kMostLoadConfigBytes, file_size - range->offset})});
  if (!config) {
    return std::unexpected(config.error());
  }
  const std::optional<std::uint64_t> table = pe::DynamicRelocationsOffset(headers, *config);
  if (!table) {
    return std::vector<pe::Relocation>{};
  }
  if (*table + kTableHeader > file_size) {
    return std::unexpected(BadImage(L"dynamic value relocation table: past the end of the file"));
  }
  const Result<std::vector<std::byte>> header = read({.offset = *table, .size = kTableHeader});
  if (!header) {
    return std::unexpected(header.error());
  }
  std::uint32_t size = 0;
  if (header->size() == kTableHeader) {
    std::memcpy(&size, std::span(*header).subspan(sizeof(std::uint32_t)).data(), sizeof(size));
  }
  if (size > kMostRelocationBytes || *table + kTableHeader + size > file_size) {
    return std::unexpected(BadImage(L"dynamic value relocation table: past the end of the file"));
  }
  const Result<std::vector<std::byte>> bytes =
      read({.offset = *table, .size = kTableHeader + size});
  if (!bytes) {
    return std::unexpected(bytes.error());
  }
  return pe::FunctionOverrideRelocations(*bytes, headers.pe32_plus);
}

// Without the repeats a comparison's work is bounded by the bytes it compares, whatever a table
// says.
[[nodiscard]] std::vector<RelocatedValue> ByRva(std::vector<pe::Relocation> relocations) {
  std::ranges::sort(relocations, {}, [](const pe::Relocation& relocation) {
    return std::tuple(relocation.rva, relocation.width);
  });
  std::vector<RelocatedValue> values;
  for (const pe::Relocation& relocation : relocations) {
    if (!values.empty() && values.back().rva == relocation.rva &&
        values.back().width == relocation.width) {
      ++values.back().times;
    } else {
      values.push_back({.rva = relocation.rva, .width = relocation.width});
    }
  }
  return values;
}

[[nodiscard]] Result<std::span<const RelocatedValue>> SpanOf(
    const Result<std::vector<RelocatedValue>>& values) {
  if (!values) {
    return std::unexpected(values.error());
  }
  return std::span<const RelocatedValue>(*values);
}

}  // namespace

Error BadImage(std::wstring what) { return Error::Win32(pe::kErrorBadExeFormat, std::move(what)); }

Result<std::span<const RelocatedValue>> FileRelocations::Base(const pe::ImageHeaders& headers,
                                                              std::uint64_t file_size,
                                                              const pe::ReadRange& read) {
  if (!base_) {
    base_ = ReadBaseRelocations(headers, file_size, read).transform(ByRva);
  }
  return SpanOf(*base_);
}

Result<std::span<const RelocatedValue>> FileRelocations::FunctionOverrides(
    const pe::ImageHeaders& headers, std::uint64_t file_size, const pe::ReadRange& read) {
  if (!overrides_) {
    overrides_ = ReadFunctionOverrides(headers, file_size, read).transform(ByRva);
  }
  return SpanOf(*overrides_);
}

}  // namespace qi::enrich::detail
