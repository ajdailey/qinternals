// What the Processes tab's list asks of the page while it paints or a client reads it: each row's
// text, icons, indent, colors and description, looked up in the arranged rows; the rows on screen
// the background work is for; and the row's context menu.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/common/process_key.h"
#include "qi/controllers/processes_controller.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/text.h"
#include "qi/services/settings_service.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/file_facts_map.h"
#include "qi/snapshot/highlight.h"
#include "qi/ui/processes_page.h"
#include "qi/ui/report_list.h"
#include "qi/ui/row_colors.h"
#include "qi/ui/strings.h"
#include "qi/ui/theme.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {
namespace {

using snapshot::ArrangedRow;
using snapshot::ProcessColumn;
using snapshot::ProcessLayout;
using snapshot::ProcessRow;

// Deeper rows keep this indent; the row's description still names its level.
constexpr std::uint32_t kDeepestIndent = 32;

}  // namespace

void ProcessesPage::OnContextMenu(POINT screen) {
  if (controller_ == nullptr) {
    return;
  }
  const int index = ContextMenuRow(list_, screen);  // Selects the row: the selection follows.
  const ProcessRow* const process = ProcessAt(index);
  if (process == nullptr) {
    return;
  }
  // Copied now: the rows can change while the menu is open.
  const ProcessRow row = *process;
  const bool has_file = !controllers::FileOf(row).empty();
  const bool enabled = state_.enablement.enabled(controllers::ProcessCommand::kLowerPane);
  const auto show = [this](services::LowerView view) {
    if (controller_ != nullptr) {
      controller_->ShowLowerPane(view);
    }
  };
  std::vector<ContextItem> items{
      {{.text = IDS_MENU_SHOW_HANDLES,
        .enabled = enabled,
        .task = L"Show Handles",
        .run = [&show] { show(services::LowerView::kHandles); }},
       {.text = IDS_MENU_SHOW_MODULES, .enabled = enabled, .task = L"Show Modules", .run = [&show] {
          show(services::LowerView::kModules);
        }}}};
  if (has_file) {
    items.push_back({.text = IDS_MENU_VERIFY_SIGNATURE,
                     .enabled = verify_enabled_ && verify_enabled_(),
                     .task = L"Verify Signature",
                     .run = [this, &row] {
                       if (controller_ != nullptr) {
                         controller_->VerifySignature(row);
                       }
                     }});
  }
  ShowContextMenu(*context_.dispatcher, hwnd(), screen, items);
}

void ProcessesPage::RequestIcons() {
  if (icons_queued_) {
    return;
  }
  context_.dispatcher->Defer(L"visible icons", [this, alive = std::weak_ptr<int>(alive_)] {
    if (alive.expired()) {
      return;
    }
    icons_queued_ = false;
    const int top = ListView_GetTopIndex(list_);
    const int shown = ListView_GetCountPerPage(list_) + 1;  // A row cut off at the bottom too.
    std::vector<std::wstring> paths;
    std::vector<ProcessKey> on_screen;
    for (int i = top; i < top + shown; ++i) {
      const ProcessRow* process = ProcessAt(i);
      if (process != nullptr) {
        on_screen.push_back(process->key);
      }
      if (process != nullptr && process->image_path && *process->image_path) {
        paths.push_back(**process->image_path);
      }
    }
    icons_.Show(paths);
    if (controller_ != nullptr) {
      controller_->ShowOnScreen(std::move(on_screen));
    }
  });
  icons_queued_ = true;
}

const ArrangedRow* ProcessesPage::RowAt(int index) const {
  return rows_ && index >= 0 && std::cmp_less(index, rows_->rows.size())
             ? &rows_->rows.at(static_cast<std::size_t>(index))
             : nullptr;
}

const ProcessRow* ProcessesPage::ProcessAt(int index) const {
  const ArrangedRow* row = RowAt(index);
  return row != nullptr ? &rows_->Process(*row) : nullptr;
}

const enrich::FileFacts* ProcessesPage::FactsOf(const ProcessRow& process) const {
  return snapshot::FindFacts(state_.files.get(), {.process = process.key});
}

std::wstring ProcessesPage::DescribeRow(int index) const {
  const ArrangedRow* row = RowAt(index);
  if (row == nullptr) {
    return {};
  }
  const ProcessRow& process = rows_->Process(*row);
  const enrich::FileFacts* file = FactsOf(process);
  const enrich::PackedSign* packed = row->highlight == snapshot::HighlightCategory::kPacked
                                         ? snapshot::PackedSignIn(file)
                                         : nullptr;
  std::wstring text;
  for (const std::wstring& part :
       {state_.order.layout == ProcessLayout::kTree ? Format(IDS_ROW_LEVEL, row->depth + 1)
                                                    : std::wstring(),
        packed != nullptr ? PackedText(*packed, words_) : CategoryWord(row->highlight, words_),
        StateReason(process, state_.highlights, words_, rows_->DotNetOf(process.key), file),
        state_.columns.Shows(ProcessColumn::kSigner) ? SignerReason(process, file)
                                                     : std::wstring()}) {
    if (!part.empty()) {
      text.append(text.empty() ? L"" : L", ").append(part);
    }
  }
  return text;
}

std::wstring ProcessesPage::SignerReason(const ProcessRow& process,
                                         const enrich::FileFacts* file) const {
  if (file != nullptr && file->signature) {
    return {};
  }
  if (process.image_path && !*process.image_path) {
    return Filled(words_.file_unread, process.image_path->error().ToString());
  }
  if (controllers::FileOf(process).empty()) {
    return {};
  }
  if (!state_.verify_signatures) {
    return words_.signatures_off;
  }
  return std::ranges::binary_search(state_.files_stopped,
                                    snapshot::FileRowKey{.process = process.key})
             ? words_.signature_stopped
             : words_.signature_checking;
}

int ProcessesPage::FindRow(const std::wstring& text, int start) const {
  const int count = rows_ ? static_cast<int>(rows_->rows.size()) : 0;
  for (int i = 0; i < count && !text.empty(); ++i) {
    const int row = (std::max(start, 0) + i) % count;
    const ProcessRow* process = ProcessAt(row);
    if (process != nullptr &&
        native::EqualsIgnoringCase(
            std::wstring_view(snapshot::ShownName(*process, words_.names)).substr(0, text.size()),
            text)) {
      return row;
    }
  }
  return -1;
}

void ProcessesPage::OnDisplayInfo(LVITEMW& item) const {
  const ArrangedRow* row = RowAt(item.iItem);
  const ProcessRow* process = ProcessAt(item.iItem);
  if (row == nullptr || process == nullptr) {
    return;  // A row of a longer list, asked for while the count changes.
  }
  const std::optional<ProcessColumn> column = columns_.At(item.iSubItem);
  if ((item.mask & LVIF_TEXT) != 0 && item.pszText != nullptr && item.cchTextMax > 0 && column) {
    const std::wstring text =
        CellText(*process, *column, words_,
                 {.file = FactsOf(*process),
                  .physical_bytes = rows_->physical_bytes,
                  .traffic_status = state_.traffic.status,
                  .traffic = state_.traffic_in_rows ? rows_->traffic.get() : nullptr,
                  .disk_status = state_.disk_counters.status,
                  .disk = state_.disk_in_rows ? rows_->disk.get() : nullptr});
    static_cast<void>(wcsncpy_s(item.pszText, static_cast<std::size_t>(item.cchTextMax),
                                text.c_str(), _TRUNCATE));
  }
  if ((item.mask & LVIF_IMAGE) != 0) {
    item.iImage =
        process->image_path && *process->image_path ? icons_.IndexOf(**process->image_path) : 0;
  }
  if ((item.mask & LVIF_STATE) != 0) {
    item.state = (item.state & ~UINT{LVIS_STATEIMAGEMASK}) |
                 INDEXTOSTATEIMAGEMASK(static_cast<UINT>(row->highlight));
  }
  if ((item.mask & LVIF_INDENT) != 0) {
    item.iIndent = static_cast<int>(std::min(row->depth, kDeepestIndent));
  }
}

void ProcessesPage::FillColumns(int index, HDC dc, COLORREF fill) const {
  RECT row{};
  RECT label{};
  RECT name{};  // The Process column, from the row's left edge.
  if (ListView_GetItemRect(list_, index, &row, LVIR_BOUNDS) == FALSE ||
      ListView_GetItemRect(list_, index, &label, LVIR_LABEL) == FALSE ||
      Header_GetItemRect(ListView_GetHeader(list_), 0, &name) == FALSE) {
    return;
  }
  // The list fills the label itself: from its middle on, the edge at the icon stays the list's.
  RECT part = row;
  part.left = (label.left + label.right) / 2;
  FillSolid(dc, part, fill);
  if (name.left > 0) {  // Columns shown before the Process column.
    part = row;
    part.right = row.left + name.left;
    FillSolid(dc, part, fill);
  }
}

LRESULT ProcessesPage::OnCustomDraw(NMLVCUSTOMDRAW& draw) const {
  if (draw.nmcd.dwDrawStage == CDDS_PREPAINT) {
    return CDRF_NOTIFYITEMDRAW;
  }
  const ArrangedRow* row = RowAt(static_cast<int>(draw.nmcd.dwItemSpec));
  if (row == nullptr) {
    return CDRF_DODEFAULT;
  }
  const Palette& palette = context_.theme->palette();
  CellColors colors = RowColors(*row, palette, state_.highlights);
  const bool cell = draw.nmcd.dwDrawStage == (CDDS_SUBITEM | CDDS_ITEMPREPAINT);
  if (cell) {
    const std::optional<ProcessColumn> column = columns_.At(draw.iSubItem);
    const bool blank = (column == ProcessColumn::kNetwork && !state_.traffic_in_rows) ||
                       (column == ProcessColumn::kDisk && !state_.disk_in_rows);
    if (column && !blank) {
      colors = ShadedColors(*row, *column, palette, colors);
    }
  } else if (draw.nmcd.dwDrawStage != CDDS_ITEMPREPAINT) {
    return CDRF_DODEFAULT;
  }
  // Once dark, a list leaves the width of the dark theme's column lines unfilled under Light too.
  // Not under Dark, where the lines show; a selected row is the list's own.
  if (!cell && !palette.dark && row->highlight != snapshot::HighlightCategory::kNone &&
      ListView_GetItemState(list_, draw.nmcd.dwItemSpec, LVIS_SELECTED) == 0) {
    FillColumns(static_cast<int>(draw.nmcd.dwItemSpec), draw.nmcd.hdc, colors.fill);
  }
  draw.clrText = colors.text;
  draw.clrTextBk = colors.fill;
  return CDRF_NEWFONT | (!cell && state_.heatmap ? CDRF_NOTIFYSUBITEMDRAW : 0);
}

}  // namespace qi::ui
