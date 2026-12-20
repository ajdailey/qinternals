#include "gdi_settle.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "gui_fixture.h"
#include "qi/native/threads.h"

namespace qi::ui::test {
namespace {

constexpr std::chrono::milliseconds kPumpWait{10};
constexpr std::size_t kVariableLength = 16;
constexpr wchar_t kAsciiEnd = 0x80;
constexpr std::size_t kClassLength = 64;
constexpr int kReadings = 5;  // Of the counts around a thread list, until they hold still.

// What the settle hooks saw on this thread.
struct Seen {
  int paints = 0;
  int button_messages = 0;
};
[[nodiscard]] Seen& HooksSeen() {
  static Seen seen;
  return seen;
}
[[nodiscard]] bool IsPaint(UINT message) {
  return message == WM_PAINT || message == WM_PRINT || message == WM_PRINTCLIENT;
}
[[nodiscard]] bool IsButton(HWND window) {
  std::array<wchar_t, kClassLength> name{};
  const int length = GetClassNameW(window, name.data(), static_cast<int>(name.size()));
  return length > 0 && CompareStringOrdinal(name.data(), length, L"Button", -1, TRUE) == CSTR_EQUAL;
}
void Note(HWND window, UINT message) {
  if (IsPaint(message)) {
    ++HooksSeen().paints;
  } else if (message != WM_TIMER && window != nullptr && IsButton(window)) {
    ++HooksSeen().button_messages;
  }
}
LRESULT CALLBACK OnSent(int code, WPARAM wparam, LPARAM lparam) {
  const auto* sent = std::bit_cast<const CWPSTRUCT*>(lparam);
  if (code == HC_ACTION && sent != nullptr) {
    Note(sent->hwnd, sent->message);
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}
LRESULT CALLBACK OnRetrieved(int code, WPARAM wparam, LPARAM lparam) {
  const auto* retrieved = std::bit_cast<const MSG*>(lparam);
  if (code == HC_ACTION && wparam == PM_REMOVE && retrieved != nullptr) {
    Note(retrieved->hwnd, retrieved->message);
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

// QI_GUI_SETTLE_HOLD_MS, from 1 to kMaxHold ms; none when unset or not a number in that range.
[[nodiscard]] std::optional<std::chrono::milliseconds> HoldOverride() {
  constexpr std::uint64_t kMaxHold = 600000;
  constexpr std::uint64_t kDecimal = 10;
  std::array<wchar_t, kVariableLength> value{};
  const DWORD length = GetEnvironmentVariableW(L"QI_GUI_SETTLE_HOLD_MS", value.data(),
                                               static_cast<DWORD>(value.size()));
  if (length == 0 || length >= value.size()) {
    return std::nullopt;
  }
  std::uint64_t hold = 0;
  for (DWORD i = 0; i < length; ++i) {
    const wchar_t digit = value.at(i);
    if (digit < L'0' || digit > L'9' || hold > kMaxHold) {
      return std::nullopt;
    }
    hold = (hold * kDecimal) + static_cast<std::uint64_t>(digit - L'0');
  }
  if (hold == 0 || hold > kMaxHold) {
    return std::nullopt;
  }
  return std::chrono::milliseconds(hold);
}

[[nodiscard]] std::int64_t Count(DWORD kind) {
  return static_cast<std::int64_t>(GetGuiResources(GetCurrentProcess(), kind));
}

// EndedThreadsAccountFor with this executable as the test module; false when a count is unread.
[[nodiscard]] bool UserChangeFromEndedThreads(std::optional<std::int64_t> gdi,
                                              std::optional<std::int64_t> user,
                                              std::span<const GuiThreadRecord> ended) {
  return gdi && user &&
         test_support::EndedThreadsAccountFor(*gdi, *user, ended, native::ExecutableFileName());
}

// BecameGuiThreadsAccountFor; false when a count is unread.
[[nodiscard]] bool UserChangeFromBecameGui(std::optional<std::int64_t> gdi,
                                           std::optional<std::int64_t> user,
                                           std::span<const GuiThreadRecord> became,
                                           std::span<const GuiThreadRecord> started) {
  return gdi && user && test_support::BecameGuiThreadsAccountFor(*gdi, *user, became, started);
}

// "GUI threads <n> -> <n>, EndedThreadsText, BecameGuiThreadsText, StartedGuiThreadsText"
// ("unread" for a list that failed).
[[nodiscard]] std::wstring GuiThreadsText(const GuiThreadList& start, const GuiThreadList& now,
                                          std::span<const GuiThreadRecord> ended,
                                          std::span<const GuiThreadRecord> became,
                                          std::span<const GuiThreadRecord> started) {
  const auto text = [](const GuiThreadList& list) {
    return list ? std::to_wstring(list->size()) : std::wstring(L"unread");
  };
  return std::format(L"GUI threads {} -> {}, {}, {}, {}", text(start), text(now),
                     test_support::EndedThreadsText(ended),
                     test_support::BecameGuiThreadsText(became),
                     test_support::StartedGuiThreadsText(started));
}

// Every thread of this process, by id and name; nullopt when the list failed.
[[nodiscard]] GuiThreadList RunningThreads() {
  const auto threads = native::ListThisProcessThreads();
  if (!threads) {
    return std::nullopt;
  }
  std::vector<GuiThreadRecord> running;
  running.reserve(threads->size());
  for (const native::ThreadEntry& thread : *threads) {
    running.push_back({.id = thread.id, .name = thread.name, .start_module = {}});
  }
  return running;
}

}  // namespace

GdiSettle SettleGdi() {
  const std::optional<std::chrono::milliseconds> hold_override = HoldOverride();
  const std::chrono::milliseconds hold = hold_override.value_or(kSettleHold);
  const wil::unique_hhook sent(
      SetWindowsHookExW(WH_CALLWNDPROC, &OnSent, nullptr, GetCurrentThreadId()));
  const wil::unique_hhook retrieved(
      SetWindowsHookExW(WH_GETMESSAGE, &OnRetrieved, nullptr, GetCurrentThreadId()));
  EXPECT_TRUE(sent && retrieved) << "SetWindowsHookExW: " << GetLastError();
  HooksSeen() = Seen{};
  GdiSettle settle;
  const auto start = std::chrono::steady_clock::now();
  auto since = start;
  std::int64_t gdi = Count(GR_GDIOBJECTS);
  std::int64_t user = Count(GR_USEROBJECTS);
  GuiThreadList threads = GuiThreads();
  for (;;) {
    static_cast<void>(Pump([] { return true; }, std::chrono::milliseconds{0}));
    const auto now = std::chrono::steady_clock::now();
    const auto at = std::chrono::duration_cast<std::chrono::milliseconds>(now - start);
    const Seen seen = HooksSeen();
    if (seen.paints != settle.paints) {
      settle.paints = seen.paints;
      settle.last_paint = at;
      since = now;
    }
    if (seen.button_messages != settle.button_messages) {
      settle.button_messages = seen.button_messages;
      settle.last_button_message = at;
      since = now;
    }
    const std::int64_t gdi_now = Count(GR_GDIOBJECTS);
    const std::int64_t user_now = Count(GR_USEROBJECTS);
    if (gdi_now != gdi || user_now != user) {
      GuiThreadList threads_now = GuiThreads();
      if (settle.changes.size() < kChangesKept) {
        settle.changes.push_back(CountChange{
            .at = at,
            .gdi = gdi_now - gdi,
            .user = user_now - user,
            .gui_threads = threads && threads_now
                               ? std::optional(static_cast<std::int64_t>(threads_now->size()) -
                                               static_cast<std::int64_t>(threads->size()))
                               : std::nullopt,
            .ended = EndedGuiThreads(threads)});
      } else {
        ++settle.changes_dropped;
      }
      if (gdi_now != gdi) {
        since = now;
      }
      gdi = gdi_now;
      user = user_now;
      threads = std::move(threads_now);
    }
    settle.waited = at;
    if (now - since >= hold) {
      break;
    }
    if (at >= hold * kSettleHolds) {
      settle.timed_out = true;
      break;
    }
    static_cast<void>(MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(kPumpWait.count()),
                                                  QS_ALLINPUT, MWMO_INPUTAVAILABLE));
  }
  if (hold_override) {
    std::string line = "settle: ";
    for (const wchar_t c : SettleText(settle)) {
      line.push_back(c < kAsciiEnd ? static_cast<char>(c) : '?');
    }
    std::cout << line << '\n' << std::flush;
  }
  return settle;
}

std::wstring SettleText(const GdiSettle& settle) {
  std::wstring text = std::format(L"GDI settle {} ms{}; paints {}", settle.waited.count(),
                                  settle.timed_out ? L", timed out" : L"", settle.paints);
  if (settle.last_paint) {
    text.append(std::format(L", last at {} ms", settle.last_paint->count()));
  }
  text.append(std::format(L"; button messages {}", settle.button_messages));
  if (settle.last_button_message) {
    text.append(std::format(L", last at {} ms", settle.last_button_message->count()));
  }
  text.append(L"; changes: ");
  if (settle.changes.empty()) {
    text.append(L"none");
  }
  for (std::size_t i = 0; i < settle.changes.size(); ++i) {
    const CountChange& change = settle.changes.at(i);
    text.append(std::format(
        L"{}{} ms GDI {} USER {} GUI threads {}", i == 0 ? L"" : L", ", change.at.count(),
        change.gdi, change.user,
        change.gui_threads ? std::to_wstring(*change.gui_threads) : std::wstring(L"unread")));
    if (!change.ended.empty()) {
      text.append(std::format(L" ({})", test_support::EndedThreadsText(change.ended)));
    }
  }
  if (settle.changes_dropped > 0) {
    text.append(std::format(L", {} more", settle.changes_dropped));
  }
  return text;
}

GuiThreadList GuiThreads() {
  const auto threads = native::ListThisProcessThreads();
  if (!threads) {
    return std::nullopt;
  }
  std::vector<GuiThreadRecord> gui;
  for (const native::ThreadEntry& thread : *threads) {
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    if (GetGUIThreadInfo(thread.id, &info) != FALSE) {
      gui.push_back({.id = thread.id,
                     .name = thread.name,
                     .start_module = native::ThreadStartModule(thread.id)});
    }
  }
  return gui;
}

std::vector<GuiThreadRecord> EndedGuiThreads(const GuiThreadList& start) {
  const GuiThreadList running = RunningThreads();
  if (!start || !running) {
    return {};
  }
  return test_support::EndedThreads(*start, *running);
}

CountsGuard::CountsGuard() : threads_(GuiThreads()), running_(RunningThreads()) {
  for (int i = 1; i < kReadings && (counts_.UserDelta() != 0 || counts_.GdiDelta() != 0); ++i) {
    counts_ = test_support::GdiUserCountGuard();
    threads_ = GuiThreads();
    running_ = RunningThreads();
  }
  at_ = std::chrono::steady_clock::now();
}

void CountsGuard::ExpectFlat(const std::wstring& detail) const {
  std::optional<std::int64_t> gdi;
  std::optional<std::int64_t> user;
  GuiThreadList now;
  std::vector<GuiThreadRecord> ended;
  std::vector<GuiThreadRecord> became;
  std::vector<GuiThreadRecord> started;
  for (int i = 0; i < kReadings; ++i) {
    gdi = counts_.GdiDelta();
    user = counts_.UserDelta();
    now = GuiThreads();
    ended = EndedGuiThreads(threads_);
    const bool read = threads_ && running_ && now;
    became = read ? test_support::BecameGuiThreads(*threads_, *running_, *now)
                  : std::vector<GuiThreadRecord>{};
    started = read ? test_support::StartedGuiThreads(*threads_, *running_, *now)
                   : std::vector<GuiThreadRecord>{};
    if (counts_.GdiDelta() == gdi && counts_.UserDelta() == user) {
      break;
    }
  }
  const std::wstring text = std::format(L"{} | {} | {}", detail, CountState(counts_),
                                        GuiThreadsText(threads_, now, ended, became, started));
  EXPECT_EQ(gdi, 0) << text;
  // Observed in Release runs: USER -1 while one GUI thread started in ntdll.dll ended. Assumed: a
  // thread the system created, ended on an idle timeout. Observed: USER +1 while a qi-io worker
  // that ran before the guard became a GUI thread, or while the pool started one that was a GUI
  // thread at its first sighting.
  EXPECT_TRUE(user == 0 || UserChangeFromEndedThreads(gdi, user, ended) ||
              UserChangeFromBecameGui(gdi, user, became, started))
      << "USER " << user.value_or(0) << " | " << text;
  // A GUI thread that ended released its USER object inside the window (Assumed: one each).
  if (user && !ended.empty()) {
    EXPECT_EQ(*user + static_cast<std::int64_t>(ended.size()), 0) << text;
  }
}

}  // namespace qi::ui::test
