#pragma once

#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/log_sink.h"

namespace qi::test_support {

// A LogSink that keeps every line, all levels enabled, each as "<LEVEL> <message>" (the component
// is not kept). With `echo`, each line is also written to stderr and flushed, for a child process
// the test reads.
class RecordingLogSink final : public LogSink {
 public:
  explicit RecordingLogSink(bool echo = false) noexcept : echo_(echo) {}

  [[nodiscard]] bool Enabled(LogLevel /*level*/) const noexcept override { return true; }
  void Write(LogLevel level, std::wstring_view component,
             std::wstring_view message) noexcept override;

  [[nodiscard]] std::vector<std::wstring> Lines();
  // Lines that contain `text`.
  [[nodiscard]] std::size_t Count(std::wstring_view text);

 private:
  bool echo_;
  std::mutex mutex_;
  std::vector<std::wstring> lines_;
};

}  // namespace qi::test_support
