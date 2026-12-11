// The string table of ui_strings.rc against the ids of ui_resource_ids.h.

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

#include "qi/common/expected.h"
#include "qi/native/string_table.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {
namespace {

// Every IDS_ id the header defines, by name.
[[nodiscard]] std::map<std::string, std::uint16_t> StringIds() {
  std::ifstream header(std::filesystem::path(QI_SOURCE_DIR) /
                       L"src/ui/include/qi/ui/ui_resource_ids.h");
  std::map<std::string, std::uint16_t> ids;
  std::string word;
  while (header >> word) {
    if (word == "#define" && header >> word && word.starts_with("IDS_")) {
      header >> ids[word];
    }
  }
  return ids;
}

TEST(UiStringsTest, EveryIdLoads) {
  const std::map<std::string, std::uint16_t> ids = StringIds();
  ASSERT_TRUE(ids.contains("IDS_MENU_FILE") && ids.at("IDS_MENU_FILE") == IDS_MENU_FILE)
      << "the header reads";
  for (const auto& [name, id] : ids) {
    const Result<std::wstring> text = native::LoadResourceString(id);
    EXPECT_TRUE(text && !text->empty()) << name;
  }
}

}  // namespace
}  // namespace qi::ui
