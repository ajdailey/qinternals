// The accessible names Narrator reads: each toolbar button, each tab, the status row's notice and
// new-warnings marker, the filter and the process list, each row's description, the header items
// with their totals, the Handles tab's Find bar and list with a nameless row's reason, and the rows
// of the dialogs' lists with their check state. A client in this process runs on a worker: one on
// the UI thread would wait on its own windows.

#include <gtest/gtest.h>
#include <objbase.h>
#include <oleauto.h>
#include <propvarutil.h>
#include <uiautomation.h>
#include <wil/com.h>
#include <wil/resource.h>
#include <windows.h>
// commctrl.h needs windows.h first.
#include <commctrl.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "gui_fixture.h"
#include "mock_processes.h"
#include "qi/common/process_key.h"
#include "qi/controllers/notice.h"
#include "qi/names/handle_name.h"
#include "qi/services/handle_service.h"
#include "qi/services/module_service.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/highlight.h"
#include "qi/snapshot/module_snapshot.h"
#include "qi/ui/column_dialogs.h"
#include "qi/ui/handles_page.h"
#include "qi/ui/highlight_dialog.h"
#include "qi/ui/main_window.h"
#include "qi/ui/process_cells.h"
#include "qi/ui/strings.h"

namespace qi::ui::test {
namespace {

// What a client reads of one element.
struct Element {
  std::wstring name;
  std::wstring full_description;  // FullDescription.
  std::optional<bool> checked;    // Read on request; nothing when it has no check state.
};
enum class Checks : std::uint8_t { kLeft, kRead };

struct Reading {
  std::mutex mutex;
  bool done = false;
  std::vector<Element> elements;  // The window's element, then its children.
  HRESULT failure = S_OK;
};

[[nodiscard]] std::wstring PropertyText(IUIAutomationElement* item, PROPERTYID property) {
  wil::unique_variant value;
  if (FAILED(item->GetCurrentPropertyValue(property, value.addressof()))) {
    return {};
  }
  return VariantToStringWithDefault(value, L"");
}

// The check state of `item`: the toggle pattern's, its own or of an element in it, else the state
// MSAA gives.
[[nodiscard]] std::optional<bool> CheckState(IUIAutomation* automation,
                                             IUIAutomationElement* item) {
  constexpr LONG kUnread = -1;
  const auto read = [](IUIAutomationElement* from, PROPERTYID property) {
    wil::unique_variant value;
    static_cast<void>(from->GetCurrentPropertyValue(property, value.addressof()));
    return VariantToInt32WithDefault(value, kUnread);
  };
  wil::unique_variant yes;
  wil::com_ptr_nothrow<IUIAutomationCondition> toggles;
  wil::com_ptr_nothrow<IUIAutomationElement> box;
  if (SUCCEEDED(InitVariantFromBoolean(TRUE, yes.addressof())) &&
      SUCCEEDED(automation->CreatePropertyCondition(UIA_IsTogglePatternAvailablePropertyId, yes,
                                                    toggles.put())) &&
      SUCCEEDED(item->FindFirst(TreeScope_Subtree, toggles.get(), box.put())) && box) {
    const LONG state = read(box.get(), UIA_ToggleToggleStatePropertyId);
    return state == kUnread ? std::nullopt : std::optional(state == ToggleState_On);
  }
  const LONG state = read(item, UIA_LegacyIAccessibleStatePropertyId);
  return state == kUnread ? std::nullopt : std::optional((state & STATE_SYSTEM_CHECKED) != 0);
}

// Reads `window`'s UI Automation element and its children's on a worker; the UI thread pumps.
[[nodiscard]] std::vector<Element> ReadElements(workers::Workers& workers, HWND window,
                                                Checks checks = Checks::kLeft) {
  const auto reading = std::make_shared<Reading>();
  static_cast<void>(workers.Submit(
      workers::Pool::kIo, L"uia probe", [reading, window, checks](const std::stop_token& /*stop*/) {
        std::vector<Element> read;
        const HRESULT result = [&read, window, checks] {
          const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
          const auto uninitialize = wil::scope_exit([initialized]() noexcept {
            if (SUCCEEDED(initialized)) {
              CoUninitialize();
            }
          });
          wil::com_ptr_nothrow<IUIAutomation> automation;
          RETURN_IF_FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                            IID_IUIAutomation, automation.put_void()));
          wil::com_ptr_nothrow<IUIAutomationElement> element;
          RETURN_IF_FAILED(automation->ElementFromHandle(window, element.put()));
          const auto add = [&read, &automation, checks](IUIAutomationElement* item) {
            wil::unique_bstr name;
            if (SUCCEEDED(item->get_CurrentName(name.put()))) {
              read.push_back({.name = name ? name.get() : L"",
                              .full_description = PropertyText(item, UIA_FullDescriptionPropertyId),
                              .checked = checks == Checks::kRead
                                             ? CheckState(automation.get(), item)
                                             : std::nullopt});
            }
          };
          add(element.get());
          wil::com_ptr_nothrow<IUIAutomationCondition> all;
          RETURN_IF_FAILED(automation->CreateTrueCondition(all.put()));
          wil::com_ptr_nothrow<IUIAutomationElementArray> children;
          RETURN_IF_FAILED(element->FindAll(TreeScope_Children, all.get(), children.put()));
          int count = 0;
          RETURN_IF_FAILED(children->get_Length(&count));
          for (int i = 0; i < count; ++i) {
            wil::com_ptr_nothrow<IUIAutomationElement> child;
            RETURN_IF_FAILED(children->GetElement(i, child.put()));
            add(child.get());
          }
          return S_OK;
        }();
        const std::scoped_lock lock(reading->mutex);
        reading->elements = std::move(read);
        reading->failure = result;
        reading->done = true;
      }));
  EXPECT_TRUE(Pump([&reading] {
    const std::scoped_lock lock(reading->mutex);
    return reading->done;
  }));
  const std::scoped_lock lock(reading->mutex);
  EXPECT_EQ(reading->failure, S_OK);
  return reading->elements;
}

[[nodiscard]] std::vector<std::wstring> ReadNames(workers::Workers& workers, HWND window) {
  std::vector<std::wstring> names;
  for (Element& element : ReadElements(workers, window)) {
    names.push_back(std::move(element.name));
  }
  return names;
}

constexpr int kUnnamedId = static_cast<int>(CommandId::kNewWarnings) + 1;

using UiaNamesTest = GuiTest;

TEST_F(UiaNamesTest, ToolbarTabsAndStatusRowCarryNames) {
  Start();
  const std::vector<std::wstring> toolbar = ReadNames(workers(), app().window().toolbar());
  EXPECT_EQ(toolbar, (std::vector<std::wstring>{
                         L"", L"Open Capture", L"Save Capture", L"Start or Stop Capture",
                         L"Autoscroll", L"Pause Updates", L"Clear", L"Filter", L"Highlight",
                         L"Find Handle or DLL", L"Unlock", L"Properties", L"Kill"}))
      << "the toolbar, then its buttons";
  const std::vector<std::wstring> tabs = ReadNames(workers(), app().window().tabs());
  ASSERT_EQ(tabs.size(), kTabCount + 1);
  EXPECT_EQ(
      std::vector<std::wstring>(tabs.begin() + 1, tabs.end()),
      (std::vector<std::wstring>{L"Processes", L"Activity", L"Handles", L"Modules", L"Network"}));

  app().shell().Notify(controllers::NoticeKind::kDiagnosticsSaved, L"C:\\mock\\d.zip", false);
  log().Write(LogLevel::kWarn, L"test", L"mock warning");
  ASSERT_TRUE(Pump([this] { return IsWindowVisible(app().window().new_warnings()) != FALSE; }));
  const std::vector<std::wstring> notice = ReadNames(workers(), app().window().notice());
  ASSERT_FALSE(notice.empty());
  EXPECT_EQ(notice.front(), L"Diagnostics saved to C:\\mock\\d.zip");
  const std::vector<std::wstring> marker = ReadNames(workers(), app().window().new_warnings());
  ASSERT_FALSE(marker.empty());
  EXPECT_EQ(marker.front(), L"New warnings");
}

TEST_F(UiaNamesTest, TheFilterAndTheListAreNamed) {
  Start();
  const std::vector<std::wstring> filter = ReadNames(workers(), page().filter());
  ASSERT_FALSE(filter.empty());
  EXPECT_EQ(filter.front(), L"Filter processes");
  const std::vector<std::wstring> list = ReadNames(workers(), page().list());
  ASSERT_FALSE(list.empty());
  EXPECT_EQ(list.front(), L"Processes");
}

// Each header item is named by its text, the column's total included.
TEST_F(UiaNamesTest, TheHeaderItemsCarryTheirTotals) {
  Start();
  TakeSnapshot();
  ASSERT_TRUE(Pump([this] {
    TakeSnapshot();
    return app().processes().state().disk.percent.has_value();
  }));
  Quiesce();
  const std::vector<std::wstring> names = ReadNames(workers(), ListView_GetHeader(page().list()));
  EXPECT_TRUE(std::ranges::contains(names, std::wstring(L"I/O - Disk 50%")))
      << ::testing::PrintToString(names);
  EXPECT_TRUE(std::ranges::contains(names, std::wstring(L"PID")));
}

// The Find bar's controls and both handle lists are named; a row whose name could not be read
// describes why.
TEST_F(UiaNamesTest, TheHandlesControlsAreNamedAndANamelessRowSaysWhy) {
  Start();
  SendCommand(static_cast<int>(CommandId::kTab3));  // The Handles page is made with its tab.
  HandlesPage& handles = app().window().handles_page();
  ASSERT_TRUE(Pump([&handles] { return handles.named(); }));
  const auto first = [this](HWND window) {
    const std::vector<std::wstring> names = ReadNames(workers(), window);
    return names.empty() ? std::wstring() : names.front();
  };
  EXPECT_EQ(first(handles.find()), L"Find handle name");
  EXPECT_EQ(first(handles.regex()), L"Regular expression");
  EXPECT_EQ(first(handles.type()), L"Handle type");
  EXPECT_EQ(first(handles.auto_refresh()), L"Auto-refresh interval");
  EXPECT_EQ(first(handles.in_modules()), L"Find in modules");
  EXPECT_EQ(first(handles.list()), L"Handles found");
  EXPECT_EQ(first(app().window().handles_pane().list()), L"Handles of the selected process");

  services::FoundHandle denied;
  constexpr ProcessKey kHolder{.pid = 1300, .create_time = 700};
  denied.process = kHolder;
  denied.process_name = L"mockholder.exe";
  denied.type = L"File";
  denied.reason = names::NameReason::kAccessDenied;
  services::FoundHandle named = denied;
  named.process_name = L"mocknamed.exe";
  named.reason = names::NameReason::kNone;
  named.name = L"C:\\mock\\a.txt";
  named.nt_name = named.name;
  // The view alone: no search runs.
  handles.ShowRows(std::make_shared<const std::vector<services::FoundHandle>>(
                       std::vector<services::FoundHandle>{denied, named}),
                   {});
  const std::vector<Element> rows = ReadElements(workers(), handles.list());
  const auto row = [&rows](const std::wstring& name) {
    const auto found = std::ranges::find(rows, name, &Element::name);
    return found == rows.end() ? std::wstring(L"(no row)") : found->full_description;
  };
  EXPECT_EQ(row(L"mockholder.exe"), L"(name unavailable: access denied)");
  EXPECT_EQ(row(L"mocknamed.exe"), L"");
}

// The Modules tab's controls and both module lists are named; a row describes why its process or
// its loader fields could not be read.
TEST_F(UiaNamesTest, TheModulesControlsAreNamedAndARowSaysWhatItLacks) {
  Start();
  SendCommand(static_cast<int>(CommandId::kLowerModules));
  SendCommand(static_cast<int>(CommandId::kTab4));
  ModulesPage& modules = app().window().modules_page();
  ASSERT_TRUE(Pump([&modules] { return modules.named(); }));
  const auto first = [this](HWND window) {
    const std::vector<std::wstring> names = ReadNames(workers(), window);
    return names.empty() ? std::wstring() : names.front();
  };
  EXPECT_EQ(first(modules.find()), L"Find module path");
  EXPECT_EQ(first(modules.regex()), L"Regular expression");
  EXPECT_EQ(first(modules.mapped_views()), L"Mapped views");
  EXPECT_EQ(first(modules.relocated_only()), L"Relocated only");
  EXPECT_EQ(first(modules.verify()), L"Verify");
  EXPECT_EQ(first(modules.unverified_only()), L"Not verified only");
  EXPECT_EQ(first(modules.auto_refresh()), L"Auto-refresh interval");
  EXPECT_EQ(first(modules.list()), L"Modules found");
  EXPECT_EQ(first(app().window().modules_pane().list()), L"Modules of the selected process");

  services::FoundModule failed;
  failed.process_name = L"mockfailed.exe";
  failed.failure = L"mock open";
  services::FoundModule guarded;
  guarded.process_name = L"mockprotected.exe";
  guarded.path = L"C:\\mock\\a.dll";
  guarded.row.loader_reason = snapshot::LoaderReason::kProtected;
  services::FoundModule whole = guarded;
  whole.process_name = L"mockwhole.exe";
  whole.row.loader_reason = snapshot::LoaderReason::kNone;
  // The view alone: no search runs.
  modules.ShowRows(std::make_shared<const std::vector<services::FoundModule>>(
                       std::vector<services::FoundModule>{failed, guarded, whole}),
                   {});
  const std::vector<Element> rows = ReadElements(workers(), modules.list());
  const auto row = [&rows](const std::wstring& name) {
    const auto found = std::ranges::find(rows, name, &Element::name);
    return found == rows.end() ? std::wstring(L"(no row)") : found->full_description;
  };
  EXPECT_EQ(row(L"mockfailed.exe"), L"(modules unavailable: mock open)");
  EXPECT_EQ(row(L"mockprotected.exe"), L"(unavailable: protected process)");
  EXPECT_EQ(row(L"mockwhole.exe"), L"");
}

TEST_F(UiaNamesTest, TheBannerIsNamed) {
  set_elevated(false);
  Start();
  const std::vector<std::wstring> banner = ReadNames(workers(), app().window().banner().hwnd());
  ASSERT_EQ(banner.size(), 4U) << "the banner, its text and two buttons";
  EXPECT_EQ(banner.front(), L"Not elevated");
  EXPECT_TRUE(std::ranges::contains(banner, L"Restart as Administrator"));
  EXPECT_TRUE(std::ranges::contains(banner, L"Hide"));
}

// Each row's description names its level in the tree, its highlight category, and why its state
// could not be read; in a flat list, the last two.
TEST_F(UiaNamesTest, EachRowDescribesItsDepthAndCategory) {
  constexpr ProcessKey kParent{.pid = 800, .create_time = 200};
  constexpr ProcessKey kChild{.pid = 900, .create_time = 300};
  constexpr ProcessKey kDenied{.pid = 1000, .create_time = 400};
  constexpr ProcessKey kDotNet{.pid = 1100, .create_time = 500};
  constexpr ProcessKey kPacked{.pid = 1200, .create_time = 600};
  files().Set(L"\\\\?\\" + std::wstring(kPackedPath),
              {.id = 1, .packed = enrich::PackedSign{.section = L"UPX0"}});
  constexpr std::size_t kNested = 5;
  std::vector<MockProcess> nested(kNested);
  nested.at(4).key = kPacked;
  nested.at(4).name = L"mockpacked.exe";
  nested.at(4).path = std::wstring(kPackedPath);
  nested.at(0).key = kParent;
  nested.at(0).name = L"mockparent.exe";
  nested.at(1).key = kChild;
  nested.at(1).name = L"mockchild.exe";
  nested.at(1).parent = kParent.pid;
  nested.at(1).service = L"mocksvc";
  nested.at(2).key = kDenied;
  nested.at(2).name = L"mockdenied.exe";
  nested.at(2).denied = true;
  nested.at(3).key = kDotNet;
  nested.at(3).name = L"mockdotnet.exe";
  nested.at(3).dot_net = true;
  processes().Set(nested);
  Start();
  TakeSnapshot();
  const auto description = [this](const std::wstring& name) -> std::wstring {
    const std::vector<Element> elements = ReadElements(workers(), page().list());
    const auto row = std::ranges::find(elements, name, &Element::name);
    if (row == elements.end()) {
      ADD_FAILURE() << "no row " << name;
      return {};
    }
    return row->full_description;
  };
  EXPECT_EQ(description(L"mockparent.exe"), L"Tree level 1");
  EXPECT_EQ(description(L"mockchild.exe"), L"Tree level 2, service");
  EXPECT_EQ(description(L"mockdenied.exe"), L"Tree level 1, state not read: access denied");
  ASSERT_TRUE(Pump([&description] {
    return description(L"mockdotnet.exe") == L"Tree level 1, .NET";
  })) << "once the background check found it";
  ASSERT_TRUE(Pump([&description] {
    return description(L"mockpacked.exe") ==
           L"Tree level 1, may be packed: section UPX0 has a name that packers use";
  }));
  // An empty Verified Signer cell says why.
  app().processes().SetColumns(
      snapshot::ColumnLayout().WithShown(std::vector{snapshot::ProcessColumn::kSigner}));
  EXPECT_EQ(description(L"mockparent.exe"),
            L"Tree level 1, signature not checked: Options > Verify Signatures is off");
  SendCommand(static_cast<int>(CommandId::kVerifySignatures));
  const std::wstring checking = description(L"mockparent.exe");
  EXPECT_TRUE(checking == L"Tree level 1, signature being checked" || checking == L"Tree level 1")
      << checking;
  ASSERT_TRUE(Pump([&description] { return description(L"mockparent.exe") == L"Tree level 1"; }))
      << "once its verdict is in";
  EXPECT_TRUE(description(L"mockdenied.exe").contains(L", no file: "))
      << "the image path was not read: " << description(L"mockdenied.exe");
  app().processes().SortBy(snapshot::ProcessColumn::kName);
  ASSERT_TRUE(Pump([this] { return app().processes().busy_count() == 0; }));
  ASSERT_TRUE(Pump([&description] { return description(L"mockchild.exe") == L"service"; }));
  EXPECT_EQ(description(L"mockparent.exe"), L"");
}

// Each row of a longer list has the description of its own index: every row is one level below the
// row above it.
TEST_F(UiaNamesTest, RowsPastTheSixteenthHaveTheirOwnDescription) {
  constexpr std::uint32_t kRows = 40;
  constexpr std::uint32_t kFirstPid = 1000;
  const auto name = [](std::uint32_t row) { return std::format(L"mockrow{:02}.exe", row); };
  std::vector<MockProcess> chain(kRows);
  for (std::uint32_t row = 1; row <= kRows; ++row) {
    MockProcess& process = chain.at(row - 1);
    process.key = {.pid = kFirstPid + row, .create_time = row};
    process.name = name(row);
    process.parent = row == 1 ? 0 : kFirstPid + row - 1;
  }
  processes().Set(chain);
  Start();
  TakeSnapshot();
  app().processes().SetFilter(L"mockrow");  // Leaves the mock system's own rows out.
  ASSERT_TRUE(Pump([this] { return page().rows() && page().rows()->filter == L"mockrow"; }));
  ASSERT_EQ(page().rows()->rows.size(), kRows);
  for (const std::uint32_t row : {1U, 2U, 16U, 17U, kRows}) {
    ListView_EnsureVisible(page().list(), static_cast<int>(row) - 1, FALSE);
    const std::vector<Element> elements = ReadElements(workers(), page().list());
    const auto found = std::ranges::find(elements, name(row), &Element::name);
    ASSERT_NE(found, elements.end()) << "row " << row;
    EXPECT_EQ(found->full_description, std::format(L"Tree level {}", row));
  }
}

// A client reads the rows of the Highlight Colors and the Columns list by their labels, each with
// its check.
TEST_F(UiaNamesTest, TheDialogListsHaveTheirRowsAndChecks) {
  Start();
  const auto open = [this](CommandId command) {
    Command(static_cast<int>(command));
    ASSERT_TRUE(Pump([this] { return app().window().processes_dialog() != nullptr; }));
  };
  const auto expect = [](const std::vector<Element>& elements, const std::wstring& label,
                         bool checked) {
    const auto row = std::ranges::find(elements, label, &Element::name);
    ASSERT_NE(row, elements.end()) << label << " of " << elements.size() << " elements";
    EXPECT_EQ(row->checked, checked) << label;
  };
  snapshot::HighlightPalette palette = app().processes().state().highlights;
  for (const snapshot::HighlightCategory category : snapshot::kHighlightCategories) {
    palette.Switch(category, category != snapshot::HighlightCategory::kJob);
  }
  app().processes().SetHighlights(palette);
  ASSERT_NO_FATAL_FAILURE(open(CommandId::kHighlightColors));
  {
    Dialog& dialog = *app().window().processes_dialog();
    const std::vector<Element> rows =
        ReadElements(workers(), dynamic_cast<HighlightColorsDialog&>(dialog).list(), Checks::kRead);
    for (const wchar_t* label : {L"Exiting", L"New", L"Suspended", L"Protected", L"May be packed",
                                 L"Packaged", L"In a job", L"Service", L".NET", L"Own"}) {
      ASSERT_NO_FATAL_FAILURE(expect(rows, label, std::wstring(label) != L"In a job"));
    }
    dialog.Close();
  }
  ASSERT_TRUE(Pump([this] { return app().window().processes_dialog() == nullptr; }));

  ASSERT_NO_FATAL_FAILURE(open(CommandId::kColumns));
  const HWND list = dynamic_cast<ColumnsDialog&>(*app().window().processes_dialog()).list();
  const std::vector<Element> rows = ReadElements(workers(), list, Checks::kRead);
  const int shown = ListView_GetCountPerPage(list);
  ASSERT_GT(shown, static_cast<int>(snapshot::ProcessColumn::kCompany))
      << "Company, not checked by default, among them";
  for (int i = 0; i < shown; ++i) {
    const ProcessListColumn& column = kProcessColumns.at(static_cast<std::size_t>(i));
    ASSERT_NO_FATAL_FAILURE(
        expect(rows, Text(column.title), app().processes().state().columns.Shows(column.column)));
  }
}

// Planted for the probe: an unnamed toolbar button reads as an empty name, so the check above
// fails on a button that loses its name.
TEST_F(UiaNamesTest, AnUnnamedButtonReadsEmpty) {
  Start();
  const HWND toolbar = app().window().toolbar();
  TBBUTTON button{.iBitmap = 0,
                  .idCommand = kUnnamedId,
                  .fsState = 0,
                  .fsStyle = BTNS_BUTTON,
                  .bReserved = {},
                  .dwData = 0,
                  .iString = -1};
  static_cast<void>(SendMessageW(toolbar, TB_ADDBUTTONSW, 1, std::bit_cast<LPARAM>(&button)));
  const std::vector<std::wstring> names = ReadNames(workers(), toolbar);
  ASSERT_EQ(names.size(), kToolCount + 2);
  EXPECT_EQ(names.back(), L"");
}

}  // namespace
}  // namespace qi::ui::test
