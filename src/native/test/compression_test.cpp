// Compressor and Decompressor: a round trip, an output without room, and damaged input.

#include "qi/native/compression.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/sha256.h"

namespace qi::native {
namespace {

constexpr std::size_t kSize = std::size_t{1} << 20;
constexpr std::uint32_t kErrorBadCompressionBuffer = 559;

// Bytes that repeat every 251.
[[nodiscard]] std::vector<std::byte> Repeating(std::size_t size) {
  constexpr std::size_t kPeriod = 251;
  std::vector<std::byte> bytes(size);
  for (std::size_t i = 0; i < size; ++i) {
    bytes.at(i) = static_cast<std::byte>(i % kPeriod);
  }
  return bytes;
}

// SHA-256 output: nothing to compress.
[[nodiscard]] std::vector<std::byte> Noise(std::size_t size) {
  std::vector<std::byte> bytes;
  Sha256Digest digest{};
  while (bytes.size() < size) {
    const Result<Sha256Digest> next = DigestOf(digest);
    EXPECT_TRUE(next.has_value());
    digest = next.value_or(Sha256Digest{});
    bytes.insert(bytes.end(), digest.begin(), digest.end());
  }
  bytes.resize(size);
  return bytes;
}

class CompressionTest : public ::testing::Test {
 public:
  void SetUp() override {
    ASSERT_TRUE(compressor_.has_value()) << compressor_.error().ToString();
    ASSERT_TRUE(decompressor_.has_value()) << decompressor_.error().ToString();
  }
  // `bytes` compressed; empty when they do not shrink.
  [[nodiscard]] std::vector<std::byte> Compressed(const std::vector<std::byte>& bytes) const {
    std::vector<std::byte> to(bytes.size());
    const Result<std::optional<std::size_t>> size = compressor_->Compress(bytes, to);
    EXPECT_TRUE(size.has_value()) << size.error().ToString();
    to.resize(size ? size->value_or(0) : 0);
    return to;
  }

  Result<Compressor> compressor_ = Compressor::Create();
  Result<Decompressor> decompressor_ = Decompressor::Create();
};

TEST_F(CompressionTest, WhatIsCompressedComesBackFromTheSameHandles) {
  for (const std::size_t size : {kSize, std::size_t{70'000}, kSize}) {
    const std::vector<std::byte> bytes = Repeating(size);
    const std::vector<std::byte> small = Compressed(bytes);
    ASSERT_FALSE(small.empty());
    EXPECT_LT(small.size(), size / 2);
    std::vector<std::byte> back(size);
    const Result<void> done = decompressor_->Decompress(small, back);
    ASSERT_TRUE(done.has_value()) << done.error().ToString();
    EXPECT_EQ(back, bytes);
  }
}

TEST_F(CompressionTest, AnOutputWithoutRoomIsNoError) {
  EXPECT_TRUE(Compressed(Noise(kSize)).empty());
  EXPECT_TRUE(Compressed({std::byte{1}}).empty());
}

TEST_F(CompressionTest, AnotherSizeThanTheContentIsRefused) {
  const std::vector<std::byte> small = Compressed(Repeating(kSize));
  for (const std::size_t size : {kSize - 1, kSize + 1, std::size_t{1}}) {
    std::vector<std::byte> back(size);
    const Result<void> done = decompressor_->Decompress(small, back);
    ASSERT_FALSE(done.has_value()) << size;
    EXPECT_EQ(done.error().code(), kErrorBadCompressionBuffer) << done.error().ToString();
  }
  std::vector<std::byte> back(1);
  EXPECT_FALSE(decompressor_->Decompress({}, back).has_value());
}

// Damage can pass without an error, but never writes outside the output.
TEST_F(CompressionTest, DamagedInputStaysInsideTheOutput) {
  constexpr std::size_t kRoom = 64;
  constexpr std::byte kMark{0xA5};
  constexpr std::byte kAllBits{0xFF};
  constexpr std::size_t kPlaces = 97;
  const std::vector<std::byte> small = Compressed(Repeating(kSize));
  ASSERT_FALSE(small.empty());
  for (std::size_t at = 0; at < small.size(); at += 1 + (small.size() / kPlaces)) {
    std::vector<std::byte> damaged = small;
    damaged.at(at) ^= kAllBits;
    std::vector<std::byte> back(kSize + kRoom, kMark);
    const Result<void> done = decompressor_->Decompress(damaged, std::span(back).first(kSize));
    EXPECT_TRUE(done.has_value() || done.error().code() != 0);
    EXPECT_TRUE(std::ranges::all_of(std::span(back).last(kRoom),
                                    [](std::byte value) { return value == kMark; }));
  }
}

}  // namespace
}  // namespace qi::native
