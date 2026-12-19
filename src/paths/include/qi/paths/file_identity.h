#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "qi/common/expected.h"
#include "qi/native/devices.h"
#include "qi/native/open_file.h"

namespace qi::paths {

// A file as the file system identifies it, plus the fields that change when its content is written.
// The key of enrich's caches, which skip a file on FAT or exFAT; unlock's holder match uses
// SameFile alone. A write shows in the times at the latest once the writer closes its handle.
struct FileIdentity {
  std::uint64_t volume_serial = 0;
  // NTFS uses the low 64 bits, ReFS all; on FAT, FAT32 or exFAT without FileIdInfo, the low 64 bits
  // are the file index.
  std::array<std::uint8_t, native::kFileIdBytes> file_id{};
  std::uint64_t last_write = 0;  // FILETIME units.
  // FILETIME units. Also moves when last_write is set back, and with a rename, a new link or an
  // attribute: a file can then differ here with its content unchanged.
  std::uint64_t change_time = 0;
  std::uint64_t size = 0;

  // Same volume and file ID: one file, under any of its names (hard links).
  [[nodiscard]] bool SameFile(const FileIdentity& other) const noexcept {
    return volume_serial == other.volume_serial && file_id == other.file_id;
  }

  friend bool operator==(const FileIdentity&, const FileIdentity&) = default;
};

// The identity of the file or folder at `path`, opened with FILE_READ_ATTRIBUTES and every share
// mode, so an open by another process does not block it. A replaced file (a new file moved over
// the name) has a new file ID.
[[nodiscard]] Result<FileIdentity> Identify(const std::wstring& path);
// The identity of an open file, through its handle.
[[nodiscard]] Result<FileIdentity> Identify(const native::OpenFile& file);

}  // namespace qi::paths
