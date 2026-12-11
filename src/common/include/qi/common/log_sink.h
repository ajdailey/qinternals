#pragma once

#include <cstdint>
#include <string_view>

namespace qi {

// Severity of a log line, most severe first.
enum class LogLevel : std::uint8_t {
  kError,
  kWarn,
  kInfo,
  kDebug,
  kTrace,
};

// Where QInternals writes its own log lines. Any thread writes; an implementation is
// thread-safe. A caller formats a message only when Enabled returns true for its level.
// `component` names the library or program that logs (L"workers"); `message` is one line.
class LogSink {
 public:
  LogSink(const LogSink&) = delete;
  LogSink& operator=(const LogSink&) = delete;
  LogSink(LogSink&&) = delete;
  LogSink& operator=(LogSink&&) = delete;
  virtual ~LogSink() = default;

  [[nodiscard]] virtual bool Enabled(LogLevel level) const noexcept = 0;
  virtual void Write(LogLevel level, std::wstring_view component,
                     std::wstring_view message) noexcept = 0;

 protected:
  LogSink() = default;
};

}  // namespace qi
