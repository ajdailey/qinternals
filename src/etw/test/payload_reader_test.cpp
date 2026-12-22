// PayloadReader over built layouts and payloads: fixed in-types, pointer sizes, lengths and counts
// from earlier fields, terminated and counted strings, a SID, a layout past the inline fields, and
// each failure, which every later field shares.

#include "qi/etw/payload_reader.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

namespace in = native::etw_in_type;

constexpr std::uint32_t kErrorInvalidData = 13;
constexpr std::uint32_t kErrorNotSupported = 50;
constexpr std::uint32_t kErrorNotFound = 1168;
constexpr std::size_t kPointer64 = 8;
constexpr std::size_t kPointer32 = 4;
constexpr std::uint8_t kFill = 0xAB;
constexpr std::uint16_t kUnknownType = 999;
constexpr int kNtAuthority = 5;  // S-1-5.

[[nodiscard]] native::EtwField Field(std::wstring name, std::uint16_t type) {
  native::EtwField field;
  field.name = std::move(name);
  field.in_type = type;
  return field;
}

[[nodiscard]] std::vector<std::byte> Bytes(std::initializer_list<int> values) {
  std::vector<std::byte> bytes;
  for (const int value : values) {
    bytes.push_back(static_cast<std::byte>(value));
  }
  return bytes;
}

[[nodiscard]] std::vector<std::byte> Filled(std::size_t size) {
  return std::vector<std::byte>(size, std::byte{kFill});
}

[[nodiscard]] FieldExtent At(std::size_t offset, std::size_t size) {
  return {.offset = offset, .size = size};
}

TEST(PayloadReaderTest, FixedTypesFollowEachOther) {
  const native::EtwLayout layout{{Field(L"a", in::kUInt8), Field(L"b", in::kUInt16),
                                  Field(L"c", in::kUInt32), Field(L"d", in::kUInt64),
                                  Field(L"e", in::kGuid), Field(L"f", in::kFileTime)}};
  const std::vector<std::byte> payload = Filled(1 + 2 + 4 + 8 + 16 + 8);
  const PayloadReader reader(layout, payload, kPointer64);
  EXPECT_EQ(reader.Extent(L"a"), At(0, 1));
  EXPECT_EQ(reader.Extent(L"b"), At(1, 2));
  EXPECT_EQ(reader.Extent(L"c"), At(3, 4));
  EXPECT_EQ(reader.Extent(L"d"), At(7, 8));
  EXPECT_EQ(reader.Extent(L"e"), At(15, 16));
  EXPECT_EQ(reader.Extent(L"f"), At(31, 8));
}

// Past PayloadReader::kInlineFields the extents continue in the overflow, a count from an inline
// field included.
TEST(PayloadReaderTest, ALayoutPastTheInlineFieldsReadsToItsLastField) {
  constexpr std::size_t kFields = PayloadReader::kInlineFields + 8;
  constexpr std::size_t kLastBytes = sizeof(std::uint16_t) * 3;  // Three elements.
  native::EtwLayout layout;
  for (std::size_t i = 0; i + 1 < kFields; ++i) {
    layout.fields.push_back(Field(std::format(L"f{}", i), in::kUInt8));
  }
  native::EtwField counted = Field(L"last", in::kUInt16);
  counted.count_from = 0;
  layout.fields.push_back(counted);
  std::vector<std::byte> payload = Filled(kFields - 1 + kLastBytes);
  payload.front() = std::byte{3};
  const PayloadReader reader(layout, payload, kPointer64);
  EXPECT_EQ(reader.Extent(std::format(L"f{}", kFields - 2)), At(kFields - 2, 1));
  EXPECT_EQ(reader.Extent(L"last"), At(kFields - 1, kLastBytes));
}

TEST(PayloadReaderTest, APointerTakesTheEventsPointerSize) {
  const native::EtwLayout layout{{Field(L"p", in::kPointer), Field(L"n", in::kUInt32)}};
  const std::vector<std::byte> payload = Filled(12);
  EXPECT_EQ(PayloadReader(layout, payload, kPointer64).Extent(L"n"), At(8, 4));
  EXPECT_EQ(PayloadReader(layout, payload, kPointer32).Extent(L"n"), At(4, 4));
}

TEST(PayloadReaderTest, ALengthFromAnEarlierFieldSizesABinary) {
  native::EtwField data = Field(L"data", in::kBinary);
  data.length_from = 0;
  const native::EtwLayout layout{{Field(L"length", in::kUInt16), data, Field(L"tail", in::kUInt8)}};
  const std::vector<std::byte> payload = Bytes({3, 0, 1, 2, 3, 9});
  const PayloadReader reader(layout, payload, kPointer64);
  EXPECT_EQ(reader.Extent(L"data"), At(2, 3));
  EXPECT_EQ(reader.Extent(L"tail"), At(5, 1));
}

TEST(PayloadReaderTest, ACountFromAnEarlierFieldRepeatsAnElement) {
  native::EtwField items = Field(L"items", in::kUInt16);
  items.count_from = 0;
  const native::EtwLayout layout{{Field(L"count", in::kUInt8), items, Field(L"tail", in::kUInt8)}};
  const std::vector<std::byte> payload = Bytes({3, 1, 0, 2, 0, 3, 0, 7});
  const PayloadReader reader(layout, payload, kPointer64);
  EXPECT_EQ(reader.Extent(L"items"), At(1, 6));
  EXPECT_EQ(reader.Extent(L"tail"), At(7, 1));
}

TEST(PayloadReaderTest, AHugeCountEndsAtThePayloadsEnd) {
  native::EtwField items = Field(L"items", in::kUInt8);
  items.count_from = 0;
  const native::EtwLayout layout{{Field(L"count", in::kUInt32), items}};
  const std::vector<std::byte> payload = Bytes({0xFF, 0xFF, 0xFF, 0xFF, 1, 2});
  const Result<FieldExtent> extent = PayloadReader(layout, payload, kPointer64).Extent(L"items");
  ASSERT_FALSE(extent.has_value());
  EXPECT_EQ(extent.error().code(), kErrorInvalidData);
}

// A length whose byte count overflows 64 bits.
TEST(PayloadReaderTest, AHugeStringLengthEndsAtThePayloadsEnd) {
  native::EtwField text = Field(L"text", in::kUnicodeString);
  text.length_from = 0;
  const native::EtwLayout layout{{Field(L"length", in::kUInt64), text}};
  const std::vector<std::byte> payload = Bytes({1, 0, 0, 0, 0, 0, 0, 0x80, 1, 2, 3, 4});
  const Result<FieldExtent> extent = PayloadReader(layout, payload, kPointer64).Extent(L"text");
  ASSERT_FALSE(extent.has_value());
  EXPECT_EQ(extent.error().code(), kErrorInvalidData);
}

TEST(PayloadReaderTest, ATerminatedStringEndsAfterItsTerminator) {
  const native::EtwLayout layout{{Field(L"name", in::kUnicodeString), Field(L"n", in::kUInt8),
                                  Field(L"ansi", in::kAnsiString), Field(L"m", in::kUInt8)}};
  const std::vector<std::byte> payload = Bytes({'a', 0, 'b', 0, 0, 0, 5, 'x', 'y', 0, 6});
  const PayloadReader reader(layout, payload, kPointer64);
  EXPECT_EQ(reader.Extent(L"name"), At(0, 6));
  EXPECT_EQ(reader.Extent(L"n"), At(6, 1));
  EXPECT_EQ(reader.Extent(L"ansi"), At(7, 3));
  EXPECT_EQ(reader.Extent(L"m"), At(10, 1));
}

TEST(PayloadReaderTest, AStringWithoutATerminatorFailsAndSoDoesTheNextField) {
  const native::EtwLayout layout{{Field(L"name", in::kUnicodeString), Field(L"n", in::kUInt8)}};
  const std::vector<std::byte> payload = Bytes({'a', 0, 'b', 0});
  const PayloadReader reader(layout, payload, kPointer64);
  ASSERT_FALSE(reader.Extent(L"name").has_value());
  EXPECT_EQ(reader.Extent(L"name").error().code(), kErrorInvalidData);
  ASSERT_FALSE(reader.Extent(L"n").has_value());
  EXPECT_EQ(reader.Extent(L"n").error().code(), kErrorInvalidData);
}

TEST(PayloadReaderTest, CountedStringsAndADumpCarryTheirLength) {
  const native::EtwLayout layout{{Field(L"counted", in::kManifestCountedString),
                                  Field(L"dump", in::kHexDump), Field(L"n", in::kUInt8)}};
  const std::vector<std::byte> payload = Bytes({2, 0, 'a', 0, 1, 0, 0, 0, 7, 9});
  const PayloadReader reader(layout, payload, kPointer64);
  EXPECT_EQ(reader.Extent(L"counted"), At(0, 4));
  EXPECT_EQ(reader.Extent(L"dump"), At(4, 5));
  EXPECT_EQ(reader.Extent(L"n"), At(9, 1));
}

TEST(PayloadReaderTest, ASidIsSizedByItsSubAuthorityCount) {
  const native::EtwLayout layout{{Field(L"sid", in::kSid), Field(L"n", in::kUInt8)}};
  // S-1-5 with two sub-authorities.
  std::vector<std::byte> payload = Bytes({1, 2, 0, 0, 0, 0, 0, kNtAuthority});
  const std::vector<std::byte> rest = Filled(8 + 1);
  payload.insert(payload.end(), rest.begin(), rest.end());
  const PayloadReader reader(layout, payload, kPointer64);
  EXPECT_EQ(reader.Extent(L"sid"), At(0, 16));
  EXPECT_EQ(reader.Extent(L"n"), At(16, 1));
}

TEST(PayloadReaderTest, AFieldPastThePayloadFailsAndEarlierOnesStand) {
  const native::EtwLayout layout{
      {Field(L"a", in::kUInt32), Field(L"b", in::kUInt32), Field(L"c", in::kUInt8)}};
  const std::vector<std::byte> payload = Filled(6);
  const PayloadReader reader(layout, payload, kPointer64);
  EXPECT_EQ(reader.Extent(L"a"), At(0, 4));
  ASSERT_FALSE(reader.Extent(L"b").has_value());
  EXPECT_EQ(reader.Extent(L"b").error().code(), kErrorInvalidData);
  ASSERT_FALSE(reader.Extent(L"c").has_value());
}

TEST(PayloadReaderTest, AStructAndAnUnknownTypeAreNotSupported) {
  native::EtwField record = Field(L"record", 0);
  record.is_struct = true;
  const std::vector<std::byte> payload = Filled(16);
  const native::EtwLayout with_struct{{record, Field(L"n", in::kUInt8)}};
  const PayloadReader structs(with_struct, payload, kPointer64);
  ASSERT_FALSE(structs.Extent(L"n").has_value());
  EXPECT_EQ(structs.Extent(L"n").error().code(), kErrorNotSupported);
  const native::EtwLayout unknown{{Field(L"x", kUnknownType)}};
  ASSERT_FALSE(PayloadReader(unknown, payload, kPointer64).Extent(L"x").has_value());
  EXPECT_EQ(PayloadReader(unknown, payload, kPointer64).Extent(L"x").error().code(),
            kErrorNotSupported);
}

TEST(PayloadReaderTest, ALengthFromALaterOrNonIntegerFieldIsInvalid) {
  native::EtwField later = Field(L"data", in::kBinary);
  later.length_from = 1;
  const std::vector<std::byte> payload = Filled(16);
  const native::EtwLayout forward{{later, Field(L"length", in::kUInt8)}};
  ASSERT_FALSE(PayloadReader(forward, payload, kPointer64).Extent(L"data").has_value());
  native::EtwField from_guid = Field(L"data", in::kBinary);
  from_guid.length_from = 0;
  const native::EtwLayout guid{{Field(L"id", in::kGuid), from_guid}};
  const Result<FieldExtent> extent = PayloadReader(guid, payload, kPointer64).Extent(L"data");
  ASSERT_FALSE(extent.has_value());
  EXPECT_EQ(extent.error().code(), kErrorInvalidData);
}

TEST(PayloadReaderTest, UnknownNamesAndWrongSizesAreRefused) {
  const native::EtwLayout layout{{Field(L"port", in::kUInt16)}};
  const std::vector<std::byte> payload = Filled(2);
  const PayloadReader reader(layout, payload, kPointer64);
  ASSERT_FALSE(reader.Extent(L"other").has_value());
  EXPECT_EQ(reader.Extent(L"other").error().code(), kErrorNotFound);
  ASSERT_FALSE(reader.UInt32(L"port").has_value());
  EXPECT_EQ(reader.UInt32(L"port").error().code(), kErrorInvalidData);
}

TEST(PayloadReaderTest, AnIntegerReadsLittleEndian) {
  const native::EtwLayout layout{{Field(L"n", in::kUInt32)}};
  const std::vector<std::byte> payload = Bytes({0x78, 0x56, 0x34, 0x12});
  EXPECT_EQ(PayloadReader(layout, payload, kPointer64).UInt32(L"n"), 0x12345678U);
}

}  // namespace
}  // namespace qi::etw
