#include "qi/settings/settings_file.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qi/settings/settings.h"

// The settings fuzz target's harness, compiled into this test.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace qi::settings {
namespace {

[[nodiscard]] std::span<const std::byte> Bytes(std::string_view text) {
  return std::as_bytes(std::span(text.data(), text.size()));
}

[[nodiscard]] SettingsProblem ProblemOf(std::string_view text) {
  const auto parsed = ParseSettings(Bytes(text));
  EXPECT_FALSE(parsed) << text;
  return parsed ? SettingsProblem::kMalformedLine : parsed.error().problem;
}

TEST(SettingsFileTest, RoundTripsValuesAndLists) {
  const std::vector<std::wstring> list = {L"a=b", L"\u00e9", L""};
  const Settings settings = Settings().WithLogFile(true).WithList(L"filter", list);
  const auto bytes = SerializeSettings(settings.values());
  ASSERT_TRUE(bytes);
  std::string text;
  for (const std::byte b : *bytes) {
    text.push_back(static_cast<char>(b));
  }
  EXPECT_EQ(text, "version=1\nfilter.0=a=b\nfilter.1=\xC3\xA9\nfilter.2=\nlog.file=true\n");
  const auto parsed = ParseSettings(*bytes);
  ASSERT_TRUE(parsed);
  const Settings read(*parsed);
  EXPECT_EQ(read, settings);
  EXPECT_TRUE(read.log_file());
  EXPECT_EQ(read.List(L"filter"), list);
  EXPECT_EQ(read.WithList(L"filter", {}).List(L"filter"), std::vector<std::wstring>{});
}

TEST(SettingsFileTest, AnEmptyFileAndAMissingVersionReadAsVersionOne) {
  const auto empty = ParseSettings({});
  ASSERT_TRUE(empty);
  EXPECT_TRUE(empty->empty());
  const auto parsed = ParseSettings(Bytes("log.file=true\n"));
  ASSERT_TRUE(parsed);
  EXPECT_TRUE(Settings(*parsed).log_file());
}

TEST(SettingsFileTest, DropsOneBomAndReadsCrlfCommentsAndBlankLines) {
  const auto parsed =
      ParseSettings(Bytes("\xEF\xBB\xBFversion=1\r\n# note\r\n\r\nlog.file=true\r\nk= v "));
  ASSERT_TRUE(parsed);
  EXPECT_EQ(parsed->size(), 2U);
  EXPECT_EQ(parsed->at(L"log.file"), L"true");
  EXPECT_EQ(parsed->at(L"k"), L" v ");
  // A second BOM is part of the first key.
  EXPECT_EQ(ProblemOf("\xEF\xBB\xBF\xEF\xBB\xBFk=v\n"), SettingsProblem::kMalformedLine);
}

TEST(SettingsFileTest, RefusesWhatItCannotReadBack) {
  EXPECT_EQ(ProblemOf("version=2\n"), SettingsProblem::kNewerVersion);
  EXPECT_EQ(ProblemOf("version=10\n"), SettingsProblem::kNewerVersion);
  EXPECT_EQ(ProblemOf("version=0\n"), SettingsProblem::kBadVersion);
  EXPECT_EQ(ProblemOf("version=x\n"), SettingsProblem::kBadVersion);
  EXPECT_EQ(ProblemOf("version=\n"), SettingsProblem::kBadVersion);
  EXPECT_EQ(ProblemOf("version=1\nversion=1\n"), SettingsProblem::kDuplicateKey);
  EXPECT_EQ(ProblemOf("a=1\na=2\n"), SettingsProblem::kDuplicateKey);
  EXPECT_EQ(ProblemOf("log.file\n"), SettingsProblem::kMalformedLine);
  EXPECT_EQ(ProblemOf("=v\n"), SettingsProblem::kMalformedLine);
  EXPECT_EQ(ProblemOf("bad key=1\n"), SettingsProblem::kMalformedLine);
  EXPECT_EQ(ProblemOf("k=a\rb\n"), SettingsProblem::kMalformedLine);
  EXPECT_EQ(ProblemOf("k=\xFF\n"), SettingsProblem::kNotUtf8);
  const auto line = ParseSettings(Bytes("a=1\n\nb\n"));
  ASSERT_FALSE(line);
  EXPECT_EQ(line.error().line, 3U);
}

TEST(SettingsFileTest, TheCapAppliesOnReadAndSave) {
  const std::string at_cap = "k=" + std::string(kSettingsFileCap - 2, 'v');
  EXPECT_TRUE(ParseSettings(Bytes(at_cap)));
  EXPECT_EQ(ProblemOf(at_cap + "v"), SettingsProblem::kTooLarge);

  const Settings large = Settings().WithValue(L"k", std::wstring(kSettingsFileCap, L'v'));
  const auto saved = SerializeSettings(large.values());
  ASSERT_FALSE(saved);
  EXPECT_EQ(saved.error().problem, SettingsProblem::kTooLarge);
}

TEST(SettingsFileTest, TheLimitOnKeysAppliesOnReadAndSave) {
  std::string text;
  for (std::size_t i = 0; i < kMostSettingsKeys; ++i) {
    text += "k" + std::to_string(i) + "=\n";
  }
  const auto most = ParseSettings(Bytes(text));
  ASSERT_TRUE(most);
  EXPECT_TRUE(SerializeSettings(*most));
  EXPECT_EQ(ProblemOf(text + "more=\n"), SettingsProblem::kTooManyKeys);
  EXPECT_EQ(ProblemOf(text + "k0=\n"), SettingsProblem::kDuplicateKey);

  const Settings more = Settings(*most).WithValue(L"more", L"");
  const auto saved = SerializeSettings(more.values());
  ASSERT_FALSE(saved);
  EXPECT_EQ(saved.error().problem, SettingsProblem::kTooManyKeys);
}

TEST(SettingsFileTest, SettingsRefuseKeysAndValuesTheFileCannotHold) {
  EXPECT_THROW(static_cast<void>(Settings().WithValue(L"a b", L"v")), std::invalid_argument);
  EXPECT_THROW(static_cast<void>(Settings().WithValue(L"version", L"2")), std::invalid_argument);
  EXPECT_THROW(static_cast<void>(Settings().WithValue(L"k", L"a\nb")), std::invalid_argument);
  EXPECT_FALSE(Settings().WithValue(kLogFileKey, L"yes").log_file());
}

TEST(SettingsFileTest, ThemeReadsItsThreeValuesAndDefaultsToSystem) {
  EXPECT_EQ(Settings().theme(), ThemeSetting::kSystem);
  for (const ThemeSetting theme :
       {ThemeSetting::kLight, ThemeSetting::kDark, ThemeSetting::kSystem}) {
    EXPECT_EQ(Settings().WithTheme(theme).theme(), theme);
  }
  EXPECT_EQ(Settings().WithTheme(ThemeSetting::kDark).Value(kThemeKey), L"dark");
  EXPECT_EQ(Settings().WithValue(kThemeKey, L"Dark").theme(), ThemeSetting::kSystem);
}

// Every order and both pseudo-row choices through the file's bytes; a value this version does not
// write reads as the default.

// Each seed of the settings fuzz target, run through the harness, and its expected outcome.
TEST(SettingsFileTest, ReplaysTheFuzzCorpus) {
  using Outcome = std::optional<SettingsProblem>;  // nullopt: parses.
  const std::map<std::wstring, Outcome> expected = {
      {L"bad_key.conf", SettingsProblem::kMalformedLine},
      {L"bom_crlf.conf", std::nullopt},
      {L"duplicate.conf", SettingsProblem::kDuplicateKey},
      {L"empty.conf", std::nullopt},
      {L"list.conf", std::nullopt},
      {L"log_file.conf", std::nullopt},
      {L"no_equals.conf", SettingsProblem::kMalformedLine},
      {L"not_utf8.conf", SettingsProblem::kNotUtf8},
      {L"version2.conf", SettingsProblem::kNewerVersion},
  };
  std::size_t seeds = 0;
  for (const auto& entry : std::filesystem::directory_iterator(QI_SETTINGS_CORPUS)) {
    const std::wstring name = entry.path().filename().wstring();
    std::ifstream file(entry.path(), std::ios::binary);
    const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                  std::istreambuf_iterator<char>());
    std::vector<std::uint8_t> bytes(chars.size());
    std::ranges::transform(chars, bytes.begin(),
                           [](char c) { return static_cast<std::uint8_t>(c); });
    EXPECT_EQ(LLVMFuzzerTestOneInput(bytes.data(), bytes.size()), 0) << entry.path();
    const auto found = expected.find(name);
    ASSERT_NE(found, expected.end()) << "a seed without an expected outcome: " << entry.path();
    const auto parsed = ParseSettings(std::as_bytes(std::span(bytes)));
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
}  // namespace qi::settings
