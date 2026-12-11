#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include "qi/common/expected.h"

namespace qi::log {

// An open debug log file.
class LogFile {
 public:
  LogFile(const LogFile&) = delete;
  LogFile& operator=(const LogFile&) = delete;
  LogFile(LogFile&&) = delete;
  LogFile& operator=(LogFile&&) = delete;
  virtual ~LogFile() = default;

  [[nodiscard]] virtual Result<void> Write(std::span<const std::byte> bytes) = 0;
  [[nodiscard]] virtual Result<std::uint64_t> Size() const = 0;

 protected:
  LogFile() = default;
};

// The file operations of the debug log file: the seam tests use to stall or fail a write.
class LogFiles {
 public:
  LogFiles(const LogFiles&) = delete;
  LogFiles& operator=(const LogFiles&) = delete;
  LogFiles(LogFiles&&) = delete;
  LogFiles& operator=(LogFiles&&) = delete;
  virtual ~LogFiles() = default;

  // Opens `path` for appending; ERROR_SHARING_VIOLATION while another process appends to it.
  [[nodiscard]] virtual Result<std::unique_ptr<LogFile>> Open(const std::wstring& path) = 0;
  // Moves `from` over `to`.
  [[nodiscard]] virtual Result<void> Move(const std::wstring& from, const std::wstring& to) = 0;

 protected:
  LogFiles() = default;
};

// native::AppendFile and native::MoveFileReplacing.
class NativeLogFiles final : public LogFiles {
 public:
  NativeLogFiles() = default;

  [[nodiscard]] Result<std::unique_ptr<LogFile>> Open(const std::wstring& path) override;
  [[nodiscard]] Result<void> Move(const std::wstring& from, const std::wstring& to) override;
};

}  // namespace qi::log
