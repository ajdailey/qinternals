#include "qi/log/line_format.h"

#include <algorithm>
#include <cstdlib>
#include <format>

namespace qi::log {
namespace {

constexpr int kMinutesPerHour = 60;

constexpr wchar_t kFirstPrintable = 0x20;
constexpr wchar_t kDelete = 0x7F;
constexpr wchar_t kNextLine = 0x85;
constexpr wchar_t kLineSeparator = 0x2028;
constexpr wchar_t kParagraphSeparator = 0x2029;

[[nodiscard]] bool IsControl(wchar_t c) noexcept {
  return c < kFirstPrintable || c == kDelete || c == kNextLine || c == kLineSeparator ||
         c == kParagraphSeparator;
}

[[nodiscard]] wchar_t LowerAscii(wchar_t c) noexcept {
  return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c;
}

}  // namespace

std::wstring_view LevelName(LogLevel level) noexcept {
  switch (level) {
    case LogLevel::kError:
      return L"ERROR";
    case LogLevel::kWarn:
      return L"WARN";
    case LogLevel::kInfo:
      return L"INFO";
    case LogLevel::kDebug:
      return L"DEBUG";
    case LogLevel::kTrace:
      return L"TRACE";
  }
  return L"?";
}

std::optional<LogLevel> ParseLevel(std::wstring_view name) noexcept {
  for (const LogLevel level :
       {LogLevel::kError, LogLevel::kWarn, LogLevel::kInfo, LogLevel::kDebug, LogLevel::kTrace}) {
    const std::wstring_view expected = LevelName(level);
    if (std::ranges::equal(name, expected,
                           [](wchar_t a, wchar_t b) { return LowerAscii(a) == LowerAscii(b); })) {
      return level;
    }
  }
  return std::nullopt;
}

void NeutralizeControls(std::wstring& text) noexcept {
  std::ranges::replace_if(text, IsControl, L'_');
}

std::wstring FormatLine(const native::LocalTime& time, LogLevel level, std::wstring_view thread,
                        std::wstring_view component, std::wstring_view message) {
  std::wstring fields;
  fields.append(thread).append(L"] ").append(component).append(L" - ").append(message);
  NeutralizeControls(fields);
  const int offset = std::abs(time.offset_minutes);
  return std::format(L"{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}{}{:02}:{:02} {:<5} [{}", time.year,
                     time.month, time.day, time.hour, time.minute, time.second, time.millisecond,
                     time.offset_minutes < 0 ? L'-' : L'+', offset / kMinutesPerHour,
                     offset % kMinutesPerHour, LevelName(level), fields);
}

}  // namespace qi::log
