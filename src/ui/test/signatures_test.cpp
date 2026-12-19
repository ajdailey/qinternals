// The signature and version checks in the window, over fake files: the file columns, the options,
// Verify Signature on a row, the Modules tab's Verify with Cancel and its counts over tab and theme
// switches, the lower pane's Verified column, a sort by a file column, and the task list. No test
// asks a server.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include "qi/native/signatures.h"

#include <gtest/gtest.h>

#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <semaphore>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "enricher_fakes.h"
#include "gdi_settle.h"
#include "mock_processes.h"
#include "qi/controllers/handles_controller.h"
#include "qi/controllers/modules_controller.h"
#include "qi/enrich/file_facts.h"
#include "qi/services/module_service.h"
#include "qi/snapshot/column_layout.h"
#include "qi/ui/main_window.h"
#include "qi/ui/metrics.h"
#include "qi/ui/module_cells.h"
#include "qi/ui/modules_page.h"
#include "qi/ui/modules_pane.h"
#include "search_tab_fixture.h"

namespace qi::ui::test {
namespace {

using controllers::SearchState;
using services::ModuleColumn;

constexpr const wchar_t* kPathA = L"C:\\mock\\a.exe";
constexpr const wchar_t* kPathB = L"C:\\mock\\b.exe";
constexpr ProcessKey kFirst{.pid = 1000, .create_time = 100};
constexpr ProcessKey kSecond{.pid = 1004, .create_time = 104};
constexpr const wchar_t* kSigned = L"verified: Mock Signer";

// The tooltip text of the window's notice.
[[nodiscard]] std::wstring NoticeTip(const MainWindow& window) {
  const HWND tip = window.notice_tip();
  const HWND part = window.notice();
  constexpr std::size_t kLength = 512;
  std::wstring text(kLength, L'\0');
  TTTOOLINFOW tool{};
  tool.cbSize = sizeof(tool);
  tool.uFlags = TTF_IDISHWND;
  tool.hwnd = GetParent(part);
  tool.uId = std::bit_cast<UINT_PTR>(part);
  tool.lpszText = text.data();
  static_cast<void>(SendMessageW(tip, TTM_GETTEXTW, kLength, std::bit_cast<LPARAM>(&tool)));
  text.resize(std::wcslen(text.c_str()));
  return text;
}

[[nodiscard]] std::wstring TextOf(HWND window) {
  constexpr std::size_t kLength = 512;
  std::wstring text(kLength, L'\0');
  text.resize(
      static_cast<std::size_t>(GetWindowTextW(window, text.data(), static_cast<int>(kLength))));
  return text;
}

// A file whose signature check waits until Release.
class HeldFiles {
 public:
  [[nodiscard]] enrich::test::FakeFile File() const { return {.id = 1, .held = held_}; }
  // Lets every check that waits, and every later one, go on until `counts` shows them all done.
  void Release(const enrich::test::FakeCounts& counts) const {
    static_cast<void>(enrich::test::WaitUntil([this, &counts] {
      if (counts.checked < counts.entered) {
        static_cast<void>(held_->try_acquire());
        held_->release();
      }
      return counts.checked == counts.entered;
    }));
  }

 private:
  std::shared_ptr<std::binary_semaphore> held_ = std::make_shared<std::binary_semaphore>(0);
};

class SignaturesTest : public SearchTabTest {
 protected:
  // Two processes with a file each, described as their names.
  void StartWithTwoFiles() {
    MockProcess first;
    first.key = kFirst;
    first.name = L"mocka.exe";
    first.path = kPathA;
    MockProcess second;
    second.key = kSecond;
    second.name = L"mockb.exe";
    second.path = kPathB;
    SetFile(kPathA, {.id = 1}, L"mock z");
    SetFile(kPathB, {.id = 2}, L"mock y");
    StartWith({first, second});
  }
  void SetFile(const wchar_t* path, enrich::test::FakeFile file, const wchar_t* description) {
    file.version = {.company = L"Mock Company", .description = description, .file_version = L"1.2"};
    files().Set(Checked(path), std::move(file));
  }
  void ShowColumns(const std::vector<ProcessColumn>& columns) {
    app().processes().SetColumns(snapshot::ColumnLayout().WithShown(columns));
  }
  // Pumps until `name`'s cell in `column` reads `text`.
  [[nodiscard]] bool WaitForCell(const std::wstring& name, ProcessColumn column,
                                 const std::wstring& text) {
    return Pump([this, &name, column, &text] { return Cell(RowOf(name), column) == text; });
  }
  [[nodiscard]] ModulesPage& modules() { return app().window().modules_page(); }
  [[nodiscard]] const controllers::ModulesState& found() { return app().modules().state(); }
  // Checks Verify on the Modules tab and searches for `pattern`.
  void StartVerifySearch(const std::wstring& pattern) {
    SendCommand(static_cast<int>(CommandId::kTab4));
    static_cast<void>(SetWindowTextW(modules().find(), pattern.c_str()));
    if (!found().verify) {
      static_cast<void>(SendMessageW(modules().verify(), BM_CLICK, 0, 0));
    }
    ASSERT_TRUE(found().verify);
    Click(modules().search());
  }
  void VerifySearch(const std::wstring& pattern, std::chrono::milliseconds bound = kSearchBound) {
    ASSERT_NO_FATAL_FAILURE(StartVerifySearch(pattern));
    ASSERT_TRUE(Pump([this] { return found().search != SearchState::kSearching; }, bound));
    ASSERT_EQ(found().search, SearchState::kDone) << found().failure;
  }
  [[nodiscard]] HWND task_button() { return app().window().background(); }
  [[nodiscard]] bool TasksShown() { return IsWindowVisible(task_button()) != FALSE; }
  // Presses the task button and sends `keys` to the menu it opens, held past the UI task limit;
  // returns the menu's texts.
  [[nodiscard]] std::vector<std::wstring> PressTasks(const std::vector<WPARAM>& keys) {
    const auto texts = std::make_shared<std::vector<std::wstring>>();
    static_cast<void>(dispatcher().After(kMenuHold, L"test menu keys", [texts, keys = keys] {
      const HWND menu = FindWindowW(L"#32768", nullptr);
      if (menu == nullptr) {
        return;
      }
      const auto items = std::bit_cast<HMENU>(SendMessageW(menu, MN_GETHMENU, 0, 0));
      for (int i = 0; i < GetMenuItemCount(items); ++i) {
        constexpr int kLength = 200;
        std::wstring text(kLength, L'\0');
        text.resize(static_cast<std::size_t>(std::max(
            0, GetMenuStringW(items, static_cast<UINT>(i), text.data(), kLength, MF_BYPOSITION))));
        texts->push_back(text);
      }
      for (const WPARAM key : keys) {
        static_cast<void>(PostMessageW(menu, WM_KEYDOWN, key, 0));
      }
      if (keys.empty()) {
        static_cast<void>(EndMenu());
      }
    }));
    Click(task_button());
    return *texts;
  }
};

// Description shows by default; the other columns fill once shown, hide and show again, and no file
// is checked for its signature while Verify Signatures is off.
TEST_F(SignaturesTest, TheFileColumnsFillAsTheyShow) {
  ASSERT_NO_FATAL_FAILURE(StartWithTwoFiles());
  EXPECT_TRUE(WaitForCell(L"mocka.exe", ProcessColumn::kDescription, L"mock z"));
  ShowColumns({ProcessColumn::kCompany, ProcessColumn::kVersion, ProcessColumn::kSigner});
  EXPECT_TRUE(WaitForCell(L"mockb.exe", ProcessColumn::kCompany, L"Mock Company"));
  EXPECT_EQ(Cell(RowOf(L"mockb.exe"), ProcessColumn::kVersion), L"1.2");
  EXPECT_EQ(Cell(RowOf(L"mockb.exe"), ProcessColumn::kSigner), L"");
  ShowColumns({});
  ShowColumns({ProcessColumn::kDescription});
  EXPECT_EQ(Cell(RowOf(L"mocka.exe"), ProcessColumn::kDescription), L"mock z");
  EXPECT_EQ(files().counts().checked, 0);
  EXPECT_TRUE(Pump([this] { return !app().busy().busy(); })) << "the arrangement ends";
  Settle();
}

// From the default layout: turning the option on shows Verified Signer, and the notice, whole in
// its tooltip, names it. Turned off, the column stays.
TEST_F(SignaturesTest, VerifySignaturesFillsTheSignerColumnAndSaysSo) {
  ASSERT_NO_FATAL_FAILURE(StartWithTwoFiles());
  EXPECT_FALSE(app().processes().state().columns.Shows(ProcessColumn::kSigner));
  const HMENU menu = GetMenu(app().window().hwnd());
  const auto checked = [menu](CommandId id) {
    return (GetMenuState(menu, static_cast<UINT>(id), MF_BYCOMMAND) & MF_CHECKED) != 0;
  };
  EXPECT_FALSE(checked(CommandId::kVerifySignatures));
  EXPECT_TRUE(checked(CommandId::kCheckOnline));
  SendCommand(static_cast<int>(CommandId::kVerifySignatures));
  EXPECT_TRUE(checked(CommandId::kVerifySignatures));
  EXPECT_TRUE(app().processes().state().columns.Shows(ProcessColumn::kSigner));
  const std::wstring notice = TextOf(app().window().notice());
  EXPECT_TRUE(notice.starts_with(L"Verified Signer and the lower pane's Verified column"))
      << notice;
  EXPECT_EQ(NoticeTip(app().window()), notice);
  EXPECT_TRUE(WaitForCell(L"mocka.exe", ProcessColumn::kSigner, kSigned));
  EXPECT_TRUE(WaitForCell(L"mockb.exe", ProcessColumn::kSigner, kSigned));
  ASSERT_NO_FATAL_FAILURE(SwitchTheme(true));
  EXPECT_EQ(Cell(RowOf(L"mocka.exe"), ProcessColumn::kSigner), kSigned);
  SendCommand(static_cast<int>(CommandId::kVerifySignatures));
  EXPECT_TRUE(app().processes().state().columns.Shows(ProcessColumn::kSigner));
  EXPECT_EQ(Cell(RowOf(L"mocka.exe"), ProcessColumn::kSigner), L"");
  Settle();
}

// A missing revocation answer is always said, by either mode.
TEST_F(SignaturesTest, AnUnknownRevocationStatusIsNeverPlainVerified) {
  ASSERT_NO_FATAL_FAILURE(StartWithTwoFiles());
  SetFile(
      kPathA,
      {.id = 1, .online = enrich::test::OfflineFacts(), .cache_only = enrich::test::OfflineFacts()},
      L"mock z");
  ShowColumns({ProcessColumn::kSigner});
  SendCommand(static_cast<int>(CommandId::kVerifySignatures));
  EXPECT_TRUE(
      WaitForCell(L"mocka.exe", ProcessColumn::kSigner,
                  L"verified, revocation unknown: no answer from the servers: Mock Signer"));
  Settle();
}

// The menu's check shows in the column whatever the option, and in a notice; with the column hidden
// the notice alone says it.
TEST_F(SignaturesTest, VerifySignatureOnAProcessGivesANotice) {
  ASSERT_NO_FATAL_FAILURE(StartWithTwoFiles());
  ASSERT_NO_FATAL_FAILURE(
      ContextMenu(list(), RowOf(L"mocka.exe"), {VK_DOWN, VK_DOWN, VK_DOWN, VK_RETURN}));
  EXPECT_TRUE(Pump([this] {
    return TextOf(app().window().notice()) == L"Signature of mocka.exe: verified: Mock Signer";
  })) << TextOf(app().window().notice());
  ShowColumns({ProcessColumn::kSigner});
  EXPECT_EQ(Cell(RowOf(L"mocka.exe"), ProcessColumn::kSigner), kSigned);
  EXPECT_EQ(Cell(RowOf(L"mockb.exe"), ProcessColumn::kSigner), L"");
  ASSERT_NO_FATAL_FAILURE(ContextMenu(list(), RowOf(L"System"), {}));
  EXPECT_EQ(menu_disabled().size(), 2U) << "no file, no Verify Signature";
  Settle();
}

// More rows than a page: the sort reads the files of those off screen too, and places the rows
// once the last is read.
TEST_F(SignaturesTest, ASortByDescriptionReadsEveryFile) {
  constexpr std::uint32_t kRows = 200;
  constexpr std::uint32_t kFirstPid = 2000;
  std::vector<MockProcess> mocks;
  for (std::uint32_t i = 0; i < kRows; ++i) {
    MockProcess mock;
    mock.key = {.pid = kFirstPid + (4 * i), .create_time = i + 1};
    mock.name = std::format(L"mock{:03}.exe", i);
    mock.path = std::format(L"C:\\mock\\{:03}.exe", i);
    SetFile(mock.path.c_str(), {.id = i + 1},
            std::format(L"mock {:03}", kRows - i).c_str());  // The last row first.
    mocks.push_back(std::move(mock));
  }
  StartWith(mocks);
  app().processes().SetFilter(L"mock");
  ClickHeader(ProcessColumn::kDescription);
  EXPECT_TRUE(Arranged([this] {
    const std::vector<std::wstring> names = Names();
    return names.size() == kRows && names.front() == L"mock199.exe" &&
           names.back() == L"mock000.exe";
  }));
  Settle();
}

// Every module of the system checked, ntdll.dll unsigned: each verdict in the column, and no UI
// task over 100 ms. Not verified only then leaves the plain verified ones out, and the unsigned
// file stays.
TEST_F(SignaturesTest, AWholeSystemSearchWithVerifyShowsEachVerdict) {
  files().SetEnding(L"\\ntdll.dll", {.online = {.code = native::kTrustNoSignature},
                                     .cache_only = {.code = native::kTrustNoSignature}});
  Start();
  ASSERT_NO_FATAL_FAILURE(VerifySearch(L"", kSystemBound));
  RecordProperty("modules_found", static_cast<int>(found().found));
  RecordProperty("files_checked", files().counts().checked.load());
  ASSERT_GT(modules().row_count(), 0U);
  app().modules().SortBy(ModuleColumn::kVerified);
  Settle();
  const auto shows = [this](const std::wstring& verdict) {
    for (int i = 0; std::cmp_less(i, modules().row_count()); ++i) {
      if (modules().CellText(i, ModuleColumn::kVerified) == verdict) {
        return true;
      }
    }
    return false;
  };
  EXPECT_TRUE(shows(kSigned));
  EXPECT_TRUE(shows(L"unsigned"));
  EXPECT_NE(IsWindowEnabled(modules().unverified_only()), FALSE);
  static_cast<void>(SendMessageW(modules().unverified_only(), BM_CLICK, 0, 0));
  ASSERT_NO_FATAL_FAILURE(VerifySearch(L"", kSystemBound));
  for (int i = 0; std::cmp_less(i, modules().row_count()); ++i) {
    ASSERT_NE(modules().CellText(i, ModuleColumn::kVerified), kSigned) << "row " << i;
  }
  EXPECT_TRUE(shows(L"unsigned"));
  Settle();
}

// The checks do not answer: the progress row counts the files, the search is busy, and Cancel ends
// it at once.
TEST_F(SignaturesTest, CancelEndsASearchWhoseChecksDoNotAnswer) {
  const HeldFiles held;
  files().SetEveryOther(held.File());
  Start();
  ASSERT_NO_FATAL_FAILURE(StartVerifySearch(L""));
  ASSERT_TRUE(Pump([this] { return found().checks.files > 0; }, kSystemBound));
  EXPECT_TRUE(TextOf(modules().status()).starts_with(L"Checking signatures... "));
  EXPECT_NE(IsWindowVisible(modules().progress()), FALSE);
  EXPECT_EQ(app().modules().busy_count(), 1U);
  Click(modules().cancel());
  ASSERT_TRUE(Pump([this] { return found().search != SearchState::kSearching; }));
  EXPECT_EQ(found().search, SearchState::kCanceled);
  Settle();
  held.Release(files().counts());
}

// With verified rows shown and the lazy checks on, tab and theme switches leave no GDI or USER
// object behind.
TEST_F(SignaturesTest, TabSwitchesWithVerdictsShownLeaveTheCountsFlat) {
  ASSERT_NO_FATAL_FAILURE(StartWithTwoFiles());
  ShowColumns({ProcessColumn::kDescription, ProcessColumn::kSigner});
  SendCommand(static_cast<int>(CommandId::kVerifySignatures));
  ASSERT_TRUE(WaitForCell(L"mockb.exe", ProcessColumn::kSigner, kSigned));
  ASSERT_NO_FATAL_FAILURE(VerifySearch(L"\\ntdll.dll"));
  ASSERT_GT(modules().row_count(), 0U);
  ASSERT_NO_FATAL_FAILURE(SwitchTheme(true));
  ASSERT_NO_FATAL_FAILURE(SwitchTheme(false));
  SendCommand(static_cast<int>(CommandId::kTab1));
  SendCommand(static_cast<int>(CommandId::kTab4));
  ASSERT_TRUE(Pump([this] { return !TasksShown(); }));
  ASSERT_TRUE(Pump([this] { return !app().shell().state().notice; }));
  Quiesce();
  const GdiSettle before = SettleGdi();
  const CountsGuard guard;
  for (int i = 0; i < kTabSwitches; ++i) {
    SendCommand(static_cast<int>(CommandId::kTab1));
    SendCommand(static_cast<int>(CommandId::kTab4));
    Quiesce();
  }
  const GdiSettle after = SettleGdi();
  RecordGdiReading(guard.counts(), guard.at());
  const std::wstring detail =
      std::format(L"before: {} | after: {}", SettleText(before), SettleText(after));
  guard.ExpectFlat(detail);
}

// Verify Signature on a module puts its verdict in the row, in a search without a check.
TEST_F(SignaturesTest, VerifySignatureOnAModuleShowsInItsRow) {
  Start();
  SendCommand(static_cast<int>(CommandId::kTab4));
  static_cast<void>(SetWindowTextW(modules().find(), L"\\ntdll.dll"));
  Click(modules().search());
  ASSERT_TRUE(Pump([this] { return found().search == SearchState::kDone; }, kSearchBound));
  ASSERT_GT(modules().row_count(), 0U);
  EXPECT_EQ(modules().CellText(0, ModuleColumn::kVerified), L"");
  ASSERT_NO_FATAL_FAILURE(ContextMenu(modules().list(), 0, {VK_DOWN, VK_DOWN, VK_DOWN, VK_RETURN}));
  EXPECT_TRUE(Pump([this] { return modules().CellText(0, ModuleColumn::kVerified) == kSigned; }));
  EXPECT_TRUE(TextOf(app().window().notice()).ends_with(L"ntdll.dll: verified: Mock Signer"));
  Settle();
}

// The lower pane has the column, filled for the rows on screen, only while the option is on.
TEST_F(SignaturesTest, TheLowerPaneHasItsColumnWithTheOption) {
  MockProcess own;
  own.key = OwnKey();
  own.name = L"mockown.exe";
  StartWith({own});
  SendCommand(static_cast<int>(CommandId::kLowerModules));
  ModulesPane& pane = app().window().modules_pane();
  const auto columns = [&pane] { return Header_GetItemCount(ListView_GetHeader(pane.list())); };
  ASSERT_NO_FATAL_FAILURE(SelectProcess(own.name));
  ASSERT_TRUE(Pump([&pane] { return pane.row_count() > 0; }));
  const int without = columns();
  EXPECT_EQ(without, static_cast<int>(kModulesPaneColumns.size()) - 1);
  SendCommand(static_cast<int>(CommandId::kVerifySignatures));
  EXPECT_EQ(columns(), without + 1);
  EXPECT_TRUE(Pump([&pane] { return pane.CellText(0, ModuleColumn::kVerified) == kSigned; }));
  SendCommand(static_cast<int>(CommandId::kVerifySignatures));
  EXPECT_EQ(columns(), without);
  Settle();
}

// A width the user set in the lower pane stays when the option adds or removes Verified.
TEST_F(SignaturesTest, TheLowerPaneKeepsItsWidthsWithTheOption) {
  MockProcess own;
  own.key = OwnKey();
  own.name = L"mockown.exe";
  StartWith({own});
  SendCommand(static_cast<int>(CommandId::kLowerModules));
  ModulesPane& pane = app().window().modules_pane();
  ASSERT_NO_FATAL_FAILURE(SelectProcess(own.name));
  ASSERT_TRUE(Pump([&pane] { return pane.row_count() > 0; }));
  constexpr int kWidened = 900;
  ASSERT_NE(ListView_SetColumnWidth(pane.list(), 0, kWidened), FALSE);
  SendCommand(static_cast<int>(CommandId::kVerifySignatures));
  EXPECT_EQ(ListView_GetColumnWidth(pane.list(), 0), kWidened);
  SendCommand(static_cast<int>(CommandId::kVerifySignatures));
  EXPECT_EQ(ListView_GetColumnWidth(pane.list(), 0), kWidened);
  Settle();
}

// Without a running task the notice has the button's room.
TEST_F(SignaturesTest, TheNoticeTakesTheRoomOfAHiddenTaskButton) {
  ASSERT_NO_FATAL_FAILURE(StartWithTwoFiles());
  ASSERT_TRUE(Pump([this] { return !TasksShown(); }));
  RECT notice{};
  RECT client{};
  ASSERT_NE(GetWindowRect(app().window().notice(), &notice), FALSE);
  ASSERT_NE(GetClientRect(app().window().hwnd(), &client), FALSE);
  POINT corner{.x = notice.right, .y = notice.top};
  ASSERT_NE(ScreenToClient(app().window().hwnd(), &corner), FALSE);
  const Metrics metrics = Metrics::For(app().window().hwnd());
  // The new-warnings marker, should a test before have logged one, keeps its place.
  const int marker = IsWindowVisible(app().window().new_warnings()) != FALSE
                         ? (metrics.text * 8) + metrics.gap
                         : 0;
  EXPECT_EQ(corner.x, client.right - metrics.gap - marker);
  Settle();
}

// The status row counts the running tasks; its menu lists each, and choosing one stops it.
TEST_F(SignaturesTest, TheTaskButtonListsAndStopsWhatRuns) {
  const HeldFiles held;
  ASSERT_NO_FATAL_FAILURE(StartWithTwoFiles());
  EXPECT_TRUE(Pump([this] { return !TasksShown(); })) << "nothing runs";
  files().Set(Checked(kPathA), held.File());
  ShowColumns({ProcessColumn::kSigner});
  SendCommand(static_cast<int>(CommandId::kVerifySignatures));
  ASSERT_TRUE(Pump([this] { return app().processes().state().files_left == 1; }));
  // The column change arranges the rows, busy; the held check it starts is not.
  EXPECT_TRUE(Pump([this] { return !app().busy().busy(); })) << "a lazy read is never busy";
  EXPECT_EQ(app().processes().state().files_left, 1U) << "the check is still held";
  ASSERT_TRUE(TasksShown());
  EXPECT_EQ(TextOf(task_button()), L"Background tasks: 1");
  EXPECT_EQ(PressTasks({VK_DOWN, VK_RETURN}),
            std::vector<std::wstring>{L"Stop checking the signatures of processes: 1 left"});
  EXPECT_EQ(app().processes().state().files_left, 0U);
  EXPECT_FALSE(TasksShown());
  Settle();
  held.Release(files().counts());
}

}  // namespace
}  // namespace qi::ui::test
