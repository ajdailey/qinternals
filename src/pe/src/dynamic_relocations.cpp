#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <vector>

#include "bytes.h"
#include "qi/common/expected.h"
#include "qi/pe/pe_image.h"

namespace qi::pe {
namespace {

using detail::BadImage;
using detail::ReadAt;
using detail::Slice;

// IMAGE_LOAD_CONFIG_DIRECTORY: DynamicValueRelocTableOffset, then the 1-based
// DynamicValueRelocTableSection.
constexpr std::size_t kTableOffset32 = 0x88;
constexpr std::size_t kTableOffset64 = 0xE0;
constexpr std::size_t kTableSection = sizeof(std::uint32_t);
// IMAGE_DYNAMIC_RELOCATION_TABLE: Version and Size; then IMAGE_DYNAMIC_RELOCATION32/64, packed:
// Symbol (4 or 8 bytes) and BaseRelocSize.
constexpr std::size_t kTableHeader = 8;
constexpr std::uint32_t kTableVersion = 1;
constexpr std::uint64_t kFunctionOverride = 7;  // IMAGE_DYNAMIC_RELOCATION_FUNCTION_OVERRIDE
// IMAGE_FUNCTION_OVERRIDE_DYNAMIC_RELOCATION: OriginalRva, BDDOffset, RvaSize, BaseRelocSize; then
// RvaSize bytes of RVAs and BaseRelocSize bytes of base relocation blocks.
constexpr std::size_t kOverrideHeader = 16;
constexpr std::size_t kOverrideRvaSize = 8;
constexpr std::size_t kOverrideRelocSize = 12;
constexpr std::size_t kBlockHeader = 8;
constexpr unsigned kTypeShift = 12;
constexpr std::uint16_t kOffsetMask = 0x0FFF;
constexpr std::uint16_t kX64Rel32 = 1;       // IMAGE_FUNCTION_OVERRIDE_X64_REL32
constexpr std::uint16_t kArm64Branch26 = 2;  // IMAGE_FUNCTION_OVERRIDE_ARM64_BRANCH26

// The relocation blocks of one override, appended to `out`.
[[nodiscard]] Result<void> AppendBlocks(std::span<const std::byte> blocks,
                                        std::vector<Relocation>& out) {
  std::size_t at = 0;
  while (blocks.size() - at >= kBlockHeader) {
    const auto page = ReadAt<std::uint32_t>(blocks, at).value_or(0);
    const auto size = ReadAt<std::uint32_t>(blocks, at + sizeof(std::uint32_t)).value_or(0);
    if (size < kBlockHeader || size > blocks.size() - at) {
      return std::unexpected(BadImage(std::format(
          L"function override block at 0x{:X}: {} bytes, outside the override", at, size)));
    }
    for (std::size_t entry = at + kBlockHeader; entry + sizeof(std::uint16_t) <= at + size;
         entry += sizeof(std::uint16_t)) {
      const std::uint16_t value = ReadAt<std::uint16_t>(blocks, entry).value_or(0);
      const auto type = static_cast<std::uint16_t>(value >> kTypeShift);
      if (type == 0) {
        continue;  // Padding.
      }
      out.push_back({.rva = page + (value & kOffsetMask),
                     .width = static_cast<std::uint8_t>(
                         type == kX64Rel32 || type == kArm64Branch26 ? sizeof(std::uint32_t) : 0)});
    }
    at += size;
  }
  return {};
}

// The overrides of one function override entry, `body` its bytes after the entry header.
[[nodiscard]] Result<void> AppendOverrides(std::span<const std::byte> body,
                                           std::vector<Relocation>& out) {
  const std::optional<std::uint32_t> size = ReadAt<std::uint32_t>(body, 0);
  const std::optional<std::span<const std::byte>> overrides =
      size ? Slice(body, sizeof(std::uint32_t), *size) : std::nullopt;
  if (!overrides) {
    return std::unexpected(BadImage(L"function override header: outside its entry"));
  }
  std::size_t at = 0;
  while (overrides->size() - at >= kOverrideHeader) {
    const std::uint32_t rvas = ReadAt<std::uint32_t>(*overrides, at + kOverrideRvaSize).value_or(0);
    const std::uint32_t relocs =
        ReadAt<std::uint32_t>(*overrides, at + kOverrideRelocSize).value_or(0);
    const std::size_t room = overrides->size() - at - kOverrideHeader;
    if (rvas > room || relocs > room - rvas) {
      return std::unexpected(
          BadImage(std::format(L"function override at 0x{:X}: outside the overrides", at)));
    }
    if (Result<void> added =
            AppendBlocks(overrides->subspan(at + kOverrideHeader + rvas, relocs), out);
        !added) {
      return added;
    }
    at += kOverrideHeader + rvas + relocs;
  }
  return {};
}

}  // namespace

std::optional<std::uint64_t> DynamicRelocationsOffset(
    const ImageHeaders& headers, std::span<const std::byte> load_config) noexcept {
  const std::size_t field = headers.pe32_plus ? kTableOffset64 : kTableOffset32;
  const std::uint32_t declared = ReadAt<std::uint32_t>(load_config, 0).value_or(0);
  const std::optional<std::uint32_t> offset = ReadAt<std::uint32_t>(load_config, field);
  const std::optional<std::uint16_t> section =
      ReadAt<std::uint16_t>(load_config, field + kTableSection);
  if (declared < field + kTableSection + sizeof(std::uint16_t) || !offset || !section ||
      *section == 0 || *section > headers.sections.size()) {
    return std::nullopt;
  }
  const Section& holder = headers.sections.at(*section - 1);
  if (*offset >= holder.raw_size) {
    return std::nullopt;
  }
  return std::uint64_t{holder.raw_offset} + *offset;
}

Result<std::vector<Relocation>> FunctionOverrideRelocations(std::span<const std::byte> table,
                                                            bool pe32_plus) {
  const std::optional<std::uint32_t> version = ReadAt<std::uint32_t>(table, 0);
  const std::optional<std::uint32_t> size = ReadAt<std::uint32_t>(table, sizeof(std::uint32_t));
  if (!version || !size || *version != kTableVersion) {
    return std::unexpected(BadImage(L"dynamic value relocation table: not version 1"));
  }
  const std::optional<std::span<const std::byte>> entries = Slice(table, kTableHeader, *size);
  if (!entries) {
    return std::unexpected(BadImage(L"dynamic value relocation table: past its bytes"));
  }
  const std::size_t symbol_size = pe32_plus ? sizeof(std::uint64_t) : sizeof(std::uint32_t);
  const std::size_t header = symbol_size + sizeof(std::uint32_t);
  std::vector<Relocation> relocations;
  std::size_t at = 0;
  while (entries->size() - at >= header) {
    const std::uint64_t symbol = pe32_plus ? ReadAt<std::uint64_t>(*entries, at).value_or(0)
                                           : ReadAt<std::uint32_t>(*entries, at).value_or(0);
    const std::uint32_t body_size = ReadAt<std::uint32_t>(*entries, at + symbol_size).value_or(0);
    if (body_size > entries->size() - at - header) {
      return std::unexpected(BadImage(std::format(
          L"dynamic relocation at 0x{:X}: {} bytes, outside the table", at, body_size)));
    }
    if (symbol == kFunctionOverride) {
      if (Result<void> added =
              AppendOverrides(entries->subspan(at + header, body_size), relocations);
          !added) {
        return std::unexpected(added.error());
      }
    }
    at += header + body_size;
  }
  return relocations;
}

}  // namespace qi::pe
