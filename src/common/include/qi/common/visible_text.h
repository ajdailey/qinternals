#pragma once

#include <span>
#include <string>

namespace qi {

// What a hidden character shows as: U+FFFD, the replacement character.
inline constexpr wchar_t kHiddenMark = 0xFFFD;

// For text another program or file chose, on its way to a window, a terminal or the log: replaces
// each UTF-16 unit of a control character (NUL, tab and line breaks among them), a direction mark,
// another character that shows nothing, or an unpaired surrogate with kHiddenMark. The length
// stays. Text of every language stays, with its combining characters, spaces and emoji:
// - U+200B to U+200D stay between two characters of the scripts that use them (Arabic, those of
//   India and Southeast Asia), and U+200D between two emoji;
// - a variation selector stays after a character that has variants, such as an emoji, a Mongolian
//   letter or a CJK ideograph;
// - tag characters stay in the flags of England, Scotland and Wales.
// CSV and .qic files take the text as it is.
void MarkHidden(std::span<wchar_t> text) noexcept;

// `text` after MarkHidden. Moved text is not copied.
[[nodiscard]] std::wstring VisibleText(std::wstring text) noexcept;

}  // namespace qi
