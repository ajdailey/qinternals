#include "qi/test_support/ended_gui_threads.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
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
  EXPECT_TRUE(GuiThreadsAccountFor(0, -1, ended, {}, {}, kTestModule));
  const std::vector<GuiThreadRecord> two = {SystemThread(1), SystemThread(2)};
  EXPECT_TRUE(GuiThreadsAccountFor(0, -2, two, {}, {}, kTestModule));
}

TEST(EndedGuiThreadsTest, AnEndedQiThreadFails) {
  const std::vector<GuiThreadRecord> ended = {
      {.id = 1, .name = L"qi-cpu-0", .start_module = L"ntdll.dll"}};
  EXPECT_FALSE(GuiThreadsAccountFor(0, -1, ended, {}, {}, kTestModule));
  EXPECT_EQ(EndedThreadsText(ended), L"ended 1 'qi-cpu-0' ntdll.dll");
}

TEST(EndedGuiThreadsTest, AThreadStartingInTheTestOrUnreadFails) {
  const std::vector<GuiThreadRecord> ours = {
      {.id = 1, .name = L"", .start_module = std::wstring(kTestModule)}};
  EXPECT_FALSE(GuiThreadsAccountFor(0, -1, ours, {}, {}, kTestModule));
  const std::vector<GuiThreadRecord> unread = {{.id = 1, .name = L"", .start_module = L""}};
  EXPECT_FALSE(GuiThreadsAccountFor(0, -1, unread, {}, {}, kTestModule));
  EXPECT_EQ(EndedThreadsText(unread), L"ended 1 '' ?");
  const std::vector<GuiThreadRecord> system = {SystemThread(1)};
  EXPECT_FALSE(GuiThreadsAccountFor(0, -1, system, {}, {}, L""));
}

TEST(EndedGuiThreadsTest, ACountMismatchFails) {
  const std::vector<GuiThreadRecord> ended = {SystemThread(1)};
  EXPECT_FALSE(GuiThreadsAccountFor(0, -2, ended, {}, {}, kTestModule));
  EXPECT_FALSE(GuiThreadsAccountFor(0, -1, {}, {}, {}, kTestModule));
  EXPECT_FALSE(GuiThreadsAccountFor(0, 1, ended, {}, {}, kTestModule));
  EXPECT_FALSE(GuiThreadsAccountFor(0, 0, ended, {}, {}, kTestModule));
}

TEST(EndedGuiThreadsTest, AGdiChangeFails) {
  const std::vector<GuiThreadRecord> ended = {SystemThread(1)};
  EXPECT_FALSE(GuiThreadsAccountFor(-1, -1, ended, {}, {}, kTestModule));
}

[[nodiscard]] GuiThreadRecord Worker(std::uint32_t id, std::wstring name) {
  return {.id = id, .name = std::move(name), .start_module = std::wstring(kTestModule)};
}

TEST(BecameGuiThreadsTest, ListsTheThreadsThatRanBeforeAndAreGuiOnlyAfter) {
  const std::vector<GuiThreadRecord> gui_before = {Worker(1, L"qi-io-1")};
  const std::vector<GuiThreadRecord> running_before = {Worker(1, L"qi-io-1"),
                                                       Worker(2, L"qi-io-2")};
  // Thread 3 started after the first reading: a new GUI thread, not a conversion.
  const std::vector<GuiThreadRecord> gui_after = {Worker(1, L"qi-io-1"), Worker(2, L"qi-io-2"),
                                                  Worker(3, L"qi-io-3")};
  const std::vector<GuiThreadRecord> became =
      BecameGuiThreads(gui_before, running_before, gui_after);
  ASSERT_EQ(became.size(), 1U);
  EXPECT_EQ(became.front().id, 2U);
  EXPECT_EQ(BecameGuiThreadsText(became), L"became GUI 2 'qi-io-2'");
  EXPECT_EQ(BecameGuiThreadsText({}), L"became GUI none");
}

TEST(BecameGuiThreadsTest, AThreadOnTheIdOfOneThatEndedIsNotListed) {
  const std::vector<GuiThreadRecord> running_before = {Worker(2, L"qi-names")};
  const std::vector<GuiThreadRecord> gui_after = {Worker(2, L"qi-io-3")};
  EXPECT_TRUE(BecameGuiThreads({}, running_before, gui_after).empty());
  EXPECT_EQ(StartedGuiThreads({}, running_before, gui_after).size(), 1U) << "started instead";
}

TEST(BecameGuiThreadsTest, AWorkerThatBecameGuiAccountsForOneUserObject) {
  const std::vector<GuiThreadRecord> became = {Worker(2, L"qi-io-2")};
  EXPECT_TRUE(GuiThreadsAccountFor(0, 1, {}, became, {}, kTestModule));
  const std::vector<GuiThreadRecord> two = {Worker(2, L"qi-io-2"), Worker(4, L"qi-cpu-1")};
  EXPECT_TRUE(GuiThreadsAccountFor(0, 2, {}, two, {}, kTestModule));
}

TEST(BecameGuiThreadsTest, AGdiChangeACountMismatchOrAnotherThreadFails) {
  const std::vector<GuiThreadRecord> became = {Worker(2, L"qi-io-2")};
  EXPECT_FALSE(GuiThreadsAccountFor(1, 1, {}, became, {}, kTestModule));
  EXPECT_FALSE(GuiThreadsAccountFor(0, 2, {}, became, {}, kTestModule));
  EXPECT_FALSE(GuiThreadsAccountFor(0, 0, {}, became, {}, kTestModule));
  EXPECT_FALSE(GuiThreadsAccountFor(0, -1, {}, became, {}, kTestModule));
  EXPECT_FALSE(GuiThreadsAccountFor(0, 1, {}, {}, {}, kTestModule));
  const std::vector<GuiThreadRecord> two = {Worker(2, L"qi-io-2"), Worker(4, L"qi-cpu-1")};
  EXPECT_FALSE(GuiThreadsAccountFor(0, 1, {}, two, {}, kTestModule));
  const std::vector<GuiThreadRecord> system = {SystemThread(2)};
  EXPECT_FALSE(GuiThreadsAccountFor(0, 1, {}, system, {}, kTestModule));
}

TEST(StartedGuiThreadsTest, ListsTheGuiThreadsStartedSinceTheFirstReading) {
  const std::vector<GuiThreadRecord> gui_before = {Worker(1, L"qi-io-1")};
  const std::vector<GuiThreadRecord> running_before = {Worker(1, L"qi-io-1"), Worker(2, L"qi-io-2"),
                                                       Worker(4, L"qi-names")};
  // 2 became a GUI thread; 3 is new; 4 runs on the id of the qi-names thread that ended.
  const std::vector<GuiThreadRecord> gui_after = {Worker(1, L"qi-io-1"), Worker(2, L"qi-io-2"),
                                                  Worker(3, L"qi-io-3"), Worker(4, L"qi-io-4")};
  const std::vector<GuiThreadRecord> started =
      StartedGuiThreads(gui_before, running_before, gui_after);
  ASSERT_EQ(started.size(), 2U);
  EXPECT_EQ(started.front().id, 3U);
  EXPECT_EQ(started.back().id, 4U);
  EXPECT_EQ(StartedGuiThreadsText(started), L"started GUI 3 'qi-io-3', 4 'qi-io-4'");
  EXPECT_EQ(StartedGuiThreadsText({}), L"started GUI none");
}

TEST(StartedGuiThreadsTest, AThreadGuiAtTheFirstReadingIsNotListed) {
  // Named after the first reading: GUI then, so neither started nor became.
  const std::vector<GuiThreadRecord> unnamed = {Worker(5, L"")};
  const std::vector<GuiThreadRecord> gui_after = {Worker(5, L"qi-io-5")};
  EXPECT_TRUE(StartedGuiThreads(unnamed, unnamed, gui_after).empty());
}

TEST(StartedGuiThreadsTest, EachStartedWorkerAccountsForOneUserObject) {
  const std::vector<GuiThreadRecord> became = {Worker(2, L"qi-io-2")};
  const std::vector<GuiThreadRecord> started = {Worker(3, L"qi-io-3")};
  EXPECT_TRUE(GuiThreadsAccountFor(0, 1, {}, {}, started, kTestModule));
  EXPECT_TRUE(GuiThreadsAccountFor(0, 2, {}, became, started, kTestModule));
  const std::vector<GuiThreadRecord> three = {Worker(3, L"qi-io-3"), Worker(4, L"qi-io-4"),
                                              Worker(5, L"qi-cpu-2")};
  EXPECT_TRUE(GuiThreadsAccountFor(0, 3, {}, {}, three, kTestModule));
}

TEST(StartedGuiThreadsTest, AGdiChangeACountMismatchOrAnotherThreadFails) {
  const std::vector<GuiThreadRecord> became = {Worker(2, L"qi-io-2")};
  const std::vector<GuiThreadRecord> started = {Worker(3, L"qi-io-3")};
  EXPECT_FALSE(GuiThreadsAccountFor(1, 1, {}, {}, started, kTestModule));
  EXPECT_FALSE(GuiThreadsAccountFor(0, 2, {}, {}, started, kTestModule));
  EXPECT_FALSE(GuiThreadsAccountFor(0, 1, {}, became, started, kTestModule));
  EXPECT_FALSE(GuiThreadsAccountFor(0, 3, {}, became, started, kTestModule));
  const std::vector<GuiThreadRecord> system = {SystemThread(3)};
  EXPECT_FALSE(GuiThreadsAccountFor(0, 1, {}, {}, system, kTestModule));
  EXPECT_FALSE(GuiThreadsAccountFor(0, 2, {}, became, system, kTestModule));
}

TEST(StartedGuiThreadsTest, OnlyAPoolThreadAccountsForAUserObject) {
  const std::vector<GuiThreadRecord> etw = {Worker(3, L"qi-etw-kernel-network")};
  EXPECT_FALSE(GuiThreadsAccountFor(0, 1, {}, {}, etw, kTestModule));
  const std::vector<GuiThreadRecord> dedicated = {Worker(2, L"qi-timer")};
  EXPECT_FALSE(GuiThreadsAccountFor(0, 1, {}, dedicated, {}, kTestModule));
  const std::vector<GuiThreadRecord> cpu = {Worker(3, L"qi-cpu-3")};
  EXPECT_TRUE(GuiThreadsAccountFor(0, 1, {}, {}, cpu, kTestModule));
}

TEST(GuiThreadsAccountForTest, AnEndedSystemThreadAndStartedWorkersAccountTogether) {
  const std::vector<GuiThreadRecord> ended = {SystemThread(1)};
  const std::vector<GuiThreadRecord> started = {Worker(3, L"qi-io-2"), Worker(4, L"qi-io-3"),
                                                Worker(5, L"qi-io-4")};
  EXPECT_TRUE(GuiThreadsAccountFor(0, 2, ended, {}, started, kTestModule));
  EXPECT_FALSE(GuiThreadsAccountFor(0, 3, ended, {}, started, kTestModule));
  EXPECT_FALSE(GuiThreadsAccountFor(0, 2, ended, {}, started, L""));
  const std::vector<GuiThreadRecord> ours = {Worker(1, L"")};
  EXPECT_FALSE(GuiThreadsAccountFor(0, 2, ours, {}, started, kTestModule));
}

}  // namespace
}  // namespace qi::test_support
