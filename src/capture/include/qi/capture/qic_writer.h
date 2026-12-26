#pragma once

#include <cstdint>
#include <functional>
#include <stop_token>
#include <string>
#include <string_view>

#include "qi/capture/capture_file.h"
#include "qi/capture/event_store.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"

namespace qi::native {
class ReplacingFile;
}  // namespace qi::native

namespace qi::capture {

// The names this PC gives paths now. A path that no drive of the last answer covers, other than a
// network path, is handed in as `missed`, so that a drive added since is found; empty at first.
using PathNameSource = std::function<PathNames(std::wstring_view missed)>;

// A file QicWriter wrote.
struct QicFile {
  std::uint64_t rows = 0;
  std::wstring path{};  // Another than the one asked for when that name could not be had.
  bool held = false;    // native::PlacedFile::held.
};

// Saves a capture's rows in QInternals' own format (docs/qic-format.md), which QicReader loads.
class QicWriter {
 public:
  // Rows written so far, and of how many; called every 1,024 rows and at the end.
  using Progress = std::function<void(std::uint64_t written, std::uint64_t total)>;

  // `names` can be empty: the file then has no names. `log`, if not null, is
  // ReplacingOptions::log of the files Write creates.
  explicit QicWriter(CaptureFacts facts, PathNameSource names = {}, LogSink* log = nullptr);

  // Writes `rows` to `file` and puts it at its path last, or where ReplacingFile::CommitOrKeep
  // leaves it when that fails. Fails with ERROR_CANCELLED once `stop`
  // is requested, looked at before each section (1 MiB of rows at most) and by CommitOrKeep; with
  // ERROR_INVALID_DATA for a clock or a row whose time the format does not hold, which no capture
  // of a running system has; with ERROR_FILE_TOO_LARGE for more than a reader takes; or with the
  // file's error. Its path is then as it was, and the temporary file is deleted. Blocks: call it
  // from a worker.
  [[nodiscard]] Result<QicFile> Write(const StoreView& rows, native::ReplacingFile file,
                                      const std::stop_token& stop, const Progress& progress) const;
  // Write to a new file at `path`, which this user, administrators and SYSTEM may open
  // (native::Readers::kUserAndAdministrators).
  [[nodiscard]] Result<QicFile> Write(const StoreView& rows, const std::wstring& path,
                                      const std::stop_token& stop, const Progress& progress) const;

 private:
  CaptureFacts facts_;
  PathNameSource names_;
  LogSink* log_;
};

}  // namespace qi::capture
