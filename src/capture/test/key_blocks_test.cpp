// What KeyBlocks and the key names retain for one key object address used over and over.

#include "key_blocks.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "key_evidence.h"
#include "merge_rig.h"
#include "qi/capture/event.h"

namespace qi::capture {
namespace {

using test::Rec;
using test::RegistryOp;
using test::Row;

constexpr std::int64_t kSecond = 1'000'000;
constexpr std::uint64_t kKeyObject = 0xFFFF'B000'0000'1000;
constexpr std::uint64_t kBlock = 0xFFFF'C000'0000'1000;
constexpr const wchar_t* kName = L"\\REGISTRY\\MACHINE\\MOCK";

[[nodiscard]] Rec OnKey(Operation operation, std::int64_t time, std::wstring name = {}) {
  Rec made = RegistryOp(operation, time, {.object = kKeyObject});
  made.name = std::move(name);
  return made;
}

// The times of one address from each open and close to the next.
TEST(KeyBlocksRetainedTest, EveryTimeAKeysAddressIsUsedAgainCountsUntilItPassed) {
  constexpr int kPairs = 2000;
  constexpr std::int64_t kApart = 5;
  constexpr std::int64_t kBegin = 10 * kSecond;
  constexpr std::size_t kLeast = std::size_t{2} * kPairs * sizeof(detail::KeyEvidence);
  detail::MergeOptions options;
  options.frequency = kSecond;
  test::MergeRig rig(options);
  Rec created = test::Make(Operation::kKcbName, Source::kKernelRegistry, 1);
  created.record.object = kBlock;
  created.name = kName;
  rig.Add(created);
  std::int64_t time = kBegin;
  for (int pair = 0; pair < kPairs; ++pair, time += kApart) {
    rig.Add(OnKey(Operation::kRegOpenKey, time, kName));
    rig.Add(OnKey(Operation::kRegCloseKey, time + 1));
  }
  const std::size_t held = rig.merger().RetainedBytes().names;
  EXPECT_GT(held, kLeast);
  const std::vector<Row> rows = rig.Finish();
  EXPECT_EQ(rows.size(), std::size_t{2} * kPairs);
  EXPECT_TRUE(std::ranges::all_of(rows, [](const Row& row) { return row.path == kName; }));
  EXPECT_LT(rig.merger().RetainedBytes().names, held - kLeast);
}

}  // namespace
}  // namespace qi::capture
