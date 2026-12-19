// The Processes tab tests' fixture: GuiTest with the list's cells, selection, header clicks and
// keys.

#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gui_fixture.h"
#include "mock_processes.h"
#include "qi/enrich/file_facts.h"
#include "qi/settings/settings.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/highlight.h"
#include "qi/ui/dialog.h"
#include "qi/ui/main_window.h"
#include "qi/ui/processes_page.h"

namespace qi::ui::test {

using snapshot::ProcessColumn;

// More rows than any screen shows.
inline constexpr std::size_t kManyRows = 2000;
inline constexpr std::chrono::milliseconds kFastTimer{20};
inline constexpr std::chrono::milliseconds kUpdateTimer{100};

class ProcessesTabTest : public GuiTest {
 protected:
  // Starts with `processes` shown after two snapshots, so the rates are known.
  void StartWith(std::vector<MockProcess> processes,
                 settings::ThemeSetting theme = settings::ThemeSetting::kLight) {
    this->processes().Set(std::move(processes));
    Start(theme);
    TakeSnapshot();
    TakeSnapshot();
  }
  // The path a check of the file at `path` opens.
  [[nodiscard]] static std::wstring Checked(std::wstring_view path) {
    return std::wstring(L"\\\\?\\").append(path);
  }
  // Gives mockpacked.exe's file the sign of a packer.
  void PackTheMock() {
    files().Set(Checked(kPackedPath), {.id = 1, .packed = enrich::PackedSign{.section = L"UPX0"}});
  }
  // StartWith, then every highlight on, whatever its default.
  void StartWithEveryHighlight(std::vector<MockProcess> processes,
                               settings::ThemeSetting theme = settings::ThemeSetting::kLight) {
    StartWith(std::move(processes), theme);
    snapshot::HighlightPalette palette = app().processes().state().highlights;
    for (const snapshot::HighlightCategory category : snapshot::kHighlightCategories) {
      palette.Switch(category, true);
    }
    if (palette != app().processes().state().highlights) {
      app().processes().SetHighlights(palette);
      TakeSnapshot();  // With the columns the added ones read.
    }
  }
  [[nodiscard]] HWND list() { return page().list(); }
  [[nodiscard]] int RowCount() { return ListView_GetItemCount(list()); }
  // The list's text of one cell, as it asks the page for it.
  [[nodiscard]] std::wstring Cell(int row, ProcessColumn column) {
    constexpr std::size_t kCellLength = 256;
    std::array<wchar_t, kCellLength> text{};
    LVITEMW item{};
    item.iSubItem = page().columns().IndexOf(column);
    item.pszText = text.data();
    item.cchTextMax = static_cast<int>(text.size());
    static_cast<void>(SendMessageW(list(), LVM_GETITEMTEXTW, static_cast<WPARAM>(row),
                                   std::bit_cast<LPARAM>(&item)));
    return text.data();
  }
  // The fill of `column` in `captured`, at the cell's top left corner, inside its text margin.
  [[nodiscard]] COLORREF Fill(const CapturedWindow& captured, int row, ProcessColumn column) {
    RECT cell{.left = LVIR_LABEL, .top = page().columns().IndexOf(column), .right = 0, .bottom = 0};
    static_cast<void>(SendMessageW(list(), LVM_GETSUBITEMRECT, static_cast<WPARAM>(row),
                                   std::bit_cast<LPARAM>(&cell)));
    POINT at{.x = cell.left + 2, .y = cell.top + 2};
    static_cast<void>(ClientToScreen(list(), &at));
    return captured.At(at);
  }
  // The names of every row, in order.
  [[nodiscard]] std::vector<std::wstring> Names() {
    std::vector<std::wstring> names(static_cast<std::size_t>(RowCount()));
    for (int i = 0; std::wstring& name : names) {
      name = Cell(i++, ProcessColumn::kName);
    }
    return names;
  }
  // Where `name` is; -1 when absent.
  [[nodiscard]] int RowOf(const std::wstring& name) {
    const std::vector<std::wstring> names = Names();
    const auto found = std::ranges::find(names, name);
    return found == names.end() ? -1 : static_cast<int>(found - names.begin());
  }
  [[nodiscard]] int Selected() { return ListView_GetNextItem(list(), -1, LVNI_SELECTED); }
  // A header click, as the list reports it to its parent.
  void ClickHeader(ProcessColumn column) {
    NMLISTVIEW click{};
    click.hdr = {.hwndFrom = list(),
                 .idFrom = static_cast<UINT_PTR>(GetDlgCtrlID(list())),
                 .code = static_cast<UINT>(LVN_COLUMNCLICK)};
    click.iItem = -1;
    click.iSubItem = page().columns().IndexOf(column);
    static_cast<void>(SendMessageW(page().hwnd(), WM_NOTIFY, static_cast<WPARAM>(click.hdr.idFrom),
                                   std::bit_cast<LPARAM>(&click)));
  }
  // Presses `key` on `window` through the message loop's steps, with Ctrl down on request; `held`
  // sends the auto-repeat of a key already down.
  void Press(HWND window, WORD key, bool control, bool held = false) {
    constexpr std::size_t kKeys = 256;
    constexpr BYTE kKeyDown = 0x80;
    std::array<BYTE, kKeys> before{};
    static_cast<void>(GetKeyboardState(before.data()));
    std::array<BYTE, kKeys> keys{};
    keys.at(VK_CONTROL) = control ? kKeyDown : 0;
    static_cast<void>(SetKeyboardState(keys.data()));
    MSG message{};
    message.hwnd = window;
    message.message = WM_KEYDOWN;
    message.wParam = key;
    constexpr LPARAM kWasDown = 0x40000000;
    message.lParam = held ? LPARAM{1} | kWasDown : LPARAM{1};
    if (!app().PreTranslate(message)) {
      static_cast<void>(TranslateMessage(&message));
      static_cast<void>(DispatchMessageW(&message));
    }
    static_cast<void>(SetKeyboardState(before.data()));
  }
  // Switches the theme through its menu command and lets the deferred tasks run.
  void SwitchTheme(bool dark) {
    Command(static_cast<int>(dark ? CommandId::kThemeDark : CommandId::kThemeLight));
    ASSERT_TRUE(Pump([this, dark] { return app().theme().dark() == dark; }));
    Quiesce();
  }
  // Opens one of the tab's dialogs through its menu command.
  void Open(CommandId command) {
    Command(static_cast<int>(command));
    ASSERT_TRUE(Pump([this] { return app().window().processes_dialog() != nullptr; }));
  }
  // Presses a dialog's button as its WM_COMMAND.
  void Click(Dialog& dialog, int id) {
    static_cast<void>(SendMessageW(dialog.hwnd(), WM_COMMAND, static_cast<WPARAM>(id), 0));
  }
  // Pumps until no arrangement is in flight and `shown` holds.
  [[nodiscard]] bool Arranged(const std::function<bool()>& shown) {
    return Pump([this, &shown] { return app().processes().busy_count() == 0 && shown(); });
  }
};

}  // namespace qi::ui::test
