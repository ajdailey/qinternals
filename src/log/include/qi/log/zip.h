#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/system_info.h"

namespace qi::log {

// CRC-32 as zip uses it (polynomial 0xEDB88320, initial and final value 0xFFFFFFFF).
[[nodiscard]] std::uint32_t Crc32(std::span<const std::byte> bytes) noexcept;

struct ZipEntry {
  std::string name;  // UTF-8, '/' separated; flagged UTF-8 in the archive.
  std::vector<std::byte> data;
};

// A zip archive holding `entries` stored without compression (method 0), each with its CRC-32
// and `time` as its modification time. No zip64: fails with ERROR_FILE_TOO_LARGE when the archive
// would reach 4 GiB or hold 65,535 entries.
[[nodiscard]] Result<std::vector<std::byte>> BuildStoredZip(std::span<const ZipEntry> entries,
                                                            const native::LocalTime& time);

}  // namespace qi::log
