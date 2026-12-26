// The view_settings fuzz target's seeds through its harness, and what one of them gives.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <span>
#include <string>
#include <vector>

#include "processes_view_setting.h"
#include "qi/services/settings_service.h"
#include "qi/settings/settings.h"
#include "qi/settings/settings_file.h"
#include "qi/snapshot/column_layout.h"

namespace qi::services::fuzz {
int ViewSettingsOneInput(const std::uint8_t* data, std::size_t size);
}  // namespace qi::services::fuzz

namespace qi::services::detail {
namespace {

[[nodiscard]] std::vector<std::uint8_t> BytesOf(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
  std::vector<std::uint8_t> bytes(chars.size());
  std::ranges::transform(chars, bytes.begin(), [](char c) { return static_cast<std::uint8_t>(c); });
  return bytes;
}

TEST(ViewSettingsCorpusTest, EverySeedParsesAndReplays) {
  constexpr std::size_t kSeeds = 4;
  std::size_t seeds = 0;
  for (const auto& entry : std::filesystem::directory_iterator(QI_VIEW_SETTINGS_CORPUS)) {
    const std::vector<std::uint8_t> bytes = BytesOf(entry.path());
    EXPECT_TRUE(settings::ParseSettings(std::as_bytes(std::span(bytes)))) << entry.path();
    EXPECT_EQ(fuzz::ViewSettingsOneInput(bytes.data(), bytes.size()), 0) << entry.path();
    ++seeds;
  }
  EXPECT_GE(seeds, kSeeds);
}

// 24 sets in the file: the first 20 are kept.
TEST(ViewSettingsCorpusTest, TheSetsPastTheLimitAreLeftOut) {
  const std::vector<std::uint8_t> bytes =
      BytesOf(std::filesystem::path(QI_VIEW_SETTINGS_CORPUS) / L"many_sets.conf");
  const auto values = settings::ParseSettings(std::as_bytes(std::span(bytes)));
  ASSERT_TRUE(values);
  const ProcessesViewChoice choice = ProcessesViewOf(settings::Settings(*values));
  ASSERT_EQ(choice.column_sets.size(), snapshot::kMostColumnSets);
  EXPECT_EQ(choice.column_sets.front().name.size(), snapshot::kLongestSetName);
  EXPECT_EQ(choice.column_sets.back().name, L"Mock 19");
}

}  // namespace
}  // namespace qi::services::detail
