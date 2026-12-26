// The classic fixed layouts: a map event in its 44- and 36-byte forms (64-bit pointers) and its
// 28- and 20-byte forms (32-bit), any other size refused; a name event's name up to its terminator,
// or to the payload's end without one, and a payload without a name refused; an Image event for
// both pointer sizes, cut payloads refused.

#include "qi/etw/classic_events.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "qi/common/expected.h"

namespace qi::etw {
namespace {

constexpr std::size_t kPointer64 = 8;
constexpr std::size_t kPointer32 = 4;
constexpr std::size_t kCharBytes = 2;
constexpr std::uint64_t kViewBase = 0x7FFE0000;
constexpr std::uint64_t kFileKey = 0xA030;
constexpr std::uint64_t kMisc = 0x5;
constexpr std::uint64_t kViewSize = 0x10000;
constexpr std::uint64_t kByteOffset = 0x2000;
constexpr std::uint32_t kPid = 4;
constexpr std::uint64_t kFileObject = 0xA020;
constexpr std::uint16_t kAfterTerminator = 0x4141;
constexpr std::size_t kShortForm64 = 36;
constexpr unsigned kByteBits = 8;
constexpr std::uint64_t kLowByte = 0xFF;

// `value` as `Size` little-endian bytes.
template <std::size_t Size>
void Append(std::vector<std::byte>& bytes, std::uint64_t value) {
  for (std::size_t i = 0; i < Size; ++i) {
    bytes.push_back(static_cast<std::byte>((value >> (kByteBits * i)) & kLowByte));
  }
}

// A map event's payload with `Pointer`-byte pointers.
template <std::size_t Pointer>
[[nodiscard]] std::vector<std::byte> MapPayloadOf(bool with_offset) {
  std::vector<std::byte> bytes;
  for (const std::uint64_t value : {kViewBase, kFileKey, kMisc, kViewSize}) {
    Append<Pointer>(bytes, value);
  }
  if (with_offset) {
    Append<sizeof(std::uint64_t)>(bytes, kByteOffset);
  }
  Append<sizeof(std::uint32_t)>(bytes, kPid);
  return bytes;
}

[[nodiscard]] std::vector<std::byte> MapPayload(std::size_t pointer, bool with_offset) {
  return pointer == kPointer64 ? MapPayloadOf<kPointer64>(with_offset)
                               : MapPayloadOf<kPointer32>(with_offset);
}

TEST(ClassicEventsTest, AMapEventReadsInEachForm) {
  for (const std::size_t pointer : {kPointer64, kPointer32}) {
    for (const bool with_offset : {true, false}) {
      const std::vector<std::byte> payload = MapPayload(pointer, with_offset);
      const Result<MapFileFields> map = ReadMapFile(payload, pointer);
      ASSERT_TRUE(map.has_value()) << payload.size();
      EXPECT_EQ(*map, (MapFileFields{.view_base = kViewBase,
                                     .file_key = kFileKey,
                                     .misc = kMisc,
                                     .view_size = kViewSize,
                                     .byte_offset = with_offset ? kByteOffset : 0U,
                                     .pid = kPid}));
    }
  }
}

TEST(ClassicEventsTest, AMapEventOfAnotherSizeIsRefused) {
  std::vector<std::byte> payload = MapPayload(kPointer64, true);
  payload.push_back(std::byte{0});
  EXPECT_FALSE(ReadMapFile(payload, kPointer64).has_value());
  payload.resize(kShortForm64 - 1);
  EXPECT_FALSE(ReadMapFile(payload, kPointer64).has_value());
  EXPECT_FALSE(ReadMapFile(MapPayload(kPointer64, true), kCharBytes).has_value());
}

TEST(ClassicEventsTest, ANameEventReadsUpToItsTerminator) {
  constexpr std::wstring_view kName = L"\\mock\\v.dat";
  std::vector<std::byte> payload;
  Append<kPointer64>(payload, kFileObject);
  for (const wchar_t c : kName) {
    Append<kCharBytes>(payload, static_cast<std::uint16_t>(c));
  }
  Append<kCharBytes>(payload, 0);
  Append<kCharBytes>(payload, kAfterTerminator);  // Not the name's.
  const Result<FileNameFields> name = ReadFileName(payload, kPointer64);
  ASSERT_TRUE(name.has_value());
  EXPECT_EQ(name->file_object, kFileObject);
  EXPECT_EQ(name->name.size(), kName.size() * kCharBytes);
}

// Every length up to past two of the blocks TextOf searches, with characters that hold a zero byte
// on either side.
TEST(ClassicEventsTest, ANameEndsAtItsTerminatorAtEveryLength) {
  constexpr std::size_t kLongest = 200;
  constexpr std::uint16_t kLowZero = 0x4100;
  constexpr std::uint16_t kHighZero = 0x0041;
  for (std::size_t length = 0; length <= kLongest; ++length) {
    std::vector<std::byte> payload;
    Append<kPointer64>(payload, kFileObject);
    for (std::size_t i = 0; i < length; ++i) {
      Append<kCharBytes>(payload, i % 2 == 0 ? kHighZero : kLowZero);
    }
    const std::size_t bytes = length * kCharBytes;
    if (length != 0) {
      const Result<FileNameFields> open = ReadFileName(payload, kPointer64);
      ASSERT_TRUE(open.has_value());
      EXPECT_EQ(open->name.size(), bytes) << length;
    }
    Append<kCharBytes>(payload, 0);
    Append<kCharBytes>(payload, kAfterTerminator);
    const Result<FileNameFields> name = ReadFileName(payload, kPointer64);
    ASSERT_TRUE(name.has_value());
    EXPECT_EQ(name->name.size(), bytes) << length;
  }
}

TEST(ClassicEventsTest, ANameEventWithoutATerminatorReadsToThePayloadsEnd) {
  constexpr std::wstring_view kName = L"\\mock\\v.dat";
  std::vector<std::byte> payload;
  Append<kPointer64>(payload, kFileObject);
  for (const wchar_t c : kName) {
    Append<kCharBytes>(payload, static_cast<std::uint16_t>(c));
  }
  const Result<FileNameFields> name = ReadFileName(payload, kPointer64);
  ASSERT_TRUE(name.has_value());
  EXPECT_EQ(name->file_object, kFileObject);
  EXPECT_EQ(name->name.size(), kName.size() * kCharBytes);

  payload.push_back(std::byte{'x'});  // Half a character.
  const Result<FileNameFields> odd = ReadFileName(payload, kPointer64);
  ASSERT_TRUE(odd.has_value());
  EXPECT_EQ(odd->name.size(), kName.size() * kCharBytes);

  EXPECT_FALSE(ReadFileName(std::span(payload).first(kPointer64 + 1), kPointer64).has_value());
  EXPECT_FALSE(ReadFileName(std::span(payload).first(kPointer64), kPointer64).has_value());
  EXPECT_FALSE(ReadFileName(std::span(payload).first(kPointer64 - 1), kPointer64).has_value());
}

// An Image event's payload with `Pointer`-byte pointers; each field the reader skips is non-zero.
template <std::size_t Pointer>
[[nodiscard]] std::vector<std::byte> ImagePayloadOf(std::wstring_view name) {
  constexpr std::uint32_t kSkipped = 0x51515151;
  constexpr int kReservedFields = 4;
  std::vector<std::byte> bytes;
  Append<Pointer>(bytes, kViewBase);
  Append<Pointer>(bytes, kViewSize);
  Append<sizeof(kPid)>(bytes, kPid);
  for (int i = 0; i < 3; ++i) {  // Checksum, time stamp, signature and padding.
    Append<sizeof(kSkipped)>(bytes, kSkipped);
  }
  Append<Pointer>(bytes, kSkipped);  // DefaultBase.
  for (int i = 0; i < kReservedFields; ++i) {
    Append<sizeof(kSkipped)>(bytes, kSkipped);
  }
  for (const wchar_t c : name) {
    Append<kCharBytes>(bytes, static_cast<std::uint16_t>(c));
  }
  Append<kCharBytes>(bytes, 0);
  return bytes;
}

TEST(ClassicEventsTest, AnImageEventReadsForBothPointerSizesAndACutOneIsRefused) {
  constexpr std::wstring_view kName = L"\\mock\\v.dll";
  constexpr std::size_t kNameAt64 = 56;
  constexpr std::size_t kNameAt32 = 44;
  for (const std::size_t pointer : {kPointer64, kPointer32}) {
    const std::vector<std::byte> payload = pointer == kPointer64
                                               ? ImagePayloadOf<kPointer64>(kName)
                                               : ImagePayloadOf<kPointer32>(kName);
    const std::size_t name_at = pointer == kPointer64 ? kNameAt64 : kNameAt32;
    const Result<ImageFields> image = ReadImage(payload, pointer);
    ASSERT_TRUE(image.has_value()) << pointer;
    EXPECT_EQ(image->base, kViewBase);
    EXPECT_EQ(image->size, kViewSize);
    EXPECT_EQ(image->pid, kPid);
    EXPECT_EQ(image->name.size(), kName.size() * kCharBytes);
    EXPECT_EQ(image->name.data(), std::span(payload).subspan(name_at).data());
    for (std::size_t size = 0; size < name_at + kCharBytes; ++size) {
      EXPECT_FALSE(ReadImage(std::span(payload).first(size), pointer).has_value()) << size;
    }
    // Without its terminator the name ends with the payload.
    const Result<ImageFields> cut =
        ReadImage(std::span(payload).first(payload.size() - kCharBytes), pointer);
    ASSERT_TRUE(cut.has_value());
    EXPECT_EQ(cut->name.size(), kName.size() * kCharBytes);
  }
  EXPECT_FALSE(ReadImage(ImagePayloadOf<kPointer64>(kName), kCharBytes).has_value());
}

}  // namespace
}  // namespace qi::etw
