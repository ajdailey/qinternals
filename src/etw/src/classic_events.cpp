#include "qi/etw/classic_events.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <ranges>
#include <span>
#include <string_view>

#include "qi/common/error.h"
#include "qi/common/expected.h"

namespace qi::etw {
namespace {

constexpr std::uint32_t kErrorInvalidData = 13;  // ERROR_INVALID_DATA
constexpr std::size_t kPointer32 = 4;
constexpr std::size_t kPointer64 = 8;
constexpr std::size_t kMapPointers = 4;  // ViewBase, FileKey, MiscInfo, ViewSize.
constexpr std::size_t kOffsetBytes = 8;
constexpr std::size_t kPidBytes = 4;
constexpr std::size_t kImagePointers = 3;     // ImageBase, ImageSize, DefaultBase.
constexpr std::size_t kImageFixedBytes = 32;  // ProcessId to the signature, the reserved fields.
constexpr std::size_t kCharBytes = sizeof(char16_t);
constexpr std::size_t kTextBlock = 64;  // Characters searched for a terminator at a time.
constexpr unsigned kByteBits = 8;

// The little-endian integer of `bytes` (at most 8).
[[nodiscard]] std::uint64_t Little(std::span<const std::byte> bytes) {
  std::uint64_t value = 0;
  for (const std::byte byte : bytes | std::views::reverse) {
    value = (value << kByteBits) | static_cast<std::uint64_t>(byte);
  }
  return value;
}

[[nodiscard]] bool KnownPointerSize(std::size_t pointer_size) {
  return pointer_size == kPointer32 || pointer_size == kPointer64;
}

// The UTF-16 text `bytes` start with: up to a terminator, or every whole character without one.
[[nodiscard]] std::span<const std::byte> TextOf(std::span<const std::byte> bytes) {
  std::array<char16_t, kTextBlock> block{};
  std::size_t end = 0;
  while (bytes.size() - end >= kCharBytes) {
    const std::size_t units = std::min(block.size(), (bytes.size() - end) / kCharBytes);
    std::memcpy(block.data(), bytes.subspan(end).data(), units * kCharBytes);
    const std::size_t terminator = std::u16string_view(block.data(), units).find(u'\0');
    if (terminator != std::u16string_view::npos) {
      return bytes.first(end + (terminator * kCharBytes));
    }
    end += units * kCharBytes;
  }
  return bytes.first(end);
}

}  // namespace

Result<MapFileFields> ReadMapFile(std::span<const std::byte> payload, std::size_t pointer_size) {
  const std::size_t short_form = (kMapPointers * pointer_size) + kPidBytes;
  const std::size_t long_form = short_form + kOffsetBytes;
  if (!KnownPointerSize(pointer_size) ||
      (payload.size() != short_form && payload.size() != long_form)) {
    return std::unexpected(Error::Win32(
        kErrorInvalidData, std::format(L"FileIo map event: {} bytes with {}-byte pointers",
                                       payload.size(), pointer_size)));
  }
  MapFileFields fields;
  const auto pointer = [&](std::size_t index) {
    return Little(payload.subspan(index * pointer_size, pointer_size));
  };
  fields.view_base = pointer(0);
  fields.file_key = pointer(1);
  fields.misc = pointer(2);
  fields.view_size = pointer(3);
  std::size_t at = kMapPointers * pointer_size;
  if (payload.size() == long_form) {
    fields.byte_offset = Little(payload.subspan(at, kOffsetBytes));
    at += kOffsetBytes;
  }
  fields.pid = static_cast<std::uint32_t>(Little(payload.subspan(at, kPidBytes)));
  return fields;
}

Result<FileNameFields> ReadFileName(std::span<const std::byte> payload, std::size_t pointer_size) {
  if (!KnownPointerSize(pointer_size) || payload.size() < pointer_size) {
    return std::unexpected(Error::Win32(
        kErrorInvalidData, std::format(L"FileIo name event: {} bytes", payload.size())));
  }
  FileNameFields fields;
  fields.file_object = Little(payload.first(pointer_size));
  const std::span<const std::byte> text = payload.subspan(pointer_size);
  if (text.size() < kCharBytes) {
    return std::unexpected(Error::Win32(kErrorInvalidData, L"FileIo name event: no name"));
  }
  fields.name = TextOf(text);
  return fields;
}

Result<ImageFields> ReadImage(std::span<const std::byte> payload, std::size_t pointer_size) {
  const std::size_t name_at = (kImagePointers * pointer_size) + kImageFixedBytes;
  if (!KnownPointerSize(pointer_size) || payload.size() < name_at + kCharBytes) {
    return std::unexpected(Error::Win32(
        kErrorInvalidData,
        std::format(L"Image event: {} bytes with {}-byte pointers", payload.size(), pointer_size)));
  }
  return ImageFields{
      .base = Little(payload.first(pointer_size)),
      .size = Little(payload.subspan(pointer_size, pointer_size)),
      .pid = static_cast<std::uint32_t>(Little(payload.subspan(2 * pointer_size, kPidBytes))),
      .name = TextOf(payload.subspan(name_at))};
}

}  // namespace qi::etw
