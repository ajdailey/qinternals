#include "qi/test_support/ended_gui_threads.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace qi::test_support {
namespace {

constexpr std::wstring_view kTestModule = L"qi_mock_test.exe";

[[nodiscard]] GuiThreadRecord SystemThread(std::uint32_t id) {
  return {.id = id, .name = L"", .start_module = L"ntdll.dll"};
}

TEST(EndedGuiThreadsTest, ListsTheThreadsMissingAfter) {
  const std::vector<GuiThreadRecord> before = {SystemThread(1), SystemThread(2), SystemThread(3)};
  const std::vector<GuiThreadRecord> after = {SystemThread(1), SystemThread(3), SystemThread(4)};
  const std::vector<GuiThreadRecord> ended = EndedThreads(before, after);
  ASSERT_EQ(ended.size(), 1U);
  EXPECT_EQ(ended.front().id, 2U);
  EXPECT_EQ(EndedThreadsText(ended), L"ended 2 '' ntdll.dll");
  EXPECT_EQ(EndedThreadsText({}), L"ended none");
}

TEST(EndedGuiThreadsTest, AnEndedSystemThreadAccountsForItsUserObject) {
  const std::vector<GuiThreadRecord> ended = {SystemThread(1)};
  EXPECT_TRUE(EndedThreadsAccountFor(0, -1, ended, kTestModule));
  const std::vector<GuiThreadRecord> two = {SystemThread(1), SystemThread(2)};
  EXPECT_TRUE(EndedThreadsAccountFor(0, -2, two, kTestModule));
}

TEST(EndedGuiThreadsTest, AnEndedQiThreadFails) {
  const std::vector<GuiThreadRecord> ended = {
      {.id = 1, .name = L"qi-cpu-0", .start_module = L"ntdll.dll"}};
  EXPECT_FALSE(EndedThreadsAccountFor(0, -1, ended, kTestModule));
  EXPECT_EQ(EndedThreadsText(ended), L"ended 1 'qi-cpu-0' ntdll.dll");
}

TEST(EndedGuiThreadsTest, AThreadStartingInTheTestOrUnreadFails) {
  const std::vector<GuiThreadRecord> ours = {
      {.id = 1, .name = L"", .start_module = std::wstring(kTestModule)}};
  EXPECT_FALSE(EndedThreadsAccountFor(0, -1, ours, kTestModule));
  const std::vector<GuiThreadRecord> unread = {{.id = 1, .name = L"", .start_module = L""}};
  EXPECT_FALSE(EndedThreadsAccountFor(0, -1, unread, kTestModule));
  EXPECT_EQ(EndedThreadsText(unread), L"ended 1 '' ?");
  const std::vector<GuiThreadRecord> system = {SystemThread(1)};
  EXPECT_FALSE(EndedThreadsAccountFor(0, -1, system, L""));
}

TEST(EndedGuiThreadsTest, ACountMismatchFails) {
  const std::vector<GuiThreadRecord> ended = {SystemThread(1)};
  EXPECT_FALSE(EndedThreadsAccountFor(0, -2, ended, kTestModule));
  EXPECT_FALSE(EndedThreadsAccountFor(0, -1, {}, kTestModule));
  EXPECT_FALSE(EndedThreadsAccountFor(0, 1, ended, kTestModule));
  EXPECT_FALSE(EndedThreadsAccountFor(0, 0, ended, kTestModule));
}

TEST(EndedGuiThreadsTest, AGdiChangeFails) {
  const std::vector<GuiThreadRecord> ended = {SystemThread(1)};
  EXPECT_FALSE(EndedThreadsAccountFor(-1, -1, ended, kTestModule));
}

}  // namespace
}  // namespace qi::test_support
