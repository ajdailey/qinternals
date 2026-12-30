// Options > Symbols: the menu opens the dialog filled with the choice in force, Microsoft's Server
// fills in its URL, OK refuses an http:// URL and stays open, OK saves a choice and gives the
// notice of the first server, Test runs busy and reports in the dialog, and a theme switch with the
// dialog open. No test here asks a server: the fixture's App
// has no symbol engine, so Test fails at once.

#include "qi/ui/symbols_dialog.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstddef>
#include <string>
#include <vector>

#include "gui_fixture.h"
#include "qi/controllers/symbols_controller.h"
#include "qi/services/symbol_service.h"
#include "qi/settings/settings.h"
#include "qi/ui/main_window.h"

namespace qi::ui::test {
namespace {

// A control's text.
[[nodiscard]] std::wstring TextOf(HWND window) {
  std::wstring text(static_cast<std::size_t>(GetWindowTextLengthW(window)) + 1, L'\0');
  text.resize(static_cast<std::size_t>(
      std::max(GetWindowTextW(window, text.data(), static_cast<int>(text.size())), 0)));
  return text;
}

// Long enough for a command's state to reach the dialog.
constexpr std::chrono::milliseconds kSettle{100};

class SymbolsDialogTest : public GuiTest {
 protected:
  [[nodiscard]] SymbolsDialog* dialog() { return app().window().symbols().dialog(); }
  void OpenDialog() {
    Command(static_cast<int>(CommandId::kSymbols));
    ASSERT_TRUE(Pump([this] { return dialog() != nullptr; }));
  }
  // Presses a dialog's button as its WM_COMMAND.
  void Click(int id) {
    static_cast<void>(SendMessageW(dialog()->hwnd(), WM_COMMAND, static_cast<WPARAM>(id), 0));
  }
  void Type(HWND edit, const std::wstring& text) {
    static_cast<void>(SetWindowTextW(edit, text.c_str()));
  }
};

TEST_F(SymbolsDialogTest, OpensWithTheChoiceInForceAndFillsInMicrosoftsServer) {
  Start();
  OpenDialog();
  const services::SymbolChoice choice = dialog()->Choice();
  EXPECT_EQ(choice.server, L"");
  EXPECT_TRUE(choice.cache.ends_with(L"\\Symbols")) << choice.cache;
  Click(SymbolsDialog::kMicrosoftId);
  EXPECT_EQ(TextOf(dialog()->server()), std::wstring(services::kMicrosoftSymbolServer));
  EXPECT_FALSE(app().symbols().state().enablement.enabled(controllers::SymbolsCommand::kOpen))
      << "one dialog at a time";
  Click(IDCANCEL);
  ASSERT_TRUE(Pump([this] { return dialog() == nullptr; }));
  EXPECT_EQ(app().symbols().state().open, false);
}

TEST_F(SymbolsDialogTest, OkRefusesAnHttpUrlAndStaysOpen) {
  Start();
  OpenDialog();
  Type(dialog()->server(), L"http://mock-host/symbols");
  Click(IDOK);
  PumpFor(kSettle);
  ASSERT_NE(dialog(), nullptr);
  EXPECT_EQ(TextOf(dialog()->result()), L"The server URL must start with https://.");
  Click(IDCANCEL);
  ASSERT_TRUE(Pump([this] { return dialog() == nullptr; }));
}

TEST_F(SymbolsDialogTest, OkSavesTheChoiceAndTheFirstServerGivesANotice) {
  Start();
  OpenDialog();
  Type(dialog()->server(), L"  https://mock-host/symbols ");
  Click(IDOK);
  ASSERT_TRUE(Pump([this] { return dialog() == nullptr; }));
  EXPECT_EQ(app().symbols().state().open, false);
  ASSERT_TRUE(Pump([this] {
    return TextOf(app().window().notice()) ==
           L"Symbol requests now go to https://mock-host/symbols.";
  }));
  OpenDialog();
  EXPECT_EQ(dialog()->Choice().server, L"https://mock-host/symbols");
  Click(IDCANCEL);
  ASSERT_TRUE(Pump([this] { return dialog() == nullptr; }));
}

// Without a symbol engine the Test fails at once; the busy count is back to 0, and the dialog
// says why.
TEST_F(SymbolsDialogTest, TestReportsInTheDialog) {
  Start();
  Settle();
  OpenDialog();
  Click(SymbolsDialog::kTestId);
  ASSERT_TRUE(Pump([this] { return TextOf(dialog()->result()).starts_with(L"Test failed: "); }));
  EXPECT_TRUE(TextOf(dialog()->result()).contains(L"no symbol engine"));
  ASSERT_TRUE(Pump([this] { return app().symbols().state().busy_count == 0; }));
  EXPECT_NE(IsWindowEnabled(dialog()->test()), FALSE);
  EXPECT_EQ(IsWindowEnabled(dialog()->stop()), FALSE);
  Click(IDCANCEL);
  ASSERT_TRUE(Pump([this] { return dialog() == nullptr; }));
}

TEST_F(SymbolsDialogTest, ARefusedCacheFolderRunsNothing) {
  Start();
  OpenDialog();
  Type(dialog()->cache(), L"relative\\folder");
  Click(SymbolsDialog::kClearId);
  PumpFor(kSettle);
  EXPECT_EQ(TextOf(dialog()->result()),
            L"The cache folder must be a full path on a drive, such as C:\\Symbols.");
  EXPECT_EQ(app().symbols().state().busy_count, 0U);
  Click(IDCANCEL);
  ASSERT_TRUE(Pump([this] { return dialog() == nullptr; }));
}

TEST_F(SymbolsDialogTest, ACacheFolderNotCreatedSaysWhatToDoAndFits) {
  Start();
  OpenDialog();
  const HWND result = dialog()->result();
  dialog()->Show({.open = true,
                  .outcome = {.kind = controllers::SymbolsOutcomeKind::kCacheNotCreated},
                  .enablement = {}});
  const std::wstring text = TextOf(result);
  EXPECT_EQ(text,
            L"The cache folder is missing, and QInternals does not create it there as "
            L"administrator. Select Open once when QInternals runs without administrator "
            L"rights, or choose a folder in your user profile.");
  RECT room{};
  static_cast<void>(GetClientRect(result, &room));
  RECT needed = room;
  const wil::unique_hdc_window dc = wil::GetDC(result);
  const auto font =
      wil::SelectObject(dc.get(), std::bit_cast<HFONT>(SendMessageW(result, WM_GETFONT, 0, 0)));
  static_cast<void>(DrawTextW(dc.get(), text.c_str(), -1, &needed, DT_CALCRECT | DT_WORDBREAK));
  EXPECT_LE(needed.bottom, room.bottom);
  Click(IDCANCEL);
  ASSERT_TRUE(Pump([this] { return dialog() == nullptr; }));
}

// A field change clears a result that no longer matches the fields.
TEST_F(SymbolsDialogTest, AFieldChangeClearsTheResult) {
  Start();
  OpenDialog();
  Type(dialog()->server(), L"http://mock-host/symbols");
  Click(IDOK);
  ASSERT_TRUE(Pump([this] { return !TextOf(dialog()->result()).empty(); }));
  Type(dialog()->server(), L"https://mock-host/symbols");
  ASSERT_TRUE(Pump([this] { return TextOf(dialog()->result()).empty(); }));
  Click(IDCANCEL);
  ASSERT_TRUE(Pump([this] { return dialog() == nullptr; }));
}

// Open checks the cache folder only: a server field without a scheme does not stop it.
TEST_F(SymbolsDialogTest, OpenIgnoresTheServerField) {
  Start();
  OpenDialog();
  const std::wstring cache = dialog()->Choice().cache;
  Type(dialog()->server(), L"msdl.microsoft.com");
  Click(SymbolsDialog::kOpenId);
  ASSERT_TRUE(Pump([this, &cache] {
    const std::vector<std::wstring> opened = launcher().opened();
    return !opened.empty() &&
           CompareStringOrdinal(opened.back().c_str(), -1, cache.c_str(), -1, TRUE) == CSTR_EQUAL;
  }));
  Click(IDCANCEL);
  ASSERT_TRUE(Pump([this] { return dialog() == nullptr; }));
}

TEST_F(SymbolsDialogTest, ThemeSwitchesWithTheDialogOpen) {
  Start();
  OpenDialog();
  Command(static_cast<int>(CommandId::kThemeDark));
  ASSERT_TRUE(Pump([this] { return app().theme().dark(); }));
  PumpFor(kSettle);
  ASSERT_NE(dialog(), nullptr);
  Click(IDCANCEL);
  ASSERT_TRUE(Pump([this] { return dialog() == nullptr; }));
}

}  // namespace
}  // namespace qi::ui::test
