#include "gui_fixture.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "qi/native/probes.h"
#include "qi/native/windows_build.h"
#include "qi/services/dotnet_service.h"
#include "qi/services/file_facts_service.h"
#include "qi/services/handle_service.h"
#include "qi/services/module_service.h"
#include "qi/services/network_service.h"
#include "qi/services/process_service.h"
#include "qi/services/shell_services.h"
#include "qi/settings/location.h"
#include "qi/settings/settings.h"
#include "qi/settings/store.h"
#include "qi/ui/app.h"
#include "qi/ui/icons.h"
#include "qi/ui/main_window.h"
#include "qi/ui/modal_shells.h"
#include "qi/workers/process_reads.h"
#include "qi/workers/shutdown.h"
#include "stall_file.h"

namespace qi::ui::test {
namespace {

constexpr std::size_t kClassLength = 64;
constexpr std::chrono::milliseconds kPumpWait{10};
constexpr WORD kBitsPerPixel = 32;
constexpr unsigned kRedShift = 16;
constexpr unsigned kGreenShift = 8;
constexpr std::uint32_t kChannelMask = 0xFF;

// The test thread's pump state: whether WM_QUIT arrived, and the check the hook reports to.
[[nodiscard]] bool& QuitSeen() {
  static bool seen = false;
  return seen;
}
[[nodiscard]] ModalStackingCheck*& ActiveCheck() {
  static ModalStackingCheck* check = nullptr;
  return check;
}
[[nodiscard]] std::wstring ClassOf(HWND window) {
  std::array<wchar_t, kClassLength> name{};
  const int length = GetClassNameW(window, name.data(), static_cast<int>(name.size()));
  return {name.data(), static_cast<std::size_t>(length > 0 ? length : 0)};
}

[[nodiscard]] std::wstring Describe(HWND window) {
  std::array<wchar_t, kClassLength> title{};
  static_cast<void>(GetWindowTextW(window, title.data(), static_cast<int>(title.size())));
  return std::format(L"{} '{}'", ClassOf(window), title.data());
}

// Tooltips, menus and IME windows show over modals by design.
[[nodiscard]] bool Exempt(HWND window) {
  const std::wstring name = ClassOf(window);
  return name == L"tooltips_class32" || name == L"#32768" || name == L"IME" ||
         name == L"MSCTFIME UI";
}

LRESULT CALLBACK OnMessageReturned(int code, WPARAM wparam, LPARAM lparam) {
  if (code == HC_ACTION && ActiveCheck() != nullptr) {
    const auto& sent = *std::bit_cast<const CWPRETSTRUCT*>(lparam);
    if (sent.message == WM_WINDOWPOSCHANGED && sent.lParam != 0 &&
        (std::bit_cast<const WINDOWPOS*>(sent.lParam)->flags & SWP_SHOWWINDOW) != 0 &&
        GetAncestor(sent.hwnd, GA_ROOT) == sent.hwnd) {
      ActiveCheck()->Shown(sent.hwnd);
    }
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

[[nodiscard]] bool WatchdogRequested() {
  std::array<wchar_t, 2> value{};
  return GetEnvironmentVariableW(L"QI_GUI_WATCHDOG", value.data(),
                                 static_cast<DWORD>(value.size())) == 1 &&
         value.at(0) == L'1';
}

[[nodiscard]] std::wstring Joined(const std::vector<std::wstring>& lines) {
  std::wstring text;
  for (const std::wstring& line : lines) {
    text.append(text.empty() ? L"" : L" | ").append(line);
  }
  return text.empty() ? L"none" : text;
}

// Dispatches the queued messages until the queue is empty or, after a message, `stop` holds. A
// null `stop` dispatches them all.
void PumpOnce(const std::function<bool()>& stop) {
  MSG message{};
  while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != 0) {
    if (message.message == WM_QUIT) {
      QuitSeen() = true;
      continue;
    }
    static_cast<void>(TranslateMessage(&message));
    static_cast<void>(DispatchMessageW(&message));
    if (stop && stop()) {
      return;
    }
  }
}

// Pump, with `done` also checked after each message when `each`.
bool PumpUntil(const std::function<bool()>& done, std::chrono::milliseconds bound, bool each) {
  const auto deadline = std::chrono::steady_clock::now() + bound;
  std::function<bool()> stop;
  if (each) {
    // The bound ends a queue that never empties too.
    stop = [&done, deadline] { return done() || std::chrono::steady_clock::now() >= deadline; };
  }
  for (;;) {
    PumpOnce(stop);
    if (done()) {
      return true;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    static_cast<void>(MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(kPumpWait.count()),
                                                  QS_ALLINPUT, MWMO_INPUTAVAILABLE));
  }
}

}  // namespace

Result<void> FakeLauncher::Open(const std::wstring& target) {
  const std::scoped_lock lock(mutex_);
  opened_.push_back(target);
  return {};
}

Result<void> FakeLauncher::ShowInFolder(const std::wstring& path) {
  const std::scoped_lock lock(mutex_);
  shown_.push_back(path);
  return {};
}

std::vector<std::wstring> FakeLauncher::shown() {
  const std::scoped_lock lock(mutex_);
  return shown_;
}

Result<services::OwnedProcess> FakeLauncher::RunElevated(const std::wstring& /*program*/,
                                                         const std::wstring& arguments) {
  const std::scoped_lock lock(mutex_);
  elevated_.push_back(arguments);
  return std::unexpected(Error::Win32(ERROR_CANCELLED, L"mock prompt"));
}

std::vector<std::wstring> FakeLauncher::elevated() {
  const std::scoped_lock lock(mutex_);
  return elevated_;
}

std::vector<std::wstring> FakeLauncher::opened() {
  const std::scoped_lock lock(mutex_);
  return opened_;
}

ModalStackingCheck::ModalStackingCheck(const ModalShells& modals)
    : modals_(&modals),
      hook_(
          SetWindowsHookExW(WH_CALLWNDPROCRET, &OnMessageReturned, nullptr, GetCurrentThreadId())) {
  EXPECT_TRUE(hook_) << "SetWindowsHookExW: " << GetLastError();
  ActiveCheck() = this;
}

ModalStackingCheck::~ModalStackingCheck() { ActiveCheck() = nullptr; }

void ModalStackingCheck::Shown(HWND window) {
  if (Exempt(window) || !modals_->Shown()) {
    return;
  }
  // The innermost modals: visible, and owning no other visible modal. The window must be one, or
  // owned by one.
  const std::vector<HWND>& modals = modals_->registered();
  const auto visible = [](HWND modal) { return IsWindowVisible(modal) != FALSE; };
  const bool owned = std::ranges::any_of(modals, [&](HWND modal) {
    const bool innermost =
        visible(modal) && std::ranges::none_of(modals, [&](HWND other) {
          return other != modal && visible(other) && OwnerChain(other).Contains(modal);
        });
    return innermost && OwnerChain(window).Contains(modal);
  });
  if (!owned) {
    violations_.push_back(L"shown over a modal, not owned by it: " + Describe(window));
  }
}

std::vector<std::wstring> ModalStackingCheck::End() {
  std::vector<std::wstring> violations = std::move(violations_);
  struct Scan {
    std::vector<HWND> windows;
  } scan;
  static_cast<void>(EnumThreadWindows(
      GetCurrentThreadId(),
      [](HWND window, LPARAM found) -> BOOL {
        std::bit_cast<Scan*>(found)->windows.push_back(window);
        return TRUE;
      },
      std::bit_cast<LPARAM>(&scan)));
  for (HWND window : scan.windows) {
    if (IsWindowVisible(window) == FALSE || IsWindowEnabled(window) != FALSE || Exempt(window)) {
      continue;
    }
    const bool reachable = std::ranges::any_of(scan.windows, [window](HWND other) {
      return other != window && GetWindow(other, GW_OWNER) == window &&
             IsWindowVisible(other) != FALSE && IsWindowEnabled(other) != FALSE;
    });
    if (!reachable) {
      violations.push_back(L"disabled with no reachable window it owns: " + Describe(window));
    }
  }
  return violations;
}

bool Pump(const std::function<bool()>& done, std::chrono::milliseconds bound) {
  return PumpUntil(done, bound, false);
}

bool PumpEach(const std::function<bool()>& done, std::chrono::milliseconds bound) {
  return PumpUntil(done, bound, true);
}

void Spin(std::chrono::milliseconds duration) {
  const auto until = std::chrono::steady_clock::now() + duration;
  while (std::chrono::steady_clock::now() < until) {
  }
}

void PumpFor(std::chrono::milliseconds duration) {
  static_cast<void>(Pump([] { return false; }, duration));
}

bool quit() { return QuitSeen(); }

Pixels::Pixels(HBITMAP bitmap, SIZE size) : size_(size) {
  if (size.cx <= 0 || size.cy <= 0) {
    return;
  }
  BITMAPINFO format{};
  format.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  format.bmiHeader.biWidth = size.cx;
  format.bmiHeader.biHeight = -size.cy;  // Top-down.
  format.bmiHeader.biPlanes = 1;
  format.bmiHeader.biBitCount = kBitsPerPixel;
  format.bmiHeader.biCompression = BI_RGB;
  std::vector<std::uint32_t> bits(static_cast<std::size_t>(size.cx) *
                                  static_cast<std::size_t>(size.cy));
  const wil::unique_hdc_window screen = wil::GetDC(nullptr);
  if (screen && GetDIBits(screen.get(), bitmap, 0, static_cast<UINT>(size.cy), bits.data(), &format,
                          DIB_RGB_COLORS) == size.cy) {
    bits_ = std::move(bits);
  }
}

COLORREF Pixels::At(int x, int y) const {
  if (bits_.empty() || x < 0 || y < 0 || x >= size_.cx || y >= size_.cy) {
    return CLR_INVALID;
  }
  // BGRA in memory; COLORREF is 0x00BBGGRR.
  const std::uint32_t pixel =
      bits_.at((static_cast<std::size_t>(y) * static_cast<std::size_t>(size_.cx)) +
               static_cast<std::size_t>(x));
  return RGB((pixel >> kRedShift) & kChannelMask, (pixel >> kGreenShift) & kChannelMask,
             pixel & kChannelMask);
}

CapturedWindow::CapturedWindow(HWND window) {
  // A null root would make RedrawWindow repaint the desktop.
  const HWND root = GetAncestor(window, GA_ROOT);
  if (root == nullptr) {
    return;
  }
  static_cast<void>(RedrawWindow(root, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN));
  static_cast<void>(GdiFlush());
  if (GetWindowRect(window, &frame_) == 0) {
    return;
  }
  const SIZE size{.cx = frame_.right - frame_.left, .cy = frame_.bottom - frame_.top};
  const wil::unique_hdc_window source = wil::GetWindowDC(window);
  if (size.cx <= 0 || size.cy <= 0 || !source) {
    return;
  }
  const wil::unique_hdc memory(CreateCompatibleDC(source.get()));
  const wil::unique_hbitmap bitmap(CreateCompatibleBitmap(source.get(), size.cx, size.cy));
  if (!memory || !bitmap) {
    return;
  }
  bool copied = false;
  {
    const auto selected = wil::SelectObject(memory.get(), bitmap.get());
    copied = BitBlt(memory.get(), 0, 0, size.cx, size.cy, source.get(), 0, 0, SRCCOPY) != 0;
  }
  if (copied) {
    pixels_ = Pixels(bitmap.get(), size);
  }
}

COLORREF CapturedWindow::At(POINT point) const {
  return pixels_.At(point.x - frame_.left, point.y - frame_.top);
}

void GuiTest::SetUp() {
  QuitSeen() = false;
  stall_file_ = StallFile();
  if (stall_file_) {
    mark_ = MarkClock();
  }
  folder_.emplace();
  log_ = std::make_unique<log::Log>(log::LogConfig{});
  workers_ = std::make_unique<workers::Workers>(workers::Config{}, *log_);
  static_cast<void>(workers_->DedicatedUntilRelease(
      L"log", [log = log_.get()](const std::stop_token& stop) { log->RunWriter(stop); }));
  workers_->AddShutdownStep(workers::Phase::kRelease, L"log", [log = log_.get()] { log->Close(); });
  log_->DiscardPending();
  dispatcher_ = std::make_unique<Win32Dispatcher>(*log_);
  workers_->AddShutdownStep(workers::Phase::kStopNew, L"dispatcher",
                            [dispatcher = dispatcher_.get()] { dispatcher->Close(); });
  if (WatchdogRequested()) {
    watchdog_.emplace(*workers_, *dispatcher_, watchdog_log_, GetCurrentThreadId());
  }
  files_->SetEveryOther({});
  files_->SetImageSource(MockImages(mock_system_));
  files_->SetMappedSource(&SystemMappedPath);
  enricher_ = std::make_unique<enrich::Enricher>(*workers_, files_);
  location_ = std::make_unique<settings::PortableLocation>(folder_->path().wstring());
  store_ = std::make_unique<settings::SettingsStore>(*location_, *log_);
}

void GuiTest::Start(settings::ThemeSetting theme) {
  const settings::Settings initial = settings::Settings().WithTheme(theme);
  const services::ShellContext context{.workers = workers_.get(),
                                       .dispatcher = dispatcher_.get(),
                                       .log = log_.get(),
                                       .launcher = launcher_,
                                       .location = location_.get(),
                                       .store = store_.get(),
                                       .program = L"qinternals",
                                       .probe_report = L"mock probe report\r\n"};
  // On an I/O worker, as RunProgram probes: what that loads for one thread only must not count as
  // loaded for this one. The worker is a GUI thread from here on.
  // The handle and module services over this system, as RunProgram makes them.
  static_cast<void>(workers_->Submit(
      workers::Pool::kIo, L"mock startup",
      [this, dispatcher = dispatcher_.get()](const std::stop_token& /*stop*/) {
        const auto build = native::QueryWindowsBuild();
        auto probe =
            std::make_shared<UiProbe>(ProbeUi(build ? std::optional(*build) : std::nullopt));
        native::ProbeReport report = native::RunProbes();
        std::unique_ptr<services::HandleService> handles =
            services::MakeHandleService({.workers = workers_.get(),
                                         .dispatcher = dispatcher,
                                         .log = log_.get(),
                                         .report = &report});
        std::unique_ptr<services::ModuleService> modules =
            services::MakeModuleService({.workers = workers_.get(),
                                         .dispatcher = dispatcher,
                                         .log = log_.get(),
                                         .report = &report,
                                         .enricher = enricher_.get(),
                                         .reads = std::make_shared<workers::DirectProcessReads>()});
        std::unique_ptr<services::NetworkService> network =
            services::MakeNetworkService({.workers = workers_.get(),
                                          .dispatcher = dispatcher,
                                          .log = log_.get(),
                                          .report = &report});
        dispatcher->Post(L"probed",
                         [this, probe = std::move(probe), handles = std::move(handles),
                          modules = std::move(modules), network = std::move(network)]() mutable {
                           handles_ = std::move(handles);
                           modules_ = std::move(modules);
                           network_service_ = std::move(network);
                           probe_ = probe;
                         });
      }));
  ASSERT_TRUE(Pump([this] { return probe_ != nullptr; }));
  UiProbe probe = std::move(*probe_);
  start_icon_side_ = probe.icons ? probe.icons->side() : 0;
  ambient_ = MockAmbient(*workers_, *log_, mock_system_);
  app_ = std::make_unique<App>(
      *dispatcher_, *workers_, services::MakeShellServices(context, initial),
      AppServices{
          .processes = services::MakeAmbientProcessService(*ambient_, *workers_, *dispatcher_),
          .handles = std::move(handles_),
          .modules = std::move(modules_),
          .dot_net = services::MakeDotNetService(MockDotNet(mock_system_), *workers_, *dispatcher_),
          .files = services::MakeFileFactsService(*enricher_, *workers_, *dispatcher_),
          .network = Kept(network_, std::make_unique<CountingNetwork>(std::move(network_service_))),
          .counters = Kept(counters_, std::make_unique<CountingCounters>(*workers_, *dispatcher_,
                                                                         *log_, elevated_)),
          .disk_counters = Kept(disk_counters_, std::make_unique<CountingDiskCounters>(
                                                    *workers_, *dispatcher_, *log_, elevated_))},
      colors_, std::move(probe),
      AppFacts{.own_sid = std::wstring(kMockOwnSid), .elevated = elevated_},
      [this](workers::Trigger trigger) {
        end_sessions_.push_back(trigger);
        workers_->Shutdown(trigger);
        shut_down_ = true;
      });
  stacking_ = std::make_unique<ModalStackingCheck>(app_->modals());
  // Opened as RunProgram opens it: one dispatched task, timed by the stall check.
  dispatcher_->Post(L"open", [this] { opened_ = app_->Open(SW_SHOWNOACTIVATE); });
  ASSERT_TRUE(Pump([this] { return opened_.has_value(); }));
  ASSERT_TRUE(opened_.value_or(false));
  ASSERT_TRUE(Pump([this] { return page().named(); }));
  // Start-up icons of another side are replaced by a worker's (a scale changed since sign-in).
  ASSERT_TRUE(Pump([this] {
    const IconCache* icons = app_->window().icons();
    return icons != nullptr &&
           icons->side() ==
               GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForWindow(app_->window().hwnd()));
  }));
}

void GuiTest::TakeSnapshot() {
  const std::uint64_t before = ambient_->latest().ticks;
  static_cast<void>(workers_->Submit(workers::Pool::kIo, L"mock snapshot",
                                     [ambient = ambient_.get()](const std::stop_token& stop) {
                                       EXPECT_TRUE(ambient->RunNow(stop).has_value());
                                     }));
  ASSERT_TRUE(Pump([this, before] {
    const history::Latest latest = ambient_->latest();
    return latest.ticks > before && page().rows() && page().rows()->processes == latest.processes;
  }));
}

void GuiTest::Command(int id) {
  static_cast<void>(PostMessageW(app_->window().hwnd(), WM_COMMAND, static_cast<WPARAM>(id), 0));
}

void GuiTest::SendCommand(int id) {
  static_cast<void>(SendMessageW(app_->window().hwnd(), WM_COMMAND, static_cast<WPARAM>(id), 0));
}

void GuiTest::Settle() {
  EXPECT_TRUE(Pump([this] { return !app_->busy().busy(); })) << "busy past the bound";
}

void GuiTest::Quiesce() {
  Settle();
  static_cast<void>(EnumThreadWindows(
      GetCurrentThreadId(),
      [](HWND window, LPARAM /*unused*/) -> BOOL {
        static_cast<void>(RedrawWindow(window, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN));
        return TRUE;
      },
      0));
}

std::wstring CountState(const test_support::GdiUserCountGuard& guard) {
  int tips = 0;
  static_cast<void>(EnumThreadWindows(
      GetCurrentThreadId(),
      [](HWND window, LPARAM count) -> BOOL {
        if (IsWindowVisible(window) != FALSE && ClassOf(window) == L"tooltips_class32") {
          ++*std::bit_cast<int*>(count);
        }
        return TRUE;
      },
      std::bit_cast<LPARAM>(&tips)));
  const auto delta = [](std::optional<std::int64_t> value) {
    return value ? std::to_wstring(*value) : std::wstring(L"unread");
  };
  return std::format(L"GDI {}, USER {}, tooltips shown {}, at {} us", delta(guard.GdiDelta()),
                     delta(guard.UserDelta()), tips, Microseconds(Stall::Clock::now()));
}

void GuiTest::RecordGdiReading(const test_support::GdiUserCountGuard& guard,
                               Stall::Clock::time_point guard_at) {
  const Stall::Clock::time_point reading = Stall::Clock::now();
  const std::optional<std::int64_t> delta = guard.GdiDelta();
  if (stall_file_ && delta && *delta != 0) {
    drifts_.push_back(GdiDrift{.guard = guard_at, .reading = reading, .delta = *delta});
  }
}

void GuiTest::TearDown() {
  if (stacking_) {
    EXPECT_EQ(stacking_->End(), std::vector<std::wstring>{}) << "ModalStackingCheck";
    stacking_.reset();
  }
  if (app_) {
    app_->Stop();
  }
  if (!shut_down_) {
    workers_->Shutdown(workers::Trigger::kRunEnd);
  }
  // No UI task in the test ran past 100 ms, its first shows left out, but a planted one; under
  // QI_GUI_STALLS a test that plants none writes its stalls for the trace step instead. The
  // longest goes to the XML output, where the window's creation at each display scale is read.
  std::vector<std::wstring> stalled;
  for (const Stall& stall : dispatcher_->stalled()) {
    stalled.push_back(
        stall.spanned
            ? std::format(L"{} {} ms ({})", stall.name, stall.counted().count(), stall.SpansText())
            : std::format(L"{} {} ms", stall.name, stall.counted().count()));
  }
  if (stall_file_ && expected_stalls_ == 0) {
    EXPECT_TRUE(AppendStalls(*stall_file_, mark_, dispatcher_->stalled(), drifts_))
        << "stall file not written: " << stall_file_->string();
    EXPECT_EQ(dispatcher_->stalls(), dispatcher_->stalled().size())
        << "stalls past the first " << kStallsKept << " are not in the stall file";
  } else {
    if (stall_file_) {
      EXPECT_TRUE(AppendStalls(*stall_file_, mark_, {}, drifts_))
          << "stall file not written: " << stall_file_->string();
    }
    EXPECT_EQ(dispatcher_->stalls(), expected_stalls_)
        << "longest UI task " << dispatcher_->longest().count()
        << " ms; stalled: " << Joined(stalled) << "; watchdog: " << Joined(watchdog_log_.Lines());
  }
  RecordProperty("longest_ui_task_ms", static_cast<int>(dispatcher_->longest().count()));
  app_.reset();
  ambient_.reset();
  store_.reset();
  location_.reset();
  enricher_.reset();
  dispatcher_.reset();
  workers_.reset();
  log_.reset();
  folder_.reset();
}

}  // namespace qi::ui::test
