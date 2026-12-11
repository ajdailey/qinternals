#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "qi/common/log_sink.h"
#include "qi/native/system_info.h"

namespace qi::log {

// "ERROR", "WARN", "INFO", "DEBUG" or "TRACE".
[[nodiscard]] std::wstring_view LevelName(LogLevel level) noexcept;

// The level `-d` names: error, warn, info, debug or trace, ASCII case ignored.
[[nodiscard]] std::optional<LogLevel> ParseLevel(std::wstring_view name) noexcept;

// Replaces the C0 controls (CR, LF, TAB and ESC among them), DEL, NEL, U+2028 and U+2029 with
// '_': one message stays one line, and no escape sequence reaches a console.
void NeutralizeControls(std::wstring& text) noexcept;

// One log line, without a line end:
// "2026-12-07T14:03:05.123-05:00 WARN  [qi-io-1] workers - message". The thread, component and
// message have their controls neutralized.
[[nodiscard]] std::wstring FormatLine(const native::LocalTime& time, LogLevel level,
                                      std::wstring_view thread, std::wstring_view component,
                                      std::wstring_view message);

}  // namespace qi::log
