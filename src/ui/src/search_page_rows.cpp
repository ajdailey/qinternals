// The search pages' rows and state: what the list shows of each row, its icons and context menu,
// and what the shared controls show of the controller's state.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ratio>
#include <string>
#include <utility>
#include <vector>

#include "page_controls.h"
#include "qi/controllers/handles_controller.h"
#include "qi/query/regex_error.h"
#include "qi/ui/image_icons.h"
#include "qi/ui/report_list.h"
#include "qi/ui/search_page.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {
namespace {

using detail::SetChecked;
using detail::SetText;

// `time` in local time as 08:14:02; blank when it cannot be converted.
[[nodiscard]] std::wstring TimeOfDayText(std::chrono::system_clock::time_point time) {
  // FILETIME counts 100 ns intervals from 1601-01-01; system_clock counts from 1970-01-01.
  constexpr std::int64_t kFrom1601 = 116444736000000000;
  constexpr unsigned kHighShift = 32;
  constexpr std::uint64_t kLowMask = 0xFFFFFFFFU;
  constexpr std::intmax_t kTicksPerSecond = 10'000'000;
  using Ticks = std::chrono::duration<std::int64_t, std::ratio<1, kTicksPerSecond>>;
  const auto ticks = static_cast<std::uint64_t>(
      std::chrono::duration_cast<Ticks>(time.time_since_epoch()).count() + kFrom1601);
  const FILETIME file{.dwLowDateTime = static_cast<DWORD>(ticks & kLowMask),
                      .dwHighDateTime = static_cast<DWORD>(ticks >> kHighShift)};
  SYSTEMTIME utc{};
  SYSTEMTIME local{};
  if (FileTimeToSystemTime(&file, &utc) == FALSE ||
      SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local) == FALSE) {
    return {};
  }
  return std::format(L"{:02}:{:02}:{:02}", local.wHour, local.wMinute, local.wSecond);
}

// Why `error` refuses a pattern.
[[nodiscard]] std::wstring PatternErrorText(const query::RegexError& error) {
  return Format(IDS_HANDLES_PATTERN_INVALID,
                Text(IDS_HANDLES_PATTERN_PARENTHESIS + static_cast<int>(error.problem)),
                error.offset + 1);
}

}  // namespace

std::optional<std::size_t> SearchPage::RowAt(int index) const {
  const std::size_t rows = RowCount();
  if (index < 0 || std::cmp_greater_equal(index, rows)) {
    return std::nullopt;
  }
  const auto display = static_cast<std::size_t>(index);
  const std::size_t row = display < order_.size() ? order_.at(display) : display;
  return row < rows ? std::optional(row) : std::nullopt;
}

ListRowKeyAt SearchPage::KeyLookup() const {
  return [this](int index) {
    const std::optional<std::size_t> row = RowAt(index);
    return row ? std::optional(KeyOf(*row)) : std::nullopt;
  };
}

void SearchPage::ReplaceRows(const std::function<void()>& take,
                             const std::vector<std::uint32_t>& order) {
  const auto replace = [this, &take, &order] {
    take();
    order_ = order.size() <= RowCount() ? order : std::vector<std::uint32_t>();
  };
  if (list_ == nullptr) {  // Shown when the page is made.
    replace();
    return;
  }
  // A search's first rows can be few: what they lack is restored as its rows arrive, until it ends.
  ListAnchor anchor = ListAnchor::Read(list_, KeyLookup());
  replace();
  SetItemCount();
  anchor.Restore(list_, static_cast<int>(RowCount()), KeyLookup());
  if (anchor.done()) {
    anchor_.reset();
  } else {
    anchor_ = anchor;
  }
}

void SearchPage::RowsAppended() {
  if (list_ == nullptr) {
    return;
  }
  SetItemCount();
  // A selection the user made since the search started wins over the one waiting.
  if (anchor_ && ListView_GetNextItem(list_, -1, LVNI_SELECTED) >= 0) {
    anchor_.reset();
  }
  if (anchor_) {
    anchor_->Restore(list_, static_cast<int>(RowCount()), KeyLookup());
    if (anchor_->done()) {
      anchor_.reset();
    }
  }
}

void SearchPage::ReplaceOrder(const std::vector<std::uint32_t>& order) {
  anchor_.reset();  // Restore requires appended rows only; a new order reads its own anchor.
  if (order.size() > RowCount()) {
    return;
  }
  if (list_ == nullptr) {
    order_ = order;  // Shown when the page is made.
    return;
  }
  ListAnchor anchor = ListAnchor::Read(list_, KeyLookup());
  order_ = order;
  anchor.Restore(list_, static_cast<int>(RowCount()), KeyLookup());
  static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
  RequestIcons();
}

void SearchPage::SetItemCount() {
  static_cast<void>(
      SendMessageW(list_, LVM_SETITEMCOUNT, RowCount(), LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL));
  static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
  RequestIcons();
}

void SearchPage::Render() {
  if (list_ == nullptr) {
    return;  // Shown when the page is made.
  }
  const SearchShown shown = Shown();
  {
    syncing_ = true;
    const auto synced = wil::scope_exit([this]() noexcept { syncing_ = false; });
    ShowShared(shown);
    ShowFilters();
  }
  ShowEnabled(shown.enabled);
  if (shown.arrow != arrow_) {
    arrow_ = shown.arrow;
    ShowSortArrow(list_, arrow_);
  }
  if (shown.nt_paths != nt_paths_) {
    nt_paths_ = shown.nt_paths;
    static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
  }
}

void SearchPage::ShowShared(const SearchShown& shown) {
  SetText(find_, shown.pattern);
  SetChecked(regex_, shown.regex);
  const auto interval = std::ranges::find(controllers::kAutoRefreshIntervals, shown.auto_refresh);
  const LRESULT index = interval - controllers::kAutoRefreshIntervals.begin();
  // An open drop-down keeps its highlight; the next state shows the change.
  if (SendMessageW(auto_refresh_, CB_GETDROPPEDSTATE, 0, 0) == FALSE &&
      SendMessageW(auto_refresh_, CB_GETCURSEL, 0, 0) != index) {
    static_cast<void>(SendMessageW(auto_refresh_, CB_SETCURSEL, static_cast<WPARAM>(index), 0));
  }
  const std::wstring refusal = shown.pattern_error ? PatternErrorText(*shown.pattern_error) : L"";
  if (detail::WindowText(pattern_error_) != refusal) {
    SetText(pattern_error_, refusal);
    // A live region: a screen reader reads the refusal as it changes.
    NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, pattern_error_, OBJID_CLIENT, CHILDID_SELF);
  }
  SetText(taken_, shown.taken ? Format(IDS_HANDLES_TAKEN, TimeOfDayText(*shown.taken)) : L"");
  SetText(count_, shown.count);
  SetText(status_, shown.status);
  static_cast<void>(
      SendMessageW(progress_, PBM_SETPOS, static_cast<WPARAM>(shown.percent.value_or(0)), 0));
  static_cast<void>(ShowWindow(progress_, shown.percent ? SW_SHOW : SW_HIDE));
}

void SearchPage::Enable(HWND control, bool enabled) const {
  if (!enabled && GetFocus() == control) {
    // The focus moves on, so Tab keeps working.
    static_cast<void>(SetFocus(control == find_ ? list_ : find_));
  }
  static_cast<void>(EnableWindow(control, enabled ? TRUE : FALSE));
}

void SearchPage::ShowEnabled(const SearchShown::Enabled& enabled) const {
  const std::array<std::pair<HWND, bool>, 7> controls{{
      {find_, enabled.find},
      {regex_, enabled.regex},
      {search_, enabled.search},
      {cancel_, enabled.cancel},
      {refresh_, enabled.refresh},
      {auto_refresh_, enabled.auto_refresh},
      {list_, enabled.sort},
  }};
  for (const auto& [control, on] : controls) {
    Enable(control, on);
  }
}

std::wstring SearchPage::ImagePathOf(const ProcessKey& process) const {
  const std::shared_ptr<const snapshot::ProcessSnapshot> processes =
      processes_ ? processes_() : nullptr;
  const snapshot::ProcessRow* row = processes ? processes->Find(process) : nullptr;
  if (row == nullptr || !row->image_path || !*row->image_path) {
    return {};
  }
  return **row->image_path;
}

std::wstring SearchPage::DescribeRow(int row) const {
  const std::optional<std::size_t> found = RowAt(row);
  return found ? ReasonOf(*found) : std::wstring();
}

void SearchPage::OnDisplayInfo(LVITEMW& item) const {
  const std::optional<std::size_t> row = RowAt(item.iItem);
  if (!row || item.iSubItem < 0) {
    return;
  }
  if ((item.mask & LVIF_TEXT) != 0) {
    SetItemText(item, CellOf({.row = *row, .subitem = item.iSubItem}));
  }
  if ((item.mask & LVIF_IMAGE) != 0) {
    item.iImage = item.iSubItem == 0 ? icons_.IndexOf(ImagePathOf(KeyOf(*row).process))
                                     : ImageOf({.row = *row, .subitem = item.iSubItem});
  }
}

void SearchPage::RequestIcons() {
  if (icons_queued_) {
    return;
  }
  context_.dispatcher->Defer(L"visible search icons", [this, alive = std::weak_ptr<int>(alive_)] {
    if (alive.expired()) {
      return;
    }
    icons_queued_ = false;
    if (closed_) {
      return;
    }
    const int top = ListView_GetTopIndex(list_);
    const int shown = ListView_GetCountPerPage(list_) + 1;  // A row cut off at the bottom too.
    std::vector<std::wstring> paths;
    for (int i = top; i < top + shown; ++i) {
      if (const std::optional<std::size_t> row = RowAt(i)) {
        if (std::wstring path = ImagePathOf(KeyOf(*row).process); !path.empty()) {
          paths.push_back(std::move(path));
        }
      }
    }
    icons_.Show(paths);
  });
  icons_queued_ = true;
}

void SearchPage::OnContextMenu(POINT screen) {
  if (const std::optional<std::size_t> row = RowAt(ContextMenuRow(list_, screen))) {
    ShowRowMenu(*row, screen);
  }
}

LRESULT SearchPage::OnListNotify(LPARAM lparam) {
  Win32Dispatcher& dispatcher = *context_.dispatcher;
  const NMHDR& header = *std::bit_cast<const NMHDR*>(lparam);
  switch (header.code) {
    case LVN_GETDISPINFOW:
      OnDisplayInfo(std::bit_cast<NMLVDISPINFOW*>(lparam)->item);
      return 0;
    case LVN_ODCACHEHINT:
      RequestIcons();  // Sent before a paint with other rows on screen.
      return 0;
    case LVN_ODFINDITEMW:
      return -1;  // Typing in the list finds no row; 0 would select the first.
    case LVN_COLUMNCLICK: {
      const UiTask timed(dispatcher, L"LVN_COLUMNCLICK");
      if (!closed_) {
        OnHeader(std::bit_cast<const NMLISTVIEW*>(lparam)->iSubItem);
      }
      return 0;
    }
    default:
      return 0;
  }
}

}  // namespace qi::ui
