// The characters MarkHidden replaces and the ones it leaves. Each literal is UTF-16 units, so a
// character past U+FFFF is written as its two surrogates.

#include "qi/common/visible_text.h"

#include <gtest/gtest.h>

#include <initializer_list>
#include <string>
#include <utility>

namespace qi {
namespace {

// `text` with each kHiddenMark as '?', which no text here has.
[[nodiscard]] std::wstring Marked(std::wstring text) {
  std::wstring shown = VisibleText(std::move(text));
  for (wchar_t& c : shown) {
    c = c == kHiddenMark ? L'?' : c;
  }
  return shown;
}

TEST(VisibleTextTest, AControlCharacterIsAMark) {
  EXPECT_EQ(Marked(L"a\r\n\tb\x1b[2Jc"), L"a???b?[2Jc");
  EXPECT_EQ(Marked(std::wstring(L"a\0b", 3)), L"a?b");
  EXPECT_EQ(Marked(L"\x01\x1f ~\x7f\x80\x9b\x9f\x00a0\x4e2d"), L"?? ~????\x00a0\x4e2d");
  EXPECT_EQ(Marked(L""), L"");
}

TEST(VisibleTextTest, ADirectionMarkAndAnInvisibleCharacterAreMarks) {
  for (const wchar_t hidden :
       {L'\x00AD', L'\x034F', L'\x061C', L'\x115F', L'\x17B4', L'\x180E', L'\x200B', L'\x200C',
        L'\x200D', L'\x200E', L'\x200F', L'\x2028', L'\x2029', L'\x202A', L'\x202E', L'\x2060',
        L'\x2066', L'\x2069', L'\x3164', L'\xFE0F', L'\xFEFF', L'\xFFA0', L'\xFFF9', L'\xFFFF'}) {
    const std::wstring text = std::wstring(L"mock") + hidden + L"exe";
    EXPECT_EQ(Marked(text), L"mock?exe") << std::hex << static_cast<unsigned>(hidden);
  }
  EXPECT_EQ(Marked(L"a\xDB40\xDC41"
                   L"b"),
            L"a??b");  // A tag character.
  EXPECT_EQ(Marked(L"a\xDB40\xDD00"
                   L"b"),
            L"a??b");  // An ideographic variation selector.
}

TEST(VisibleTextTest, AnUnpairedSurrogateIsAMark) {
  EXPECT_EQ(Marked(L"a\xD800"
                   L"b"),
            L"a?b");
  EXPECT_EQ(Marked(L"a\xDC00\xD800"), L"a??");
  EXPECT_EQ(Marked(L"\xD83D\xD83D\xDE00"), L"?\xD83D\xDE00");
}

TEST(VisibleTextTest, OrdinaryTextStays) {
  for (const std::wstring& text : std::initializer_list<std::wstring>{
           L"C:\\Users\\mock\\report (2).txt",
           L"r\x00E9sum\x00E9 re\x0301sume\x0301",                      // Composed and combining.
           L"\x4E2D\x6587\x3000\xD55C\xAE00 \x05E9\x05DC\x05D5\x05DD",  // Ideographic space.
           L"\x0645\x06CC\x200C\x062E\x0648\x0627\x0647\x0645",         // Persian, U+200C.
           L"\x0915\x094D\x200D\x0937",                                 // Hindi, U+200D.
           L"\x1780\x200B\x1781",                                       // Khmer, U+200B.
           L"\x1820\x180B\x1821",                                       // Mongolian selector.
           L"\x845B\xDB40\xDD00",                                       // Ideographic selector.
           L"\x2764\xFE0F\x200D\xD83D\xDD25",                           // Heart on fire.
           L"\xD83D\xDC69\xD83C\xDFFD\x200D\xD83D\xDCBB",               // Woman, tone, laptop.
           L"1\xFE0F\x20E3 \x00A9\xFE0F",                               // Keycap, copyright.
           L"\xD83C\xDFF4\xDB40\xDC67\xDB40\xDC62\xDB40\xDC65\xDB40\xDC6E\xDB40\xDC67\xDB40\xDC7F",
           L"\xFFFD"}) {
    EXPECT_EQ(VisibleText(text), text);
  }
}

TEST(VisibleTextTest, AJoinerOrSelectorOutOfItsPlaceIsAMark) {
  EXPECT_EQ(Marked(L"\x0645\x200C"), L"\x0645?");
  EXPECT_EQ(Marked(L"\x0645\x200C\x200C\x0645"), L"\x0645??\x0645");
  EXPECT_EQ(Marked(L"\x0645\x200C\x061C"), L"\x0645??");
  EXPECT_EQ(Marked(L"\x4E2D\x200D\x4E2D"), L"\x4E2D?\x4E2D");
  EXPECT_EQ(Marked(L"\x2764\xFE0F\xFE0F"), L"\x2764\xFE0F?");
  EXPECT_EQ(Marked(L"\x202E\xFE0F"), L"??");
  EXPECT_EQ(Marked(L"1\xFE0F"), L"1?");
  // A black flag with other tags than a region's.
  EXPECT_EQ(Marked(L"\xD83C\xDFF4\xDB40\xDC67\xDB40\xDC7F"), L"\xD83C\xDFF4????");
}

TEST(VisibleTextTest, MovedTextIsNotCopied) {
  constexpr std::size_t kLong = 4096;
  std::wstring text(kLong, L'm');
  const wchar_t* const at = text.data();
  EXPECT_EQ(VisibleText(std::move(text)).data(), at);
}

}  // namespace
}  // namespace qi
