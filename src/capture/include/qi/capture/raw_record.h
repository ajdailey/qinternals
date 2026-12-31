#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

namespace qi::capture {

// The provider or event class a record came from.
enum class Source : std::uint8_t {
  kFile,            // Microsoft-Windows-Kernel-File.
  kRegistry,        // Microsoft-Windows-Kernel-Registry.
  kProcess,         // Microsoft-Windows-Kernel-Process.
  kNetwork,         // Microsoft-Windows-Kernel-Network.
  kEventTracing,    // Microsoft-Windows-Kernel-EventTracing.
  kKernelFile,      // FileIo (system logger).
  kKernelRegistry,  // Registry (system logger).
  kKernelProcess,   // Process (system logger).
  kKernelImage,     // Image (system logger).
};

// What a record reports. The fields each one fills are in src/capture/docs/records.md.
enum class Operation : std::uint8_t {
  kNone,
  // Kernel-File.
  kFileName,  // A file key named (name create, rundown).
  kFileNameDelete,
  kFileCreate,
  kFileCleanup,
  kFileClose,
  kFileRead,
  kFileWrite,
  kFileSetInformation,
  kFileSetDelete,
  kFileRename,
  kFileDirEnum,
  kFileFlush,
  kFileQueryInformation,
  kFileFsctl,
  kFileOperationEnd,  // The status of the IRP an earlier record started.
  kFileDirNotify,
  kFileDeletePath,
  kFileRenamePath,
  kFileSetLinkPath,
  kFileSetSecurity,
  kFileQuerySecurity,
  kFileQueryEa,
  kFileSetEa,
  // Kernel-Registry.
  kRegCreateKey,
  kRegOpenKey,
  kRegDeleteKey,
  kRegQueryKey,
  kRegSetValue,
  kRegDeleteValue,
  kRegQueryValue,
  kRegEnumKey,
  kRegEnumValue,
  kRegQueryMultipleValue,
  kRegSetInfoKey,
  kRegFlushKey,
  kRegCloseKey,
  kRegQuerySecurity,
  kRegSetSecurity,
  kRegKeyName,  // A key object named (create, rundown).
  // Kernel-Process.
  kProcessStart,
  kProcessStop,
  kThreadStart,
  kThreadStop,
  kImageLoad,
  kImageUnload,
  // Kernel-Network.
  kTcpSend,
  kTcpReceive,
  kTcpConnect,
  kTcpDisconnect,
  kTcpRetransmit,
  kTcpAccept,
  kTcpReconnect,
  kTcpCopy,
  kUdpSend,
  kUdpReceive,
  // Kernel-EventTracing.
  kUserStack,  // The user part of an earlier record's stack: the one with its match id.
  // System logger.
  kKernelFileName,  // A file object or key named (Name, FileCreate, FileRundown).
  kKernelFileNameDelete,
  kKernelFileCreate,     // Create initiation: the file object and its open path.
  kKernelFileOperation,  // Another initiation: ties a file object to its file key.
  kMapFile,
  kUnmapFile,
  kMapFileRundown,
  kKcbName,  // A key control block named (create, rundown).
  kKcbNameDelete,
  kKcbOperation,  // A registry operation of `info` (etw::registry_op) on the key of a block.
  kKernelProcessStart,
  kKernelProcessRundown,
  kKernelProcessEnd,
  kKernelImageRundown,  // An image loaded when the session started.
  kKernelImageLoad,
  kKernelImageUnload,
  // A file system filter called before a volume query or device I/O control: the costly option.
  kFilterOperation,
};

// Whether a record can be a row, and so its stack a row's. A completion, a path, a name and a
// second session's image load only complete others.
[[nodiscard]] constexpr bool MakesRow(Operation operation) noexcept {
  switch (operation) {
    case Operation::kFileName:
    case Operation::kFileNameDelete:
    case Operation::kFileOperationEnd:
    case Operation::kFileDeletePath:
    case Operation::kFileRenamePath:
    case Operation::kFileSetLinkPath:
    case Operation::kRegKeyName:
    case Operation::kUserStack:
    case Operation::kKcbOperation:
    case Operation::kKernelImageLoad:
    case Operation::kKernelImageUnload:
      return false;
    default:
      return true;
  }
}

// The variable-length parts of a record, kept in its channel's byte ring.
enum class Part : std::uint8_t {
  kName,    // UTF-16LE: a path, key name or image name; ANSI where the flags say so.
  kDetail,  // UTF-16LE: a second name (value name, rename target, command line); network addresses.
  kStack,   // Return addresses, 8 bytes each, innermost first; the match id first with kStackMatch.
};
inline constexpr std::size_t kPartCount = 3;

namespace record_flag {
inline constexpr std::uint8_t kHasStatus = 0x01;  // `status` was in the event.
inline constexpr std::uint8_t kIpv6 = 0x02;       // Network addresses are 16 bytes, not 4.
inline constexpr std::uint8_t kAnsiName = 0x04;   // The name part is ANSI (classic image names).
// The stack part starts with the event's 8-byte match id: the stack is one part of two.
inline constexpr std::uint8_t kStackMatch = 0x08;
}  // namespace record_flag

// One decoded event: fixed size and trivially copyable, so a bounded queue holds it without
// allocation. Field meanings per operation are in src/capture/docs/records.md.
struct RawRecord {
  std::int64_t time = 0;  // Query performance counter units.
  std::uint64_t irp = 0;
  std::uint64_t object = 0;  // File object, key object, KCB, view base.
  std::uint64_t key = 0;     // File key, base key object, image base.
  std::uint64_t value = 0;   // Byte offset, extra information, view or image size.
  std::uint64_t value2 = 0;
  std::uint64_t sequence = 0;  // Position in its channel's stream, from 0; set by the channel.
  std::uint32_t pid = 0;
  std::uint32_t tid = 0;
  std::uint32_t status = 0;  // NTSTATUS, with record_flag::kHasStatus.
  std::uint32_t size = 0;    // I/O, data or packet size.
  std::uint32_t info = 0;    // Information class, options, disposition, type, ports.
  std::uint32_t info2 = 0;   // Attributes, share access, parent PID, exit code, index.
  // Records the channel dropped (queue full) right before this one: the gap's marker. A run past
  // UINT32_MAX reads UINT32_MAX here; LossCounts::dropped stays exact. A 64-bit field would take
  // the record past 128 bytes.
  std::uint32_t dropped_before = 0;
  Source source = Source::kFile;
  Operation operation = Operation::kNone;
  std::uint8_t flags = 0;
  std::array<std::uint64_t, kPartCount> part_offset{};  // Byte ring positions, by Part.
  std::array<std::uint32_t, kPartCount> part_size{};
};

inline constexpr std::size_t kRawRecordBytes = 128;
static_assert(std::is_trivially_copyable_v<RawRecord>);
static_assert(sizeof(RawRecord) <= kRawRecordBytes);

[[nodiscard]] constexpr std::size_t PartIndex(Part part) noexcept {
  return static_cast<std::size_t>(part);
}

// A record before the channel stores it: the parts are views into the event, valid during its
// callback.
struct Draft {
  RawRecord record{};
  std::array<std::span<const std::byte>, kPartCount> parts{};
};

}  // namespace qi::capture
