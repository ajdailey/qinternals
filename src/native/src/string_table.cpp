#include "qi/native/string_table.h"

#include <windows.h>

#include <bit>
#include <expected>
#include <format>
#include <utility>

namespace qi::native {
namespace {

constexpr std::size_t kStringsPerBlock = 16;
constexpr std::size_t kUnitSize = 2;
constexpr unsigned kBitsPerByte = 8;
constexpr WORD kRtString = 6;                // RT_STRING
constexpr WORD kLanguageEnglishUs = 0x0409;  // MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US)

// An integer resource type or name, carried in a pointer as MAKEINTRESOURCEW does.
[[nodiscard]] LPCWSTR IntResource(WORD id) noexcept {
  return std::bit_cast<LPCWSTR>(static_cast<std::uintptr_t>(id));
}

// The little-endian 16-bit unit at `offset`. The caller checks that two bytes remain.
[[nodiscard]] std::uint16_t ReadUnit(std::span<const std::byte> bytes, std::size_t offset) {
  const std::span<const std::byte> unit = bytes.subspan(offset, kUnitSize);
  return static_cast<std::uint16_t>(std::to_integer<unsigned>(unit.front()) |
                                    (std::to_integer<unsigned>(unit.back()) << kBitsPerByte));
}

// Removes the first entry from `rest` and returns its code-unit bytes; nullopt when `rest`
// ends inside the entry.
[[nodiscard]] std::optional<std::span<const std::byte>> TakeEntry(
    std::span<const std::byte>& rest) {
  if (rest.size() < kUnitSize) {
    return std::nullopt;
  }
  const std::size_t size = std::size_t{ReadUnit(rest, 0)} * kUnitSize;
  rest = rest.subspan(kUnitSize);
  if (size > rest.size()) {
    return std::nullopt;
  }
  const std::span<const std::byte> entry = rest.first(size);
  rest = rest.subspan(size);
  return entry;
}

}  // namespace

std::optional<std::wstring> ParseStringBlock(std::span<const std::byte> block, std::size_t index) {
  if (index >= kStringsPerBlock) {
    return std::nullopt;
  }
  std::span<const std::byte> entry;
  for (std::size_t i = 0; i <= index; ++i) {
    const std::optional<std::span<const std::byte>> next = TakeEntry(block);
    if (!next) {
      return std::nullopt;
    }
    entry = *next;
  }
  if (entry.empty()) {
    return std::nullopt;
  }
  std::wstring text;
  text.reserve(entry.size() / kUnitSize);
  for (std::size_t offset = 0; offset + kUnitSize <= entry.size(); offset += kUnitSize) {
    text.push_back(static_cast<wchar_t>(ReadUnit(entry, offset)));
  }
  return text;
}

Result<std::wstring> LoadResourceString(std::uint16_t id) {
  const auto block_id = static_cast<WORD>(id / kStringsPerBlock + 1);
  // HRSRC and the HGLOBAL from LoadResource point into the loaded image: nothing to release.
  const HRSRC info =
      FindResourceExW(nullptr, IntResource(kRtString), IntResource(block_id), kLanguageEnglishUs);
  if (info == nullptr) {
    const DWORD error = GetLastError();
    return std::unexpected(
        Error::Win32(error, std::format(L"FindResourceExW(RT_STRING, {})", block_id)));
  }
  const HGLOBAL data = LoadResource(nullptr, info);
  if (data == nullptr) {
    const DWORD error = GetLastError();
    return std::unexpected(
        Error::Win32(error, std::format(L"LoadResource(RT_STRING, {})", block_id)));
  }
  const void* bytes = LockResource(data);
  const DWORD size = SizeofResource(nullptr, info);
  if (bytes == nullptr || size == 0) {
    return std::unexpected(Error::Win32(ERROR_RESOURCE_DATA_NOT_FOUND,
                                        std::format(L"LockResource(RT_STRING, {})", block_id)));
  }
  std::optional<std::wstring> text =
      ParseStringBlock(std::span<const std::byte>(static_cast<const std::byte*>(bytes), size),
                       id % kStringsPerBlock);
  if (!text) {
    return std::unexpected(
        Error::Win32(ERROR_RESOURCE_NAME_NOT_FOUND, std::format(L"string table entry {}", id)));
  }
  return *std::move(text);
}

}  // namespace qi::native
