// The numbers of docs/qic-format.md beside those of the code: a table row that no longer fits, a
// kind or a flag with another value among them, fails here.

#include "qic_format.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "qi/capture/event.h"
#include "qi/capture/event_text.h"
#include "qi/capture/string_pool.h"

namespace qi::capture {
namespace {

[[nodiscard]] std::string Document() {
  std::ifstream file(std::filesystem::path(QI_QIC_FORMAT_DOCUMENT), std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// `text` is ASCII.
[[nodiscard]] std::string Narrow(std::wstring_view text) {
  std::string narrow;
  for (const wchar_t c : text) {
    narrow.push_back(static_cast<char>(c));
  }
  return narrow;
}

[[nodiscard]] std::size_t CountOf(std::string_view text, std::string_view part) {
  std::size_t count = 0;
  for (std::size_t at = text.find(part); at != std::string_view::npos;
       at = text.find(part, at + part.size())) {
    ++count;
  }
  return count;
}

// "131,072".
[[nodiscard]] std::string Grouped(std::size_t number) {
  constexpr std::size_t kGroup = 3;
  std::string text = std::to_string(number);
  for (std::size_t at = text.size(); at > kGroup;) {
    at -= kGroup;
    text.insert(at, 1, ',');
  }
  return text;
}

struct Named {
  std::uint32_t value;
  std::string_view name;
};

constexpr std::array<Named, 8> kFlags{{
    {.value = event_flag::kHasStatus, .name = "kHasStatus"},
    {.value = event_flag::kUnpaired, .name = "kUnpaired"},
    {.value = event_flag::kLate, .name = "kLate"},
    {.value = event_flag::kNameBeforeGap, .name = "kNameBeforeGap"},
    {.value = event_flag::kPartialPath, .name = "kPartialPath"},
    {.value = event_flag::kCutCommandLine, .name = "kCutCommandLine"},
    {.value = event_flag::kCutDetail, .name = "kCutDetail"},
    {.value = event_flag::kHalfStack, .name = "kHalfStack"},
}};

TEST(QicFormatTest, TheDocumentHasEveryKindWithItsValueAndOperation) {
  const std::string document = Document();
  ASSERT_FALSE(document.empty());
  for (std::size_t value = 0; value < kEventKinds; ++value) {
    const std::string name = Narrow(OperationName(static_cast<EventKind>(value)));
    const std::string row = std::format("\n| {} | {} |", value, name.empty() ? "Gap marker" : name);
    EXPECT_EQ(CountOf(document, row), 1U) << row;
  }
  EXPECT_NE(document.find(std::format("| Below {} |", kEventKinds)), std::string::npos);
}

TEST(QicFormatTest, TheDocumentHasEveryFlagWithItsValue) {
  const std::string document = Document();
  for (const Named& flag : kFlags) {
    const std::string row = std::format("\n| {:02X} | `{}` |", flag.value, flag.name);
    EXPECT_EQ(CountOf(document, row), 1U) << row;
  }
}

TEST(QicFormatTest, TheDocumentHasTheLimitsOfStringsAndTexts) {
  const std::string document = Document();
  for (const std::string& text :
       {std::format("{} blocks of {} units", Grouped(StringPool::kMaxBlocks),
                    Grouped(StringPool::kBlockChars)),
        std::format("1 to {} units", Grouped(StringPool::kMaxChars)),
        std::format("{} units", Grouped(detail::kMostReasonUnits))}) {
    EXPECT_NE(document.find(text), std::string::npos) << text;
  }
}

}  // namespace
}  // namespace qi::capture
