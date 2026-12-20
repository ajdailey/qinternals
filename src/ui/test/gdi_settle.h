// SettleGdi: the GDI count tests' wait before the guard and before each asserted reading, until
// the paint-buffer cache comctl32's buttons fill through uxtheme has had time to clear.

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "qi/test_support/ended_gui_threads.h"
#include "qi/test_support/gdi_user_count_guard.h"

namespace qi::ui::test {

using test_support::GuiThreadRecord;
// A GuiThreads reading; nullopt when the thread list failed.
using GuiThreadList = std::optional<std::vector<GuiThreadRecord>>;

// SettleGdi's hold when QI_GUI_SETTLE_HOLD_MS is unset; it waits at most kSettleHolds holds.
inline constexpr std::chrono::milliseconds kSettleHold{5000};
inline constexpr int kSettleHolds = 3;
// The count changes a settle keeps for its text.
inline constexpr std::size_t kChangesKept = 50;

// A change of this process's GDI or USER count during a settle, at its time from the start, with
// the change in the number of GuiThreads since the settle's previous change (nullopt when unread)
// and the GUI threads that ended in that time.
struct CountChange {
  std::chrono::milliseconds at{};
  std::int64_t gdi = 0;
  std::int64_t user = 0;
  std::optional<std::int64_t> gui_threads;
  std::vector<GuiThreadRecord> ended;
};
// A GDI count test's wait before each reading, for the failure detail.
struct GdiSettle {
  std::chrono::milliseconds waited{};
  bool timed_out = false;
  int paints = 0;
  std::optional<std::chrono::milliseconds> last_paint;
  int button_messages = 0;
  std::optional<std::chrono::milliseconds> last_button_message;
  std::vector<CountChange> changes;  // The first kChangesKept.
  std::size_t changes_dropped = 0;
};
// Runs the message loop until, for one hold, this process's GDI count has not changed and the
// WH_GETMESSAGE and WH_CALLWNDPROC hooks set for the settle have seen no paint (WM_PAINT, WM_PRINT
// or WM_PRINTCLIENT to a window of this thread) and no message other than WM_TIMER to a Button
// window; at most kSettleHolds holds. A paint can reuse a cached paint buffer with no GDI count
// change, and a button also paints from a state change such as WM_ENABLE, outside WM_PAINT; each
// restarts the hold. Not seen: a window of another class drawing outside a paint message, and a
// button drawing from WM_TIMER. The hold is kSettleHold, or QI_GUI_SETTLE_HOLD_MS (milliseconds)
// when set, and then every settle prints its SettleText. A GDI count test calls it before the guard
// and before the reading it asserts.
[[nodiscard]] GdiSettle SettleGdi();
// "GDI settle <ms> ms[, timed out]; paints <n>[, last at <ms> ms]; button messages <n>[, last at
// <ms> ms]; changes: <ms> ms GDI <d> USER <d> GUI threads <d>[ (EndedThreadsText)], ..." ("none"
// when no count changed).
[[nodiscard]] std::wstring SettleText(const GdiSettle& settle);
// The threads of this process for which GetGUIThreadInfo succeeds: the GUI threads, assuming each
// has the input queue the call needs. A GUI thread that ends releases its USER objects, which
// are not the test's. Each is listed with its name and start module.
[[nodiscard]] GuiThreadList GuiThreads();
// The threads of `start` missing from this process's whole thread list read now: ended, not only
// without an input queue. Empty when `start` or the list is unread.
[[nodiscard]] std::vector<GuiThreadRecord> EndedGuiThreads(const GuiThreadList& start);

// The GDI and USER counts and the GUI threads at construction, for a test whose counts must be flat
// over a window long enough for a thread of the system to end in it, as every one that settles is.
// Each thread list is read where the counts hold still around it, so a GUI thread that ends between
// a list and a count reading is seen by both or by neither.
class CountsGuard {
 public:
  CountsGuard();

  [[nodiscard]] const test_support::GdiUserCountGuard& counts() const noexcept { return counts_; }
  [[nodiscard]] std::chrono::steady_clock::time_point at() const noexcept { return at_; }
  // Expects no GDI change, and no USER change but -N when exactly N GUI threads ended, none named
  // qi- and each started outside this executable (EndedThreadsAccountFor), or +N when exactly N
  // qi- threads that ran at construction became GUI threads or started since as GUI threads
  // (BecameGuiThreadsAccountFor). A failure prints `detail`, the counts and the threads.
  void ExpectFlat(const std::wstring& detail) const;

 private:
  test_support::GdiUserCountGuard counts_;
  GuiThreadList threads_;
  GuiThreadList running_;  // Every thread at construction.
  std::chrono::steady_clock::time_point at_;
};

}  // namespace qi::ui::test
