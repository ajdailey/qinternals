#include "nt/query_buffer.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "nt/ntdll.h"
#include "qi/common/error.h"

namespace qi::native::nt {
namespace {

constexpr std::uint32_t kMockValue = 0x12345678;
constexpr std::size_t kSmall = 16;
constexpr std::size_t kNeeded = 100;
constexpr std::size_t kLargeStart = std::size_t{16} << 20U;
constexpr std::size_t kNearTheCap = std::size_t{60} << 20U;  // An eighth more passes the cap.
constexpr std::size_t kHeaderChars = sizeof(UNICODE_STRING) / sizeof(wchar_t);
constexpr NTSTATUS kAccessDenied = std::bit_cast<NTSTATUS>(0xC0000022U);

TEST(QueryBufferTest, ReadAtChecksBounds) {
  std::vector<std::byte> bytes(sizeof(std::uint32_t) + 1);
  std::memcpy(std::span(bytes).subspan(1).data(), &kMockValue, sizeof(kMockValue));
  EXPECT_EQ(ReadAt<std::uint32_t>(bytes, 1), kMockValue);
  EXPECT_FALSE(ReadAt<std::uint32_t>(bytes, 2).has_value());
  EXPECT_FALSE(ReadAt<std::uint32_t>(bytes, bytes.size() + 1).has_value());
}

TEST(QueryBufferTest, ReadTextRejectsOddAndOverlongLengths) {
  const std::wstring text = L"mock";
  std::vector<std::byte> bytes(text.size() * sizeof(wchar_t));
  std::memcpy(bytes.data(), text.data(), bytes.size());
  EXPECT_EQ(ReadText(bytes, 0, bytes.size()), text);
  EXPECT_FALSE(ReadText(bytes, 0, bytes.size() - 1).has_value());
  EXPECT_FALSE(ReadText(bytes, sizeof(wchar_t), bytes.size()).has_value());
}

TEST(QueryBufferTest, StringInBufferNeedsItsTextInsideTheBuffer) {
  const std::wstring text = L"\\REGISTRY\\MACHINE\\MOCK";
  const std::size_t text_bytes = text.size() * sizeof(wchar_t);
  // A query buffer: a placeholder for the UNICODE_STRING, then the text it points to.
  std::wstring storage = std::wstring(kHeaderChars, L'\0') + text;
  const std::span<const std::byte> bytes = std::as_bytes(std::span(storage));
  UNICODE_STRING inside{.Length = static_cast<USHORT>(text_bytes),
                        .MaximumLength = static_cast<USHORT>(text_bytes),
                        .Buffer = &storage.at(kHeaderChars)};
  EXPECT_EQ(StringInBuffer(bytes, inside), text);

  UNICODE_STRING overlong = inside;
  overlong.Length = static_cast<USHORT>(text_bytes + sizeof(wchar_t));
  EXPECT_FALSE(StringInBuffer(bytes, overlong).has_value());

  std::wstring elsewhere = text;
  UNICODE_STRING outside = inside;
  outside.Buffer = elsewhere.data();
  EXPECT_FALSE(StringInBuffer(bytes, outside).has_value());
}

TEST(QueryBufferTest, QueryGrowingGrowsPastTheNeededSize) {
  int calls = 0;
  const Result<std::vector<std::byte>> buffer =
      QueryGrowing(kSmall, L"mock query", [&calls](void* /*data*/, std::size_t size) {
        ++calls;
        return size < kNeeded ? QueryStatus{.status = kStatusInfoLengthMismatch, .needed = kNeeded}
                              : QueryStatus{.status = 0, .needed = kNeeded};
      });
  ASSERT_TRUE(buffer.has_value());
  EXPECT_EQ(buffer->size(), kNeeded + (kNeeded / 8));
  EXPECT_EQ(calls, 2);
}

TEST(QueryBufferTest, QueryGrowingStartsAtOneByte) {
  const Result<std::vector<std::byte>> buffer =
      QueryGrowing(0, L"mock query", [](void* /*data*/, std::size_t size) {
        return size < sizeof(std::uint32_t)
                   ? QueryStatus{.status = kStatusBufferTooSmall, .needed = 0}
                   : QueryStatus{.status = 0, .needed = 0};
      });
  ASSERT_TRUE(buffer.has_value());
  EXPECT_EQ(buffer->size(), sizeof(std::uint32_t));  // 1, 2, 4.
}

TEST(QueryBufferTest, QueryGrowingDoublesWithoutANeededSize) {
  const Result<std::vector<std::byte>> buffer =
      QueryGrowing(kSmall, L"mock query", [](void* /*data*/, std::size_t size) {
        return size < kNeeded ? QueryStatus{.status = kStatusBufferOverflow, .needed = 0}
                              : QueryStatus{.status = 0, .needed = 0};
      });
  ASSERT_TRUE(buffer.has_value());
  EXPECT_EQ(buffer->size(), kSmall << 3U);  // Three doublings: 32, 64, 128.
}

TEST(QueryBufferTest, QueryGrowingStopsAtTheCap) {
  const Result<std::vector<std::byte>> buffer =
      QueryGrowing(kLargeStart, L"mock query", [](void* /*data*/, std::size_t /*size*/) {
        return QueryStatus{.status = kStatusInfoLengthMismatch, .needed = 0};
      });
  ASSERT_FALSE(buffer.has_value());
  EXPECT_EQ(buffer.error(), Error::NtStatus(kStatusInfoLengthMismatch, L"mock query"));
}

TEST(QueryBufferTest, QueryGrowingTakesANeededSizeNearTheCap) {
  const Result<std::vector<std::byte>> buffer =
      QueryGrowing(kSmall, L"mock query", [](void* /*data*/, std::size_t size) {
        return QueryStatus{.status = size < kNearTheCap ? kStatusInfoLengthMismatch : 0,
                           .needed = kNearTheCap};
      });
  ASSERT_TRUE(buffer.has_value());
  EXPECT_EQ(buffer->size(), kMaxQueryBuffer);
  // One byte past the cap fails.
  EXPECT_FALSE(QueryGrowing(kSmall, L"mock query", [](void* /*data*/, std::size_t /*size*/) {
    return QueryStatus{.status = kStatusInfoLengthMismatch, .needed = kMaxQueryBuffer + 1};
  }));
}

TEST(QueryBufferTest, ACallersLimitTakesTheDefaultsPlace) {
  const auto query = [](void* /*data*/, std::size_t size) {
    return QueryStatus{.status = size <= kMaxQueryBuffer ? kStatusInfoLengthMismatch : 0,
                       .needed = kMaxQueryBuffer + 1};
  };
  const Result<std::vector<std::byte>> buffer =
      QueryGrowing(kSmall, L"mock query", query, kMaxQueryBuffer + 1);
  ASSERT_TRUE(buffer.has_value());
  EXPECT_EQ(buffer->size(), kMaxQueryBuffer + 1);
  EXPECT_FALSE(QueryGrowing(kSmall, L"mock query", query, kMaxQueryBuffer));
}

TEST(QueryBufferTest, QueryGrowingReturnsOtherFailures) {
  const Result<std::vector<std::byte>> buffer =
      QueryGrowing(kSmall, L"mock query", [](void* /*data*/, std::size_t /*size*/) {
        return QueryStatus{.status = kAccessDenied, .needed = 0};
      });
  ASSERT_FALSE(buffer.has_value());
  EXPECT_EQ(buffer.error(), Error::NtStatus(kAccessDenied, L"mock query"));
}

}  // namespace
}  // namespace qi::native::nt
