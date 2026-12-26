#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/native/folders.h"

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

  // Opens `name` in `folder` for appending; ERROR_SHARING_VIOLATION while another process appends
  // to it.
  [[nodiscard]] virtual Result<std::unique_ptr<LogFile>> Open(const native::HeldDirectory& folder,
                                                              std::wstring_view name) = 0;
  // Renames `names.from` in `folder` to `names.to`, over a file there.
  [[nodiscard]] virtual Result<void> Move(const native::HeldDirectory& folder,
                                          const native::NameChange& names) = 0;

 protected:
  LogFiles() = default;
};

// native::AppendFile and native::RenameReplacing.
class NativeLogFiles final : public LogFiles {
 public:
  NativeLogFiles() = default;

  [[nodiscard]] Result<std::unique_ptr<LogFile>> Open(const native::HeldDirectory& folder,
                                                      std::wstring_view name) override;
  [[nodiscard]] Result<void> Move(const native::HeldDirectory& folder,
                                  const native::NameChange& names) override;
};

}  // namespace qi::log
