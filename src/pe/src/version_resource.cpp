#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bytes.h"
#include "qi/pe/pe_image.h"

namespace qi::pe {
namespace {

using detail::ReadAt;

// Version resource blocks.
constexpr std::size_t kBlockHeaderSize = 6;  // wLength, wValueLength, wType
constexpr std::size_t kBlockAlignment = 4;
constexpr std::uint16_t kTextValue = 1;
constexpr std::size_t kFixedFileInfoSize = 52;
constexpr std::uint32_t kFixedFileInfoSignature = 0xFEEF04BD;
constexpr std::size_t kTableKeyDigits = 8;
constexpr unsigned kLanguageShift = 16;
constexpr std::uint32_t kCodePageMask = 0xFFFF;
constexpr unsigned kHighShift = 32;
constexpr unsigned kHexDigitBits = 4;
constexpr unsigned kHexLetterBase = 10;

[[nodiscard]] Error BadVersion(std::wstring what) {
  return Error::Win32(kErrorInvalidData, std::move(what));
}

[[nodiscard]] constexpr std::size_t AlignUp(std::size_t offset) noexcept {
  return (offset + kBlockAlignment - 1) & ~(kBlockAlignment - 1);
}

}  // namespace

namespace {

// One version block: its key, its value bytes and its children's bytes.
struct Block {
  std::wstring key;
  std::span<const std::byte> value;  // wValueLength bytes, or characters for text, cut at the end.
  // wValueLength characters whatever wType, cut at the end: resource compilers write a String's
  // length in either unit and with either type.
  std::span<const std::byte> text;
  std::span<const std::byte> children;  // From the aligned first child to the block end.
  std::size_t length = 0;               // wLength, at least the header and key.
};

// The block at `offset` of `bytes`, whose length must end inside `bytes` (its parent).
[[nodiscard]] Result<Block> ReadBlock(std::span<const std::byte> bytes, std::size_t offset) {
  const auto length = ReadAt<std::uint16_t>(bytes, offset);
  const auto value_length = ReadAt<std::uint16_t>(bytes, offset + sizeof(std::uint16_t));
  const auto type = ReadAt<std::uint16_t>(bytes, offset + (2 * sizeof(std::uint16_t)));
  if (!length || !value_length || !type || *length < kBlockHeaderSize ||
      *length > bytes.size() - offset) {
    return std::unexpected(BadVersion(
        std::format(L"version block at +0x{:X}: length {} outside its parent's {} bytes", offset,
                    length.value_or(0), bytes.size() - std::min(offset, bytes.size()))));
  }
  const std::span<const std::byte> block = bytes.subspan(offset, *length);
  Block result{.key = {}, .value = {}, .text = {}, .children = {}, .length = *length};
  std::size_t at = kBlockHeaderSize;
  for (;;) {
    const std::optional<std::uint16_t> unit = ReadAt<std::uint16_t>(block, at);
    if (!unit) {
      return std::unexpected(
          BadVersion(std::format(L"version block at +0x{:X}: key without a NUL", offset)));
    }
    at += sizeof(std::uint16_t);
    if (*unit == 0) {
      break;
    }
    result.key.push_back(static_cast<wchar_t>(*unit));
  }
  const std::size_t value_start = std::min(AlignUp(at), block.size());
  const std::size_t value_bytes =
      *type == kTextValue ? std::size_t{*value_length} * sizeof(std::uint16_t) : *value_length;
  const std::size_t value_end = std::min(value_start + value_bytes, block.size());
  result.value = block.subspan(value_start, value_end - value_start);
  result.text = block.subspan(
      value_start,
      std::min(std::size_t{*value_length} * sizeof(std::uint16_t), block.size() - value_start));
  const std::size_t children_start = std::min(AlignUp(value_end), block.size());
  result.children = block.subspan(children_start);
  return result;
}

// Calls `visit` for each child block in `children`.
template <typename Visit>
[[nodiscard]] Result<void> ForEachChild(std::span<const std::byte> children, Visit visit) {
  std::size_t offset = 0;
  while (offset < children.size()) {
    // Padding after the last child.
    if (children.size() - offset < kBlockHeaderSize) {
      return {};
    }
    Result<Block> child = ReadBlock(children, offset);
    if (!child) {
      return std::unexpected(child.error());
    }
    if (Result<void> visited = visit(*child); !visited) {
      return visited;
    }
    offset = AlignUp(offset + child->length);
  }
  return {};
}

// A text value up to its first NUL.
[[nodiscard]] std::wstring Text(std::span<const std::byte> value) {
  std::wstring text;
  for (std::size_t at = 0; at + sizeof(std::uint16_t) <= value.size();
       at += sizeof(std::uint16_t)) {
    const std::uint16_t unit = ReadAt<std::uint16_t>(value, at).value_or(0);
    if (unit == 0) {
      break;
    }
    text.push_back(static_cast<wchar_t>(unit));
  }
  return text;
}

[[nodiscard]] std::optional<std::uint32_t> ParseHex(std::wstring_view digits) {
  std::uint32_t value = 0;
  for (const wchar_t c : digits) {
    std::uint32_t digit = 0;
    if (c >= L'0' && c <= L'9') {
      digit = static_cast<std::uint32_t>(c - L'0');
    } else if (c >= L'a' && c <= L'f') {
      digit = static_cast<std::uint32_t>(c - L'a') + kHexLetterBase;
    } else if (c >= L'A' && c <= L'F') {
      digit = static_cast<std::uint32_t>(c - L'A') + kHexLetterBase;
    } else {
      return std::nullopt;
    }
    value = (value << kHexDigitBits) | digit;
  }
  return value;
}

[[nodiscard]] std::optional<FixedFileInfo> Fixed(std::span<const std::byte> value) {
  if (value.size() < kFixedFileInfoSize ||
      ReadAt<std::uint32_t>(value, 0).value_or(0) != kFixedFileInfoSignature) {
    return std::nullopt;
  }
  std::array<std::uint32_t, kFixedFileInfoSize / sizeof(std::uint32_t)> words{};
  std::memcpy(words.data(), value.data(), kFixedFileInfoSize);
  const auto pair = [&words](std::size_t high) {
    return (std::uint64_t{words.at(high)} << kHighShift) | words.at(high + 1);
  };
  // Words: signature, struct version, file version MS and LS, product version MS and LS, flags
  // mask, flags, OS, type, subtype, date MS and LS.
  constexpr std::size_t kFileVersion = 2;
  constexpr std::size_t kProductVersion = 4;
  constexpr std::size_t kFlagsMask = 6;
  constexpr std::size_t kFlags = 7;
  constexpr std::size_t kOs = 8;
  constexpr std::size_t kType = 9;
  constexpr std::size_t kSubtype = 10;
  constexpr std::size_t kDate = 11;
  return FixedFileInfo{.file_version = pair(kFileVersion),
                       .product_version = pair(kProductVersion),
                       .file_flags_mask = words.at(kFlagsMask),
                       .file_flags = words.at(kFlags),
                       .file_os = words.at(kOs),
                       .file_type = words.at(kType),
                       .file_subtype = words.at(kSubtype),
                       .file_date = pair(kDate)};
}

}  // namespace

Result<VersionInfo> ParseVersionResource(std::span<const std::byte> resource) {
  const Result<Block> root = ReadBlock(resource, 0);
  if (!root) {
    return std::unexpected(root.error());
  }
  if (root->key != L"VS_VERSION_INFO") {
    return std::unexpected(BadVersion(L"version resource: root key is not VS_VERSION_INFO"));
  }
  VersionInfo info;
  info.fixed = Fixed(root->value);
  const Result<void> walked = ForEachChild(root->children, [&info](const Block& file_info) {
    if (file_info.key != L"StringFileInfo") {
      return Result<void>();
    }
    return ForEachChild(file_info.children, [&info](const Block& table) {
      const std::optional<std::uint32_t> id =
          table.key.size() == kTableKeyDigits ? ParseHex(table.key) : std::nullopt;
      if (!id) {
        return Result<void>();
      }
      VersionStringTable strings{.language = static_cast<std::uint16_t>(*id >> kLanguageShift),
                                 .code_page = static_cast<std::uint16_t>(*id & kCodePageMask),
                                 .strings = {}};
      Result<void> read = ForEachChild(table.children, [&strings](const Block& entry) {
        strings.strings.push_back(VersionString{.key = entry.key, .value = Text(entry.text)});
        return Result<void>();
      });
      if (!read) {
        return read;
      }
      info.tables.push_back(std::move(strings));
      return Result<void>();
    });
  });
  if (!walked) {
    return std::unexpected(walked.error());
  }
  return info;
}

}  // namespace qi::pe
