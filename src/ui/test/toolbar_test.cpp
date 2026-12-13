// The toolbar: icon-only buttons of one width, as high as the icon and its padding, each icon
// centered, at the window's DPI under both themes and after a DPI change, laid out above the tab
// strip, and each button's tip as its tooltip control reads it.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>
#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "gui_fixture.h"
#include "qi/ui/icons.h"
#include "qi/ui/main_window.h"
#include "qi/ui/window.h"

namespace qi::ui::test {
namespace {

constexpr std::size_t kTipLength = 1024;
constexpr unsigned kLowWordMask = 0xFFFF;
constexpr unsigned kHighWordShift = 16;

// Each button's command and the tip its tooltip shows: the name and the shortcut.
constexpr std::array<std::pair<CommandId, std::wstring_view>, kToolCount> kTips{{
    {CommandId::kOpenCapture, L"Open Capture (Ctrl+O)"},
    {CommandId::kSaveCapture, L"Save Capture (Ctrl+S)"},
    {CommandId::kCapture, L"Start or Stop Capture (Ctrl+E)"},
    {CommandId::kAutoscroll, L"Autoscroll (Ctrl+Shift+A)"},
    {CommandId::kPauseUpdates, L"Pause Updates (Space)"},
    {CommandId::kClear, L"Clear (Ctrl+X)"},
    {CommandId::kFilter, L"Filter (Ctrl+R)"},
    {CommandId::kHighlight, L"Highlight (Ctrl+Shift+H)"},
    {CommandId::kFindHandle, L"Find Handle or DLL (Ctrl+Shift+F)"},
    {CommandId::kUnlock, L"Unlock (Ctrl+U)"},
    {CommandId::kProperties, L"Properties (Enter)"},
    {CommandId::kKill, L"Kill (Del)"},
}};

// The box of the pixels in `area` that differ from `background` (`at` reads one); empty when none
// does.
[[nodiscard]] RECT DrawnBox(const std::function<COLORREF(int, int)>& at, const RECT& area,
                            COLORREF background) {
  RECT box{.left = area.right, .top = area.bottom, .right = area.left, .bottom = area.top};
  for (int y = area.top; y < area.bottom; ++y) {
    for (int x = area.left; x < area.right; ++x) {
      if (at(x, y) != background) {
        box = RECT{.left = std::min<LONG>(box.left, x),
                   .top = std::min<LONG>(box.top, y),
                   .right = std::max<LONG>(box.right, x + 1),
                   .bottom = std::max<LONG>(box.bottom, y + 1)};
      }
    }
  }
  return box;
}

// One image of a toolbar image list, drawn on its button's background.
struct ToolImage {
  HIMAGELIST images = nullptr;
  int image = 0;
  int side = 0;  // The icon square's side.
  COLORREF background = 0;
};

// Where `tool` draws inside its icon square (ImageList_Draw): the artwork's own margins, which
// differ side to side. nullopt when the draw fails or draws nothing.
[[nodiscard]] std::optional<RECT> GlyphBox(const ToolImage& tool) {
  const wil::unique_hdc_window screen = wil::GetDC(nullptr);
  if (!screen) {
    return std::nullopt;
  }
  const wil::unique_hdc memory(CreateCompatibleDC(screen.get()));
  const wil::unique_hbitmap bitmap(CreateCompatibleBitmap(screen.get(), tool.side, tool.side));
  const wil::unique_hbrush fill(CreateSolidBrush(tool.background));
  if (!memory || !bitmap || !fill) {
    return std::nullopt;
  }
  bool drawn = false;
  {
    const auto selected = wil::SelectObject(memory.get(), bitmap.get());
    const RECT square{.left = 0, .top = 0, .right = tool.side, .bottom = tool.side};
    drawn = FillRect(memory.get(), &square, fill.get()) != 0 &&
            ImageList_Draw(tool.images, tool.image, memory.get(), 0, 0, ILD_NORMAL) != FALSE;
  }
  if (!drawn) {
    return std::nullopt;
  }
  const Pixels pixels(bitmap.get(), SIZE{.cx = tool.side, .cy = tool.side});
  if (pixels.empty()) {
    return std::nullopt;
  }
  const RECT box =
      DrawnBox([&pixels](int x, int y) { return pixels.At(x, y); },
               RECT{.left = 0, .top = 0, .right = tool.side, .bottom = tool.side}, tool.background);
  if (box.right <= box.left || box.bottom <= box.top) {
    return std::nullopt;
  }
  return box;
}

class ToolbarTest : public GuiTest {
 protected:
  // At `dpi`, every button but Pause Updates is disabled, none is hot or pressed, each is as high
  // as the icon `side` plus kToolPadding scaled, which ApplyIcons sets, and as wide as every other.
  // The toolbar is at least that high, above the tab strip. In each item the pixels that differ
  // from the toolbar's background fit one icon square, so no text is drawn, and the icon is
  // centered within 1 px: the drawn box less the artwork's own margins (GlyphBox) places the
  // square. With `smaller`, some icon draws larger than `smaller`: the icons took the new size.
  void ExpectIconOnly(int side, UINT dpi, std::optional<int> smaller) {
    const HWND toolbar = app().window().toolbar();
    const int height = side + MulDiv(kToolPadding, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
    const auto size = static_cast<std::uintptr_t>(SendMessageW(toolbar, TB_GETBUTTONSIZE, 0, 0));
    EXPECT_EQ(static_cast<int>((size >> kHighWordShift) & kLowWordMask), height)
        << "TB_GETBUTTONSIZE height";
    RECT bar{};
    RECT strip{};
    ASSERT_NE(GetWindowRect(toolbar, &bar), FALSE);
    ASSERT_NE(GetWindowRect(app().window().tabs(), &strip), FALSE);
    EXPECT_GE(bar.bottom - bar.top, height) << "the toolbar is laid out to its buttons";
    EXPECT_GE(strip.top, bar.bottom) << "the tab strip sits below the toolbar";
    const auto disabled =
        std::bit_cast<HIMAGELIST>(SendMessageW(toolbar, TB_GETDISABLEDIMAGELIST, 0, 0));
    const auto enabled = std::bit_cast<HIMAGELIST>(SendMessageW(toolbar, TB_GETIMAGELIST, 0, 0));
    ASSERT_NE(disabled, nullptr);
    ASSERT_NE(enabled, nullptr);
    const CapturedWindow captured(toolbar);
    ASSERT_TRUE(captured.ok());
    // Past the last button: the toolbar's background, the parent's erase under Light and the
    // custom draw's fill under Dark.
    const COLORREF background =
        captured.At(POINT{.x = bar.right - 2, .y = bar.top + ((bar.bottom - bar.top) / 2)});
    ASSERT_EQ(background, app().theme().palette().window) << "the copy holds the toolbar";
    POINT origin{};
    static_cast<void>(ClientToScreen(toolbar, &origin));
    int width = 0;
    int largest = 0;
    for (int i = 0; std::cmp_less(i, kToolCount); ++i) {
      const CommandId command = kTips.at(static_cast<std::size_t>(i)).first;
      const bool on = command == CommandId::kPauseUpdates || command == CommandId::kFindHandle;
      EXPECT_EQ(SendMessageW(toolbar, TB_ISBUTTONENABLED, static_cast<WPARAM>(command), 0) != 0, on)
          << "button " << i;
      RECT item{};
      ASSERT_NE(SendMessageW(toolbar, TB_GETITEMRECT, static_cast<WPARAM>(i),
                             std::bit_cast<LPARAM>(&item)),
                0);
      const int item_width = item.right - item.left;
      const int item_height = item.bottom - item.top;
      width = i == 0 ? item_width : width;
      EXPECT_EQ(item_width, width) << "button " << i << " is as wide as button 0";
      EXPECT_GE(item_width, side) << "button " << i;
      EXPECT_EQ(item_height, height) << "button " << i;
      TBBUTTON button{};
      ASSERT_NE(SendMessageW(toolbar, TB_GETBUTTON, static_cast<WPARAM>(i),
                             std::bit_cast<LPARAM>(&button)),
                0);
      const std::optional<RECT> glyph = GlyphBox(ToolImage{.images = on ? enabled : disabled,
                                                           .image = button.iBitmap,
                                                           .side = side,
                                                           .background = background});
      if (!glyph) {
        ADD_FAILURE() << "button " << i << " image " << button.iBitmap << " draws nothing";
        continue;
      }
      static_cast<void>(OffsetRect(&item, origin.x, origin.y));
      const RECT drawn =
          DrawnBox([&captured](int x, int y) { return captured.At(POINT{.x = x, .y = y}); }, item,
                   background);
      const int drawn_width = drawn.right - drawn.left;
      const int drawn_height = drawn.bottom - drawn.top;
      EXPECT_GT(drawn_width, 0) << "button " << i << " draws its icon";
      if (drawn_width <= 0) {
        continue;
      }
      EXPECT_LE(drawn_width, side) << "button " << i << " draws only its icon";
      EXPECT_LE(drawn_height, side) << "button " << i << " draws only its icon";
      // The icon square's offset in the item, from each edge of the drawn box, within 1 px of the
      // centered offset.
      const int across = (item_width - side) / 2;
      const int down = (item_height - side) / 2;
      EXPECT_LE(std::abs((drawn.left - item.left - glyph->left) - across), 1)
          << "button " << i << " centers its icon across (left edge)";
      EXPECT_LE(std::abs((drawn.right - item.left - glyph->right) - across), 1)
          << "button " << i << " centers its icon across (right edge)";
      EXPECT_LE(std::abs((drawn.top - item.top - glyph->top) - down), 1)
          << "button " << i << " centers its icon down (top edge)";
      EXPECT_LE(std::abs((drawn.bottom - item.top - glyph->bottom) - down), 1)
          << "button " << i << " centers its icon down (bottom edge)";
      largest = std::max({largest, drawn_width, drawn_height});
    }
    if (smaller) {
      EXPECT_GT(largest, *smaller) << "the icons draw at the new size";
    }
  }
};

// Under Light, then under Dark, whose toolbar background is the custom draw's.
TEST_F(ToolbarTest, TheButtonsShowTheirIconsOnly) {
  Start();
  const HWND window = app().window().hwnd();
  ASSERT_NE(app().window().icons(), nullptr);
  const int side = app().window().icons()->side();
  ExpectIconOnly(side, GetDpiForWindow(window), std::nullopt);
  Command(static_cast<int>(CommandId::kThemeDark));
  ASSERT_TRUE(Pump([this] { return app().theme().dark(); }));
  Settle();
  ExpectIconOnly(side, GetDpiForWindow(window), std::nullopt);
}

// WM_DPICHANGED with 1.5 times the window's DPI, as a move to a 150% monitor sends it: the window
// takes the DPI from the message, so once the icon cache for it arrives the toolbar is laid out
// again at the larger icon size. The
// window's own DPI does not change, so this covers the message's path only; the live change is
// read back on the desktop.
TEST_F(ToolbarTest, TheButtonsStayIconOnlyAfterADpiChange) {
  Start();
  const HWND window = app().window().hwnd();
  const int before = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForWindow(window));
  const UINT dpi = GetDpiForWindow(window) * 3 / 2;
  RECT frame{};
  ASSERT_NE(GetWindowRect(window, &frame), FALSE);
  const auto value = static_cast<int>(dpi);
  static_cast<void>(SendMessageW(window, WM_DPICHANGED,
                                 static_cast<WPARAM>(MakeLParam(value, value)),
                                 std::bit_cast<LPARAM>(&frame)));
  // The cache for the new DPI is built on a worker and swapped in when it arrives.
  const int side = GetSystemMetricsForDpi(SM_CXSMICON, dpi);
  ASSERT_TRUE(Pump([this, side] {
    const IconCache* icons = app().window().icons();
    return icons != nullptr && icons->side() == side;
  }));
  ASSERT_GT(side, before);
  ExpectIconOnly(side, dpi, before);
}

// The tooltip control asks the toolbar for a button's text with TTN_GETDISPINFOW (the tool's text
// is LPSTR_TEXTCALLBACKW); the toolbar answers from TBN_GETINFOTIPW, from the button's own text,
// or from the parent's TTN_GETDISPINFOW. The test sends the same request.
TEST_F(ToolbarTest, EveryTipIsItsToolsTipString) {
  Start();
  const HWND toolbar = app().window().toolbar();
  const auto tooltip = std::bit_cast<HWND>(SendMessageW(toolbar, TB_GETTOOLTIPS, 0, 0));
  ASSERT_NE(tooltip, nullptr);
  for (const auto& [command, expected] : kTips) {
    const auto id = static_cast<UINT_PTR>(command);
    std::array<wchar_t, kTipLength> buffer{};
    TTTOOLINFOW tool{};
    tool.cbSize = sizeof(TTTOOLINFOW);
    tool.hwnd = toolbar;
    tool.uId = id;
    tool.lpszText = buffer.data();
    EXPECT_NE(SendMessageW(tooltip, TTM_GETTOOLINFOW, 0, std::bit_cast<LPARAM>(&tool)), 0)
        << std::wstring(expected);
    EXPECT_EQ(std::bit_cast<std::intptr_t>(tool.lpszText),
              std::bit_cast<std::intptr_t>(LPSTR_TEXTCALLBACKW))
        << std::wstring(expected) << " reads its text through TTN_GETDISPINFOW";
    // As the tooltip control sends it: lpszText points at szText, flags and lParam from the tool.
    NMTTDISPINFOW request{};
    request.hdr = NMHDR{.hwndFrom = tooltip, .idFrom = id, .code = TTN_GETDISPINFOW};
    request.uFlags = tool.uFlags;
    request.lParam = tool.lParam;
    request.lpszText = std::data(request.szText);
    static_cast<void>(
        SendMessageW(toolbar, WM_NOTIFY, static_cast<WPARAM>(id), std::bit_cast<LPARAM>(&request)));
    // The answer is a string pointer; a resource id (MAKEINTRESOURCE) is not.
    const wchar_t* const text = request.lpszText;
    if (text == nullptr || std::bit_cast<std::uintptr_t>(text) <= kLowWordMask) {
      ADD_FAILURE() << std::wstring(expected) << " answered no string";
      continue;
    }
    EXPECT_EQ(std::wstring_view(text), expected);
  }
}

}  // namespace
}  // namespace qi::ui::test
