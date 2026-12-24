#include "qi/log/command_line.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The cmdline fuzz target's harness, compiled into this test.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace qi::log {
namespace {

using Arguments = std::vector<std::wstring_view>;

TEST(CommandLineTest, ParsesTheOptionsOfQi) {
  const auto parsed =
      ParseCommandLine(Arguments{L"-d", L"debug", L"-l", L"--version"}, Program::kQi);
  ASSERT_TRUE(parsed);
  EXPECT_EQ(parsed->debug_level, LogLevel::kDebug);
  EXPECT_TRUE(parsed->log_file);
  EXPECT_TRUE(parsed->version);

  const auto empty = ParseCommandLine(Arguments{}, Program::kQi);
  ASSERT_TRUE(empty);
  EXPECT_FALSE(empty->debug_level);
  EXPECT_FALSE(empty->log_file);
  EXPECT_FALSE(empty->version);
}

TEST(CommandLineTest, TheLastLevelGivenWins) {
  const auto parsed = ParseCommandLine(Arguments{L"-d", L"error", L"-d", L"trace"}, Program::kQi);
  ASSERT_TRUE(parsed);
  EXPECT_EQ(parsed->debug_level, LogLevel::kTrace);
}

TEST(CommandLineTest, QinternalsRefusesVersion) {
  const auto parsed = ParseCommandLine(Arguments{L"-l", L"--version"}, Program::kQinternals);
  ASSERT_FALSE(parsed);
  EXPECT_EQ(parsed.error().problem, UsageProblem::kUnknownArgument);
  EXPECT_EQ(parsed.error().argument, L"--version");
}

TEST(CommandLineTest, QinternalsTakesTheRestartEvent) {
  const auto parsed =
      ParseCommandLine(Arguments{L"-l", L"--restart-event", L"mockname"}, Program::kQinternals);
  ASSERT_TRUE(parsed);
  EXPECT_EQ(parsed->restart_event, L"mockname");
  EXPECT_FALSE(ParseCommandLine(Arguments{L"--restart-event"}, Program::kQinternals));
  EXPECT_FALSE(ParseCommandLine(Arguments{L"--restart-event", L"mockname"}, Program::kQi));
}

TEST(CommandLineTest, JoinedArgumentsQuoteWhatNeedsIt) {
  const auto joined = [](std::vector<std::wstring> arguments) { return JoinArguments(arguments); };
  EXPECT_EQ(joined({}), L"");
  EXPECT_EQ(joined({L"-d", L"debug"}), L"-d debug");
  EXPECT_EQ(joined({L"", L"a b"}), LR"("" "a b")");
  EXPECT_EQ(joined({LR"(C:\mock\)", LR"(C:\mock dir\)"}), LR"(C:\mock\ "C:\mock dir\\")");
  EXPECT_EQ(joined({LR"(a"b)", LR"(a\"b)"}), LR"("a\"b" "a\\\"b")");
}

TEST(CommandLineTest, RefusesUnknownArgumentsAndLevels) {
  const auto unknown = ParseCommandLine(Arguments{L"-x"}, Program::kQi);
  ASSERT_FALSE(unknown);
  EXPECT_EQ(unknown.error().problem, UsageProblem::kUnknownArgument);
  EXPECT_EQ(unknown.error().argument, L"-x");

  const auto positional = ParseCommandLine(Arguments{L"file.txt"}, Program::kQinternals);
  ASSERT_FALSE(positional);
  EXPECT_EQ(positional.error().problem, UsageProblem::kUnknownArgument);

  const auto missing = ParseCommandLine(Arguments{L"-l", L"-d"}, Program::kQi);
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error().problem, UsageProblem::kMissingLevel);
  EXPECT_TRUE(missing.error().argument.empty());

  const auto level = ParseCommandLine(Arguments{L"-d", L"-l"}, Program::kQi);
  ASSERT_FALSE(level);
  EXPECT_EQ(level.error().problem, UsageProblem::kUnknownLevel);
  EXPECT_EQ(level.error().argument, L"-l");
}

TEST(CommandLineTest, ParsesTheHandlesCommand) {
  const auto parsed =
      ParseCommandLine(Arguments{L"-d", L"info", L"handles", L"-p", L"explorer", L"-t", L"File",
                                 L"-r", L"-a", L"-n", L"-v", L"System32", L"-l"},
                       Program::kQi);
  ASSERT_TRUE(parsed);
  EXPECT_EQ(parsed->debug_level, LogLevel::kInfo);
  EXPECT_TRUE(parsed->log_file);
  EXPECT_FALSE(parsed->version);
  EXPECT_EQ(parsed->handles, (HandlesArguments{.pattern = L"System32",
                                               .regex = true,
                                               .process = L"explorer",
                                               .type = L"File",
                                               .unnamed = true,
                                               .nt_paths = true,
                                               .csv = true}));
  const auto dashed = ParseCommandLine(Arguments{L"handles", L"--", L"-mock"}, Program::kQi);
  ASSERT_TRUE(dashed);
  EXPECT_EQ(dashed->handles.value_or(HandlesArguments{}).pattern, L"-mock");
  const auto bare = ParseCommandLine(Arguments{L"handles"}, Program::kQi);
  ASSERT_TRUE(bare);
  EXPECT_EQ(bare->handles, HandlesArguments{});
}

TEST(CommandLineTest, RefusesWhatTheHandlesCommandDoesNotTake) {
  const auto refused = [](Arguments arguments, Program program) {
    const auto parsed = ParseCommandLine(arguments, program);
    return parsed ? UsageError{} : parsed.error();
  };
  EXPECT_EQ(refused({L"handles", L"--"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kMissingValue, .argument = L"--"}));
  EXPECT_EQ(refused({L"handles", L"-p"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kMissingValue, .argument = L"-p"}));
  EXPECT_EQ(refused({L"handles", L"a", L"b"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"b"}));
  EXPECT_EQ(refused({L"handles", L"-x"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"-x"}));
  EXPECT_EQ(refused({L"handles", L"--version"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"--version"}));
  EXPECT_EQ(refused({L"--version", L"handles"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"handles"}));
  EXPECT_EQ(refused({L"-p", L"4", L"handles"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"-p"}));
  EXPECT_EQ(refused({L"handles"}, Program::kQinternals),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"handles"}));
}

TEST(CommandLineTest, ParsesTheModulesCommand) {
  const auto parsed = ParseCommandLine(
      Arguments{L"modules", L"-p", L"explorer", L"-r", L"-n", L"-v", L"-d", L"info", L"mock.dll"},
      Program::kQi);
  ASSERT_TRUE(parsed);
  EXPECT_FALSE(parsed->handles.has_value());
  EXPECT_EQ(parsed->debug_level, LogLevel::kInfo);
  EXPECT_EQ(parsed->modules, (ModulesArguments{.pattern = L"mock.dll",
                                               .regex = true,
                                               .process = L"explorer",
                                               .nt_paths = true,
                                               .csv = true}));
  const auto dashed = ParseCommandLine(Arguments{L"modules", L"--", L"-mock"}, Program::kQi);
  ASSERT_TRUE(dashed);
  EXPECT_EQ(dashed->modules.value_or(ModulesArguments{}).pattern, L"-mock");
}

TEST(CommandLineTest, TheUnverifiedOptionReadsTheSignatures) {
  const auto modules = [](const Arguments& arguments) {
    return ParseCommandLine(arguments, Program::kQi)
        .value_or(CommandLine{})
        .modules.value_or(ModulesArguments{});
  };
  EXPECT_EQ(modules({L"modules", L"-s"}), (ModulesArguments{.signatures = true}));
  EXPECT_EQ(modules({L"modules", L"-u"}),
            (ModulesArguments{.signatures = true, .unverified = true}));
  EXPECT_EQ(modules({L"modules", L"-s", L"-c"}),
            (ModulesArguments{.signatures = true, .cache_only = true}));
  EXPECT_EQ(modules({L"modules", L"-c"}), ModulesArguments{.cache_only = true});
}

TEST(CommandLineTest, RefusesWhatTheModulesCommandDoesNotTake) {
  const auto refused = [](Arguments arguments, Program program) {
    const auto parsed = ParseCommandLine(arguments, program);
    return parsed ? UsageError{} : parsed.error();
  };
  EXPECT_EQ(refused({L"modules", L"-p"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kMissingValue, .argument = L"-p"}));
  EXPECT_EQ(refused({L"modules", L"-t", L"File"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"-t"}));
  EXPECT_EQ(refused({L"modules", L"a", L"b"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"b"}));
  EXPECT_EQ(refused({L"modules", L"-a"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"-a"}));
  EXPECT_EQ(refused({L"--version", L"modules"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"modules"}));
  EXPECT_EQ(refused({L"modules"}, Program::kQinternals),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"modules"}));
}

TEST(CommandLineTest, ParsesTheNetworkCommand) {
  const auto parsed = ParseCommandLine(
      Arguments{L"network", L"-p", L"mock.exe", L"-n", L"-v", L"-d", L"info"}, Program::kQi);
  ASSERT_TRUE(parsed);
  EXPECT_FALSE(parsed->handles.has_value());
  EXPECT_FALSE(parsed->modules.has_value());
  EXPECT_EQ(parsed->debug_level, LogLevel::kInfo);
  EXPECT_EQ(parsed->network,
            (NetworkArguments{.process = L"mock.exe", .numeric = true, .csv = true}));
  const auto bare = ParseCommandLine(Arguments{L"network"}, Program::kQi);
  ASSERT_TRUE(bare);
  EXPECT_EQ(bare->network, NetworkArguments{});
}

TEST(CommandLineTest, RefusesWhatTheNetworkCommandDoesNotTake) {
  const auto refused = [](Arguments arguments, Program program) {
    const auto parsed = ParseCommandLine(arguments, program);
    return parsed ? UsageError{} : parsed.error();
  };
  EXPECT_EQ(refused({L"network", L"-p"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kMissingValue, .argument = L"-p"}));
  EXPECT_EQ(refused({L"network", L"mock"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"mock"}));
  EXPECT_EQ(refused({L"network", L"-r"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"-r"}));
  EXPECT_EQ(refused({L"network", L"modules"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"modules"}));
  EXPECT_EQ(refused({L"--version", L"network"}, Program::kQi),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"network"}));
  EXPECT_EQ(refused({L"network"}, Program::kQinternals),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"network"}));
}

TEST(CommandLineTest, ParsesTheCaptureCommand) {
  const auto parsed =
      ParseCommandLine(Arguments{L"capture", L"-o", L"C:\\mock\\a.CSV", L"--seconds", L"4294967295",
                                 L"--costly", L"--no-stacks", L"-d", L"info", L"-l"},
                       Program::kQi);
  ASSERT_TRUE(parsed);
  EXPECT_FALSE(parsed->network.has_value());
  EXPECT_EQ(parsed->debug_level, LogLevel::kInfo);
  EXPECT_TRUE(parsed->log_file);
  EXPECT_EQ(parsed->capture, (CaptureArguments{.output = L"C:\\mock\\a.CSV",
                                               .seconds = 4'294'967'295,
                                               .costly = true,
                                               .no_stacks = true}));
  const auto bare = ParseCommandLine(Arguments{L"capture"}, Program::kQi);
  ASSERT_TRUE(bare);
  EXPECT_EQ(bare->capture, CaptureArguments{});
  const auto file =
      ParseCommandLine(Arguments{L"capture", L"-o", L"mock.Qic", L"--seconds", L"1"}, Program::kQi);
  ASSERT_TRUE(file);
  EXPECT_EQ(file->capture, (CaptureArguments{.output = L"mock.Qic", .seconds = 1}));
}

TEST(CommandLineTest, ParsesTheLoadOfACapture) {
  for (const Arguments& arguments :
       {Arguments{L"capture", L"--load", L"a.QIC", L"-o", L"b.csv", L"-l"},
        Arguments{L"capture", L"-o", L"b.csv", L"-l", L"--load", L"a.QIC"}}) {
    const auto parsed = ParseCommandLine(arguments, Program::kQi);
    ASSERT_TRUE(parsed);
    EXPECT_TRUE(parsed->log_file);
    EXPECT_EQ(parsed->capture, (CaptureArguments{.output = L"b.csv", .load = L"a.QIC"}));
  }
  const auto refused = [](const Arguments& arguments) {
    const auto parsed = ParseCommandLine(arguments, Program::kQi);
    return parsed ? UsageError{} : parsed.error();
  };
  for (const wchar_t* path : {L"mock.csv", L"mock", L".qic", L""}) {
    EXPECT_EQ(refused({L"capture", L"--load", path}),
              (UsageError{.problem = UsageProblem::kNotQic, .argument = path}));
  }
  for (const wchar_t* option : {L"--costly", L"--no-stacks"}) {
    const UsageError want{.problem = UsageProblem::kNotWithLoad, .argument = option};
    EXPECT_EQ(refused({L"capture", L"--load", L"a.qic", option}), want);
    EXPECT_EQ(refused({L"capture", option, L"--load", L"a.qic"}), want);
  }
  EXPECT_EQ(refused({L"capture", L"--seconds", L"2", L"--load", L"a.qic"}),
            (UsageError{.problem = UsageProblem::kNotWithLoad, .argument = L"--seconds"}));
  EXPECT_EQ(refused({L"capture", L"-o", L"b.qic", L"--load", L"a.qic"}),
            (UsageError{.problem = UsageProblem::kNotCsv, .argument = L"b.qic"}));
}

TEST(CommandLineTest, RefusesWhatTheCaptureCommandDoesNotTake) {
  const auto refused = [](Arguments arguments, Program program = Program::kQi) {
    const auto parsed = ParseCommandLine(arguments, program);
    return parsed ? UsageError{} : parsed.error();
  };
  for (const wchar_t* option : {L"-o", L"--seconds", L"--load"}) {
    EXPECT_EQ(refused({L"capture", option}),
              (UsageError{.problem = UsageProblem::kMissingValue, .argument = option}));
  }
  for (const wchar_t* path :
       {L"mock.txt", L"mock", L".csv", L".qic", L"mock.csv.", L"mockcsv", L""}) {
    EXPECT_EQ(refused({L"capture", L"-o", path}),
              (UsageError{.problem = UsageProblem::kNotOutput, .argument = path}));
  }
  for (const wchar_t* seconds :
       {L"0", L"-1", L"+1", L"1.5", L"1s", L" 1", L"", L"4294967296", L"99999999999999999999999"}) {
    EXPECT_EQ(refused({L"capture", L"--seconds", seconds}),
              (UsageError{.problem = UsageProblem::kBadSeconds, .argument = seconds}));
  }
  for (const wchar_t* argument : {L"mock.csv", L"-v", L"--Load", L"--version", L"capture"}) {
    EXPECT_EQ(refused({L"capture", argument}),
              (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = argument}));
  }
  EXPECT_EQ(refused({L"--version", L"capture"}),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"capture"}));
  EXPECT_EQ(refused({L"capture"}, Program::kQinternals),
            (UsageError{.problem = UsageProblem::kUnknownArgument, .argument = L"capture"}));
}

// Each seed of the cmdline fuzz target, run through the harness, and its outcome for qi.exe.
TEST(CommandLineTest, ReplaysTheFuzzCorpus) {
  using Outcome = std::optional<UsageProblem>;  // nullopt: parses.
  const std::map<std::wstring, Outcome> expected = {
      {L"all.bin", std::nullopt},
      {L"capture.bin", std::nullopt},
      {L"capture_bad_seconds.bin", UsageProblem::kBadSeconds},
      {L"capture_load.bin", std::nullopt},
      {L"capture_load_costly.bin", UsageProblem::kNotWithLoad},
      {L"capture_not_csv.bin", UsageProblem::kNotCsv},
      {L"capture_not_output.bin", UsageProblem::kNotOutput},
      {L"capture_not_qic.bin", UsageProblem::kNotQic},
      {L"debug.bin", std::nullopt},
      {L"file.bin", std::nullopt},
      {L"handles.bin", std::nullopt},
      {L"handles_missing_value.bin", UsageProblem::kMissingValue},
      {L"missing_level.bin", UsageProblem::kMissingLevel},
      {L"modules.bin", std::nullopt},
      {L"modules_missing_value.bin", UsageProblem::kMissingValue},
      {L"modules_signatures.bin", std::nullopt},
      {L"network.bin", std::nullopt},
      {L"network_csv.bin", std::nullopt},
      {L"network_missing_value.bin", UsageProblem::kMissingValue},
      {L"network_numeric.bin", std::nullopt},
      {L"unknown.bin", UsageProblem::kUnknownArgument},
      {L"unknown_level.bin", UsageProblem::kUnknownLevel},
      {L"version.bin", std::nullopt},
  };
  std::size_t seeds = 0;
  for (const auto& entry : std::filesystem::directory_iterator(QI_CMDLINE_CORPUS)) {
    std::ifstream file(entry.path(), std::ios::binary);
    const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                  std::istreambuf_iterator<char>());
    std::vector<std::uint8_t> bytes(chars.size());
    std::ranges::transform(chars, bytes.begin(),
                           [](char c) { return static_cast<std::uint8_t>(c); });
    EXPECT_EQ(LLVMFuzzerTestOneInput(bytes.data(), bytes.size()), 0) << entry.path();
    const auto found = expected.find(entry.path().filename().wstring());
    ASSERT_NE(found, expected.end()) << "a seed without an expected outcome: " << entry.path();
    // UTF-16LE, NUL-separated, as the harness reads it; wchar_t is UTF-16LE on Windows.
    std::wstring text(bytes.size() / sizeof(wchar_t), L'\0');
    std::memcpy(text.data(), bytes.data(), text.size() * sizeof(wchar_t));
    Arguments arguments;
    std::wstring_view rest = text;
    while (!rest.empty()) {
      const std::size_t end = rest.find(L'\0');
      arguments.push_back(rest.substr(0, end));
      rest = end == std::wstring_view::npos ? std::wstring_view() : rest.substr(end + 1);
    }
    const auto parsed = ParseCommandLine(arguments, Program::kQi);
    if (found->second) {
      ASSERT_FALSE(parsed) << entry.path();
      EXPECT_EQ(parsed.error().problem, *found->second) << entry.path();
    } else {
      EXPECT_TRUE(parsed) << entry.path();
    }
    ++seeds;
  }
  EXPECT_EQ(seeds, expected.size());
}

}  // namespace
}  // namespace qi::log
