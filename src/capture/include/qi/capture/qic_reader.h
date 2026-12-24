#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <stop_token>
#include <string>

#include "qi/capture/capture_file.h"
#include "qi/common/expected.h"

namespace qi::capture {

// What a capture file may take. A saved store takes less than its StoreLimits, 1 GiB at most.
struct QicLimits {
  static constexpr std::uint64_t kDefaultBytes = std::uint64_t{2} << 30;

  std::uint64_t content_bytes = kDefaultBytes;   // All sections, uncompressed.
  std::uint64_t retained_bytes = kDefaultBytes;  // LoadedCapture::retained.
};

// Loads a file QicWriter wrote (docs/qic-format.md). The file can hold anything: each offset,
// length, count, number and enumeration is checked before it is used, and a LoadedCapture names
// nothing outside its own tables. Errors:
// - ERROR_BAD_FORMAT: not a capture file.
// - ERROR_UNKNOWN_REVISION: another version of the format.
// - ERROR_FILE_CORRUPT: cut, damaged or made wrong; the text names the section and its offset.
// - ERROR_FILE_TOO_LARGE: past the limits.
// - ERROR_OUTOFMEMORY, ERROR_CANCELLED once `stop` is requested, looked at before each section.
// - The error of opening or reading the file.
class QicReader {
 public:
  explicit QicReader(const QicLimits& limits = {}) : limits_(limits) {}

  // Reads the file, which nobody can write meanwhile: ERROR_SHARING_VIOLATION while a program can.
  // Blocks: call it from a worker.
  [[nodiscard]] Result<LoadedCapture> Load(const std::wstring& path,
                                           const std::stop_token& stop) const;
  // Reads the bytes of a file.
  [[nodiscard]] Result<LoadedCapture> Load(std::span<const std::byte> file,
                                           const std::stop_token& stop) const;

 private:
  QicLimits limits_;
};

}  // namespace qi::capture
