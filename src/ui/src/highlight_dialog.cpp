#include "qi/ui/highlight_dialog.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <array>
#include <bit>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>

#include "qi/snapshot/arranged_rows.h"
#include "qi/ui/check_list.h"
#include "qi/ui/row_colors.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {
namespace {

using snapshot::HighlightCategory;

// Posted by Change Color: the chooser runs a message loop, so it starts from a message of its own,
// outside the WM_COMMAND's timed task.
constexpr UINT kChooseMessage = WM_APP + 1;
constexpr int kSampleColumn = 1;
// snapshot::kHighlightCategories' labels, in order.
constexpr std::array<int, snapshot::kHighlightCategories.size()> kLabels{
    IDS_CATEGORY_EXITING, IDS_CATEGORY_NEW,      IDS_CATEGORY_SUSPENDED, IDS_CATEGORY_PROTECTED,
    IDS_CATEGORY_PACKED,  IDS_CATEGORY_PACKAGED, IDS_CATEGORY_JOB,       IDS_CATEGORY_SERVICE,
    IDS_CATEGORY_DOTNET,  IDS_CATEGORY_OWN};

// The category of the list's row; nullopt past the end.
[[nodiscard]] std::optional<HighlightCategory> CategoryAt(std::ptrdiff_t row) {
  return row >= 0 && static_cast<std::size_t>(row) < snapshot::kHighlightCategories.size()
             ? std::optional(snapshot::kHighlightCategories.at(static_cast<std::size_t>(row)))
             : std::nullopt;
}

}  // namespace

void HighlightColorsDialog::OnCreate() {
  list_ = AddControl(WC_LISTVIEWW, Text(IDS_HIGHLIGHT_LIST), kChoiceListStyle, kListId);
  change_ =
      AddControl(L"BUTTON", Text(IDS_BUTTON_CHANGE_COLOR), WS_TABSTOP | BS_PUSHBUTTON, kChangeId);
  ok_ = AddControl(L"BUTTON", Text(IDS_BUTTON_OK), WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK);
  cancel_ = AddControl(L"BUTTON", Text(IDS_BUTTON_CANCEL), WS_TABSTOP | BS_PUSHBUTTON, IDCANCEL);
  PrepareChoiceList(list_, true);
  AddChoiceColumn(list_, 0);
  AddChoiceColumn(list_, 0);
  sample_ = Text(IDS_HIGHLIGHT_SAMPLE);
  for (int row = 0; const HighlightCategory category : snapshot::kHighlightCategories) {
    AddChoice(list_, Text(kLabels.at(static_cast<std::size_t>(row))));
    ListView_SetItemText(list_, row, kSampleColumn, sample_.data());
    ListView_SetCheckState(list_, row, palette_.on(category) ? TRUE : FALSE);
    ++row;
  }
  ListView_SetItemState(list_, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
  static_cast<void>(SetFocus(list_));
}

void HighlightColorsDialog::Layout(const RECT& client) {
  const int margin = 2 * metrics().gap;
  const int buttons = LayoutButtons(client, {change_, ok_, cancel_});
  static_cast<void>(
      MoveWindow(list_, margin, margin, client.right - (2 * margin), buttons - (2 * margin), TRUE));
  RECT inside{};
  static_cast<void>(GetClientRect(list_, &inside));
  static_cast<void>(ListView_SetColumnWidth(list_, 0, inside.right / 2));
  static_cast<void>(
      ListView_SetColumnWidth(list_, kSampleColumn, inside.right - (inside.right / 2)));
}

bool HighlightColorsDialog::OnCommand(int id, int /*code*/) {
  if (id == kChangeId) {
    static_cast<void>(PostMessageW(hwnd(), kChooseMessage, 0, 0));
    return true;
  }
  if (id == IDOK && callbacks_.apply) {
    for (int row = 0; const HighlightCategory category : snapshot::kHighlightCategories) {
      palette_.Switch(category, ListView_GetCheckState(list_, row++) != FALSE);
    }
    callbacks_.apply(palette_);
  }
  return false;  // OK and Cancel close the dialog.
}

LRESULT HighlightColorsDialog::Handle(UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == kChooseMessage) {
    ChangeColor();
    return 0;
  }
  return Dialog::Handle(message, wparam, lparam);
}

void HighlightColorsDialog::ChangeColor() {
  const auto category = CategoryAt(ListView_GetNextItem(list_, -1, LVNI_SELECTED));
  if (!category) {
    return;
  }
  const bool dark = context().theme->dark();
  const std::weak_ptr<int> alive(alive_);
  const std::optional<snapshot::Rgb> chosen =
      chooser_->Choose(hwnd(), palette_.color(*category, dark), *context().modals);
  if (alive.expired() || hwnd() == nullptr || !chosen) {
    return;  // The session can have ended inside the chooser's loop.
  }
  palette_.SetColor(*category, dark, *chosen);
  static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
}

LRESULT HighlightColorsDialog::OnNotify(LPARAM lparam) {
  const NMHDR& header = *std::bit_cast<const NMHDR*>(lparam);
  if (header.hwndFrom != list_ || header.code != NM_CUSTOMDRAW) {
    return 0;
  }
  auto& draw = *std::bit_cast<NMLVCUSTOMDRAW*>(lparam);
  if (draw.nmcd.dwDrawStage == CDDS_PREPAINT) {
    return CDRF_NOTIFYITEMDRAW;
  }
  if (draw.nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
    return CDRF_NOTIFYSUBITEMDRAW;
  }
  if (draw.nmcd.dwDrawStage != (CDDS_SUBITEM | CDDS_ITEMPREPAINT)) {
    return CDRF_DODEFAULT;
  }
  if (draw.iSubItem == kSampleColumn) {
    return DrawSample(draw.nmcd.hdc, static_cast<int>(draw.nmcd.dwItemSpec));
  }
  const Palette& palette = context().theme->palette();
  draw.clrText = palette.text;
  draw.clrTextBk = palette.field;
  return CDRF_NEWFONT;
}

LRESULT HighlightColorsDialog::DrawSample(HDC dc, int row) const {
  RECT cell{.left = LVIR_BOUNDS, .top = kSampleColumn, .right = 0, .bottom = 0};
  if (SendMessageW(list_, LVM_GETSUBITEMRECT, static_cast<WPARAM>(row),
                   std::bit_cast<LPARAM>(&cell)) == FALSE) {
    return CDRF_DODEFAULT;
  }
  snapshot::ArrangedRow sample;
  sample.highlight = CategoryAt(row).value_or(HighlightCategory::kNone);
  const CellColors colors = RowColors(sample, context().theme->palette(), palette_);
  const COLORREF text = SetTextColor(dc, colors.text);
  const int mode = SetBkMode(dc, TRANSPARENT);
  // The list draws the next row with this DC.
  const auto restored = wil::scope_exit([dc, text, mode]() noexcept {
    static_cast<void>(SetTextColor(dc, text));
    static_cast<void>(SetBkMode(dc, mode));
  });
  FillSolid(dc, cell, colors.fill);
  cell.left += metrics().gap;
  static_cast<void>(
      DrawTextW(dc, sample_.c_str(), static_cast<int>(sample_.size()), &cell,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS));
  return CDRF_SKIPDEFAULT;  // The list would fill it as the rest of a selected or hot row.
}

void HighlightColorsDialog::OnThemeChanged() {
  static_cast<void>(SetWindowTextW(
      hwnd(), Text(context().theme->dark() ? IDS_HIGHLIGHT_TITLE_DARK : IDS_HIGHLIGHT_TITLE_LIGHT)
                  .c_str()));
}

void HighlightColorsDialog::OnClosed() {
  if (callbacks_.closed) {
    callbacks_.closed();
  }
}

}  // namespace qi::ui
