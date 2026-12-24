#pragma once

#include <cstdint>
#include <optional>

#include "qi/common/expected.h"
#include "qi/etw/session.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {

// Microsoft-Windows-Kernel-Disk {C7BDE69A-E1E0-4177-B6EF-283AD1525271}.
inline constexpr native::Guid kKernelDiskProvider{
    .data1 = 0xC7BDE69A,
    .data2 = 0xE1E0,
    .data3 = 0x4177,
    .data4 = {0xB6, 0xEF, 0x28, 0x3A, 0xD1, 0x52, 0x52, 0x71}};

// The Disk column's session: kind "disk", Kernel-Disk at the verbose level, every keyword, with
// the system's buffer and flush settings.
[[nodiscard]] SessionSpec KernelDiskSession();

enum class DiskDirection : std::uint8_t { kRead, kWrite };

// One transfer from or to a physical disk.
struct DiskEvent {
  DiskDirection direction = DiskDirection::kRead;
  std::uint32_t pid = 0;   // The event header's: the process whose thread issued the transfer.
  std::uint32_t size = 0;  // TransferSize: bytes.

  friend bool operator==(const DiskEvent&, const DiskEvent&) = default;
};

// Decodes Kernel-Disk's two transfer events, read (10) and write (11), by event id and version: TDH
// gives neither a name on 26300. The payload is read at the offsets of version 0: DiskNumber (4
// bytes), IrpFlags (4), TransferSize (4). A transfer event of another version, or too short for
// these fields, is an error, never a guess; nullopt for any other provider or event id. Call it
// during the event's callback.
[[nodiscard]] Result<std::optional<DiskEvent>> DecodeKernelDisk(const native::EtwEvent& event);

}  // namespace qi::etw
