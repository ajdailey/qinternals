#include "qi/startup/usage.h"

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

namespace qi::startup {
namespace {

TEST(UsageTest, PrintsTheRefusalThenTheUsageLine) {
  EXPECT_EQ(UsageLines(std::nullopt), std::vector<std::wstring>{L"usage: test"});
  EXPECT_EQ(UsageLines(
                log::UsageError{.problem = log::UsageProblem::kUnknownArgument, .argument = L"-x"}),
            (std::vector<std::wstring>{L"test: unknown argument -x", L"usage: test"}));
  EXPECT_EQ(UsageLines(log::UsageError{.problem = log::UsageProblem::kMissingLevel}),
            (std::vector<std::wstring>{L"test: -d needs a level", L"usage: test"}));
  EXPECT_EQ(
      UsageLines(log::UsageError{.problem = log::UsageProblem::kUnknownLevel, .argument = L"loud"}),
      (std::vector<std::wstring>{L"test: unknown level loud", L"usage: test"}));
  EXPECT_EQ(
      UsageLines(log::UsageError{.problem = log::UsageProblem::kMissingValue, .argument = L"-p"}),
      (std::vector<std::wstring>{L"test: -p needs a value", L"usage: test"}));
  EXPECT_EQ(
      UsageLines(log::UsageError{.problem = log::UsageProblem::kNotCsv, .argument = L"a.qic"}),
      (std::vector<std::wstring>{L"test: a.qic is not .csv", L"usage: test"}));
  EXPECT_EQ(
      UsageLines(log::UsageError{.problem = log::UsageProblem::kBadSeconds, .argument = L"0"}),
      (std::vector<std::wstring>{L"test: 0 is not seconds", L"usage: test"}));
  EXPECT_EQ(
      UsageLines(log::UsageError{.problem = log::UsageProblem::kNotOutput, .argument = L"a.txt"}),
      (std::vector<std::wstring>{L"test: a.txt is no output", L"usage: test"}));
  EXPECT_EQ(
      UsageLines(log::UsageError{.problem = log::UsageProblem::kNotQic, .argument = L"a.csv"}),
      (std::vector<std::wstring>{L"test: a.csv is not .qic", L"usage: test"}));
  EXPECT_EQ(UsageLines(log::UsageError{.problem = log::UsageProblem::kNotWithLoad,
                                       .argument = L"--costly"}),
            (std::vector<std::wstring>{L"test: --costly is no load option", L"usage: test"}));
}

}  // namespace
}  // namespace qi::startup
