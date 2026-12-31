// ImageIconCache with a loader the test gates: where a load runs, what is kept, dropped and
// evicted; LoadImageIcon on this system's files; and Win32GuiResources against this process.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include "qi/ui/image_icons.h"

#include <gtest/gtest.h>
#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "gui_fixture.h"
#include "pool_gate.h"
#include "qi/native/threads.h"
#include "qi/test_support/gdi_user_count_guard.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/ui/win32_gui_resources.h"

namespace qi::ui::test {
namespace {

constexpr int kSide = 16;

// One call of the loader.
struct Call {
  std::wstring path;
  int side = 0;
  std::wstring thread;
};

// A loader that records its calls and waits until Open; a path holding "missing" has no icon.
class GatedLoader {
 public:
  [[nodiscard]] ImageIconLoader Loader() {
    return [state = state_](const std::wstring& path, int side) -> wil::unique_hicon {
      std::unique_lock lock(state->mutex);
      state->calls.push_back({.path = path, .side = side, .thread = native::CurrentThreadName()});
      state->opened.wait(lock, [&state] { return state->open; });
      if (path.contains(L"missing")) {
        return {};
      }
      return wil::unique_hicon(CopyIcon(LoadIconW(nullptr, IDI_INFORMATION)));
    };
  }
  void Open() {
    {
      const std::scoped_lock lock(state_->mutex);
      state_->open = true;
    }
    state_->opened.notify_all();
  }
  [[nodiscard]] std::vector<Call> calls() {
    const std::scoped_lock lock(state_->mutex);
    return state_->calls;
  }
  [[nodiscard]] std::vector<std::wstring> paths() {
    std::vector<std::wstring> paths;
    for (const Call& call : calls()) {
      paths.push_back(call.path);
    }
    return paths;
  }

 private:
  struct State {
    std::mutex mutex;
    std::condition_variable opened;
    bool open = false;
    std::vector<Call> calls;
  };
  std::shared_ptr<State> state_ = std::make_shared<State>();
};

// The fixture's workers and dispatcher, without a window.
class ImageIconCacheTest : public GuiTest {
 protected:
  void TearDown() override {
    loader_.Open();  // A load still waiting would hold its worker past the join bound.
    cache_.reset();
    GuiTest::TearDown();
  }
  [[nodiscard]] GatedLoader& loader() noexcept { return loader_; }
  [[nodiscard]] int loaded() const noexcept { return loaded_; }
  // Pumps until every result posted so far has run: the I/O pool's tasks, then the dispatcher.
  void Drain() {
    {
      const PoolGate gate(workers(), workers::Pool::kIo);
      ASSERT_TRUE(Pump([&gate] { return gate.holding(); })) << "a load still holds its worker";
    }
    const auto drained = std::make_shared<bool>(false);
    dispatcher().Post(L"drained", [drained] { *drained = true; });
    ASSERT_TRUE(Pump([&drained] { return *drained; }));
  }
  ImageIconCache& Make(ImageIconLimits limits = {}) {
    cache_ = std::make_unique<ImageIconCache>(
        workers(), dispatcher(), [this] { ++loaded_; }, loader_.Loader(), limits);
    const wil::unique_himagelist none = cache_->Reset(kSide, nullptr);
    EXPECT_FALSE(none);
    return *cache_;
  }

 private:
  GatedLoader loader_;
  std::unique_ptr<ImageIconCache> cache_;
  int loaded_ = 0;
};

TEST_F(ImageIconCacheTest, AnIconLoadsOnAWorkerOncePerPathAndDpi) {
  ImageIconCache& cache = Make();
  loader().Open();
  cache.Show({L"C:\\mock\\a.exe", L"C:\\mock\\a.exe"});
  EXPECT_EQ(cache.IndexOf(L"C:\\mock\\a.exe"), 0) << "the generic icon until it loads";
  ASSERT_TRUE(Pump([&cache] { return cache.entries() == 1; }));
  EXPECT_GT(cache.IndexOf(L"C:\\mock\\a.exe"), 0);
  EXPECT_EQ(loaded(), 1) << "the rows are painted again";
  cache.Show({L"C:\\mock\\a.exe"});
  EXPECT_EQ(cache.loading(), 0U);
  const std::vector<Call> calls = loader().calls();
  ASSERT_EQ(calls.size(), 1U) << "a second request does not load";
  EXPECT_EQ(calls.front().side, kSide);
  EXPECT_TRUE(calls.front().thread.starts_with(L"qi-io")) << calls.front().thread;
}

TEST_F(ImageIconCacheTest, AnUnreadableImageKeepsTheGenericIcon) {
  ImageIconCache& cache = Make();
  loader().Open();
  cache.Show({L"", L"C:\\mock\\missing.exe"});
  ASSERT_TRUE(Pump([&cache] { return cache.entries() == 1; }));
  EXPECT_EQ(cache.IndexOf(L"C:\\mock\\missing.exe"), 0);
  EXPECT_EQ(cache.IndexOf(L""), 0);
  EXPECT_EQ(loaded(), 0) << "nothing to paint";
  cache.Show({L"C:\\mock\\missing.exe"});
  EXPECT_EQ(cache.loading(), 0U) << "not read again";
  EXPECT_EQ(ImageList_GetImageCount(cache.images()), 1) << "the generic icon";
}

// Two loads at a time: while both wait, the rows scroll, and only what is then on screen loads.
TEST_F(ImageIconCacheTest, RowsScrolledAwayAreDropped) {
  ImageIconCache& cache = Make();
  cache.Show({L"1.exe", L"2.exe", L"3.exe", L"4.exe"});
  ASSERT_TRUE(Pump([this] { return loader().calls().size() == 2; }));
  EXPECT_EQ(cache.loading(), 2U) << "the bound";
  cache.Show({L"4.exe", L"5.exe"});
  loader().Open();
  ASSERT_TRUE(Pump([&cache] { return cache.entries() == 4; }));
  std::vector<std::wstring> paths = loader().paths();
  std::ranges::sort(paths);
  EXPECT_EQ(paths, (std::vector<std::wstring>{L"1.exe", L"2.exe", L"4.exe", L"5.exe"}));
  EXPECT_EQ(cache.IndexOf(L"3.exe"), 0);
}

// Copies of a system program past the bound through LoadImageIcon: each load's HICON is destroyed
// once its pixels are in the image list, so the USER count stays flat, and an evicted entry's slot
// is used again. The I/O workers become GUI threads before the guard.
TEST_F(ImageIconCacheTest, EvictionPastTheBoundKeepsUserCountsFlat) {
  constexpr std::size_t kEntries = 4;
  constexpr int kCopies = 12;
  std::array<wchar_t, MAX_PATH> system{};
  ASSERT_GT(GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size())), 0U);
  const test_support::ScopedTempDir folder;
  std::vector<std::wstring> paths;
  for (int i = 0; i < kCopies; ++i) {
    const std::filesystem::path copy = folder.path() / std::format(L"mockicon{:02}.exe", i);
    std::filesystem::copy_file(std::filesystem::path(system.data()) / L"cmd.exe", copy);
    paths.push_back(copy.wstring());
  }
  {
    PoolGate gate(workers(), workers::Pool::kIo, true);
    ASSERT_TRUE(Pump([&gate] { return gate.holding(); }));
  }
  ImageIconCache cache(
      workers(), dispatcher(), [] {}, &LoadImageIcon,
      ImageIconLimits{.entries = kEntries, .loads = 2});
  const wil::unique_himagelist none = cache.Reset(kSide, nullptr);
  const auto show = [&cache](const std::wstring& path) {
    cache.Show({path});
    ASSERT_TRUE(Pump([&cache] { return cache.loading() == 0; }));
    EXPECT_GT(cache.IndexOf(path), 0) << path;
  };
  ASSERT_NO_FATAL_FAILURE(show(paths.front()));
  const test_support::GdiUserCountGuard guard;
  for (const std::wstring& path : paths) {
    ASSERT_NO_FATAL_FAILURE(show(path));
  }
  EXPECT_EQ(cache.entries(), kEntries);
  EXPECT_EQ(cache.IndexOf(paths.front()), 0) << "the entry longest off screen went first";
  EXPECT_EQ(ImageList_GetImageCount(cache.images()), static_cast<int>(kEntries) + 1);
  EXPECT_EQ(guard.UserDelta(), 0);
}

// A DPI change while a load waits: its result is of the old side and dropped, and the same path
// loads again at the new one.
TEST_F(ImageIconCacheTest, ADpiChangeReRequestsTheVisibleRows) {
  ImageIconCache& cache = Make();
  cache.Show({L"C:\\mock\\a.exe"});
  ASSERT_TRUE(Pump([this] { return loader().calls().size() == 1; }));
  const wil::unique_himagelist old = cache.Reset(2 * kSide, nullptr);
  EXPECT_TRUE(old) << "the caller destroys the list its control used";
  cache.Show({L"C:\\mock\\a.exe"});
  loader().Open();
  ASSERT_TRUE(Pump([&cache] { return cache.entries() == 1 && cache.loading() == 0; }));
  const std::vector<Call> calls = loader().calls();
  ASSERT_EQ(calls.size(), 2U);
  EXPECT_EQ(calls.back().side, 2 * kSide);
  EXPECT_EQ(loaded(), 1) << "the old side's result paints nothing";
  int width = 0;
  int height = 0;
  ASSERT_NE(ImageList_GetIconSize(cache.images(), &width, &height), FALSE);
  EXPECT_EQ(width, 2 * kSide);
}

// Close, then the cache's destruction, with a load in its call: the late result is destroyed
// unused and nothing runs on the closed or destroyed cache.
TEST_F(ImageIconCacheTest, ALoadInFlightOutlivesCloseAndTheCache) {
  ImageIconCache& cache = Make();
  cache.Show({L"1.exe", L"2.exe", L"3.exe"});
  ASSERT_TRUE(Pump([this] { return loader().calls().size() == 2; }));
  cache.Close();
  loader().Open();
  Drain();
  EXPECT_EQ(cache.entries(), 0U);
  EXPECT_EQ(loaded(), 0);
  EXPECT_EQ(loader().calls().size(), 2U) << "no load starts after Close";

  GatedLoader second;
  auto destroyed = std::make_unique<ImageIconCache>(
      workers(), dispatcher(), [] { ADD_FAILURE() << "a result after the destruction"; },
      second.Loader());
  const wil::unique_himagelist none = destroyed->Reset(kSide, nullptr);
  destroyed->Show({L"4.exe"});
  ASSERT_TRUE(Pump([&second] { return second.calls().size() == 1; }));
  destroyed.reset();
  second.Open();
  Drain();
}

// The window's page asks again after WM_DPICHANGED, at the new side.
TEST_F(ImageIconCacheTest, TheListsIconsFollowTheWindowsDpi) {
  processes().Set(ManyMockProcesses(3, L"C:\\mock\\missing.exe"));
  Start();
  TakeSnapshot();
  ASSERT_TRUE(Pump([this] { return page().icons().entries() == 1; }));
  const HWND window = app().window().hwnd();
  const UINT dpi = GetDpiForWindow(window) * 2;
  RECT frame{};
  ASSERT_NE(GetWindowRect(window, &frame), FALSE);
  const auto value = static_cast<int>(dpi);
  static_cast<void>(SendMessageW(window, WM_DPICHANGED,
                                 static_cast<WPARAM>(MakeLParam(value, value)),
                                 std::bit_cast<LPARAM>(&frame)));
  EXPECT_EQ(page().icons().side(), GetSystemMetricsForDpi(SM_CXSMICON, dpi));
  EXPECT_EQ(ListView_GetImageList(page().list(), LVSIL_SMALL), page().icons().images());
  EXPECT_EQ(page().icons().entries(), 0U);
  ASSERT_TRUE(Pump([this] { return page().icons().entries() == 1; }));
}

TEST(LoadImageIconTest, AProgramHasAnIconAndAMissingFileNone) {
  std::array<wchar_t, MAX_PATH> system{};
  ASSERT_GT(GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size())), 0U);
  EXPECT_TRUE(LoadImageIcon(std::format(L"{}\\cmd.exe", system.data()), kSide));
  EXPECT_FALSE(LoadImageIcon(std::format(L"{}\\mocknosuchfile.exe", system.data()), kSide));
  EXPECT_FALSE(LoadImageIcon(L"", kSide));
}

TEST(LoadImageIconTest, AProgramUnderALongPathHasItsIcon) {
  std::array<wchar_t, MAX_PATH> system{};
  ASSERT_GT(GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size())), 0U);
  const test_support::ScopedTempDir folder;
  // The prefix lets the folder and the copy pass MAX_PATH whatever the system's setting.
  const std::wstring top = LR"(\\?\)" + folder.path().wstring() + L"\\deep";
  const auto remove = wil::scope_exit([&top] {
    std::error_code error;
    std::filesystem::remove_all(top, error);
    EXPECT_FALSE(error) << error.message();
  });
  ASSERT_NE(CreateDirectoryW(top.c_str(), nullptr), FALSE) << GetLastError();
  std::filesystem::path deep = top;
  while (deep.native().size() <= MAX_PATH) {
    deep /= L"mock folder with a name of forty characters";
    ASSERT_NE(CreateDirectoryW(deep.c_str(), nullptr), FALSE) << GetLastError();
  }
  const std::filesystem::path program = deep / L"mock.exe";
  ASSERT_NE(CopyFileW(std::format(L"{}\\cmd.exe", system.data()).c_str(), program.c_str(), TRUE),
            FALSE)
      << GetLastError();
  const std::wstring path = program.wstring();
  EXPECT_TRUE(LoadImageIcon(path, kSide));
  EXPECT_TRUE(LoadImageIcon(path.substr(std::wstring_view(LR"(\\?\)").size()), kSide));
}

// Bitmaps, not brushes: a deleted solid brush still counts (measured on 26300).
TEST(GuiResourcesTest, TheWin32CountsFollowThisProcess) {
  constexpr std::uint32_t kBitmaps = 10;
  static_cast<void>(IsGUIThread(TRUE));
  Win32GuiResources resources;
  const Result<snapshot::GuiObjectCounts> before =
      resources.Counts(GetCurrentProcess(), std::nullopt);
  ASSERT_TRUE(before) << before.error().ToString();
  EXPECT_EQ(before->gdi, GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS));
  EXPECT_EQ(before->user, GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS));
  {
    std::array<wil::unique_hbitmap, kBitmaps> bitmaps;
    for (wil::unique_hbitmap& bitmap : bitmaps) {
      bitmap.reset(CreateBitmap(1, 1, 1, 1, nullptr));
      ASSERT_TRUE(bitmap);
    }
    const Result<snapshot::GuiObjectCounts> held =
        resources.Counts(GetCurrentProcess(), std::nullopt);
    ASSERT_TRUE(held);
    EXPECT_EQ(held->gdi, before->gdi + kBitmaps);
  }
  const Result<snapshot::GuiObjectCounts> after =
      resources.Counts(GetCurrentProcess(), std::nullopt);
  ASSERT_TRUE(after);
  EXPECT_EQ(after->gdi, before->gdi);
  const Result<snapshot::GuiObjectCounts> none = resources.Counts(nullptr, std::nullopt);
  EXPECT_FALSE(none) << "0 with a last error is a failure";
}

// Another session's process is refused before the call: this process's own handle, named as of
// another session, gives no counts.
TEST(GuiResourcesTest, AnotherSessionsProcessIsNotAsked) {
  DWORD session = 0;
  ASSERT_NE(ProcessIdToSessionId(GetCurrentProcessId(), &session), FALSE);
  Win32GuiResources resources;
  EXPECT_TRUE(resources.Counts(GetCurrentProcess(), session));
  const Result<snapshot::GuiObjectCounts> other =
      resources.Counts(GetCurrentProcess(), session + 1);
  ASSERT_FALSE(other);
  EXPECT_EQ(other.error().code(), snapshot::kErrorOtherSession);
}

}  // namespace
}  // namespace qi::ui::test
