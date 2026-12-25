#include "key_evidence.h"

#include <gtest/gtest.h>

#include <cstdint>

namespace qi::capture::detail {
namespace {

constexpr KeyEvidence::Block kFirst{.address = 0xA000, .time = 1};
constexpr KeyEvidence::Block kSecond{.address = 0xB000, .time = 2};

[[nodiscard]] std::uint64_t AddressOf(const KeyEvidence& evidence) {
  return evidence.Certain() ? evidence.Certain()->address : 0;
}

TEST(KeyEvidenceTest, OneOpenIsEnoughAndOfOtherOperationsTwoThatAgree) {
  KeyEvidence open;
  open.Add(true, kFirst);
  EXPECT_EQ(AddressOf(open), kFirst.address);
  KeyEvidence others;
  others.Add(false, kFirst);
  EXPECT_EQ(AddressOf(others), 0U);
  EXPECT_FALSE(others.TwoBlocks());
  others.Add(false, {.address = kFirst.address, .time = 2});
  EXPECT_EQ(AddressOf(others), kFirst.address);
}

TEST(KeyEvidenceTest, TwoBlocksGiveNoneAndNoLaterOperationDecides) {
  for (const bool open : {false, true}) {
    KeyEvidence evidence;
    evidence.Add(open, kFirst);
    evidence.Add(open, kFirst);
    evidence.Add(open, kSecond);
    evidence.Add(open, kFirst);
    EXPECT_EQ(AddressOf(evidence), 0U);
    EXPECT_TRUE(evidence.TwoBlocks());
  }
}

TEST(KeyEvidenceTest, BesideAnOpenOtherOperationsDoNotCount) {
  KeyEvidence evidence;
  evidence.Add(false, kSecond);
  evidence.Add(false, kSecond);
  evidence.Add(true, kFirst);
  EXPECT_EQ(AddressOf(evidence), kFirst.address);
  EXPECT_FALSE(evidence.TwoBlocks());
}

}  // namespace
}  // namespace qi::capture::detail
