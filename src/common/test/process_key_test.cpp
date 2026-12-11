#include "qi/common/process_key.h"

#include <gtest/gtest.h>

#include <functional>
#include <unordered_set>
#include <vector>

namespace qi {
namespace {

// The keys are in a vector so each assertion compares values read at run time.
TEST(ProcessKeyTest, OrdersByPidThenCreateTime) {
  const std::vector<ProcessKey> keys{{.pid = 4, .create_time = 900},
                                     {.pid = 8, .create_time = 100},
                                     {.pid = 8, .create_time = 200},
                                     {.pid = 8, .create_time = 100}};
  EXPECT_LT(keys.at(0), keys.at(1));
  EXPECT_LT(keys.at(1), keys.at(2));
  EXPECT_EQ(keys.at(1), keys.at(3));
}

TEST(ProcessKeyTest, ReusedPidIsADifferentKey) {
  const ProcessKey first{.pid = 1234, .create_time = 100};
  const ProcessKey reused{.pid = 1234, .create_time = 200};
  EXPECT_NE(first, reused);

  std::unordered_set<ProcessKey> keys{first, reused};
  EXPECT_EQ(keys.size(), 2U);
  EXPECT_TRUE(keys.contains(first));
  EXPECT_TRUE(keys.contains(reused));
}

TEST(ProcessKeyTest, HashDependsOnCreateTime) {
  const std::hash<ProcessKey> hash{};
  EXPECT_NE(hash(ProcessKey{.pid = 8, .create_time = 100}),
            hash(ProcessKey{.pid = 8, .create_time = 200}));
}

}  // namespace
}  // namespace qi
