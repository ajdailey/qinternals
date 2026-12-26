// SetItemText into the buffer a list gives for a cell.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>

#include <array>
#include <string>
#include <string_view>

#include "qi/ui/report_list.h"

namespace qi::ui {
namespace {

constexpr std::size_t kBuffer = 8;

[[nodiscard]] std::wstring CellOf(std::wstring_view text) {
  std::array<wchar_t, kBuffer> buffer{};
  buffer.fill(L'x');
  LVITEMW item{};
  item.pszText = buffer.data();
  item.cchTextMax = static_cast<int>(buffer.size());
  SetItemText(item, text);
  return buffer.data();
}

TEST(ItemTextTest, AHiddenCharacterIsAMarkAndEndsNoText) {
  EXPECT_EQ(CellOf(std::wstring(L"a\0b\x202E"
                                L"c",
                                5)),
            L"a\xFFFD"
            L"b\xFFFD"
            L"c");
  EXPECT_EQ(CellOf(L"mock"), L"mock");
  EXPECT_EQ(CellOf(L""), L"");
}

TEST(ItemTextTest, ALongTextIsCut) {
  EXPECT_EQ(CellOf(L"1234567"), L"1234567");
  EXPECT_EQ(CellOf(L"12345678"), L"1234567");
}

TEST(ItemTextTest, AnItemWithoutABufferIsLeft) {
  LVITEMW item{};
  SetItemText(item, L"mock");
  EXPECT_EQ(item.pszText, nullptr);
}

}  // namespace
}  // namespace qi::ui
