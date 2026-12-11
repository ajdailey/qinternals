#include "qi/test_support/recording_log_sink.h"

#include <algorithm>
#include <cstdio>
#include <exception>

namespace qi::test_support {
namespace {

[[nodiscard]] std::wstring_view LevelName(LogLevel level) noexcept {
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

}  // namespace

void RecordingLogSink::Write(LogLevel level, std::wstring_view /*component*/,
                             std::wstring_view message) noexcept {
  try {
    std::wstring text(LevelName(level));
    text.append(L" ").append(message);
    const std::scoped_lock lock(mutex_);
    if (echo_) {
      std::fputws((text + L"\n").c_str(), stderr);
      std::fflush(stderr);
    }
    lines_.push_back(std::move(text));
  } catch (...) {
    std::terminate();  // A test sink out of memory: the run is lost anyway.
  }
}

std::vector<std::wstring> RecordingLogSink::Lines() {
  const std::scoped_lock lock(mutex_);
  return lines_;
}

std::size_t RecordingLogSink::Count(std::wstring_view text) {
  const std::scoped_lock lock(mutex_);
  return static_cast<std::size_t>(std::ranges::count_if(
      lines_, [text](const std::wstring& line) { return line.find(text) != std::wstring::npos; }));
}

}  // namespace qi::test_support
