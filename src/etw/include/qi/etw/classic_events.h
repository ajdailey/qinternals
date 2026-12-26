#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "qi/common/expected.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {

// Event classes of the SystemTraceProvider (classic kernel events), as evntrace.h documents them.
// Their events share id 0 and differ by opcode.
inline constexpr native::Guid kFileIoClass{
    .data1 = 0x90CBDC39,
    .data2 = 0x4A3E,
    .data3 = 0x11D1,
    .data4 = {0x84, 0xF4, 0x00, 0x00, 0xF8, 0x04, 0x64, 0xE3}};
inline constexpr native::Guid kRegistryClass{
    .data1 = 0xAE53722E,
    .data2 = 0xC863,
    .data3 = 0x11D2,
    .data4 = {0x86, 0x59, 0x00, 0xC0, 0x4F, 0xA3, 0x21, 0xA1}};
inline constexpr native::Guid kProcessClass{
    .data1 = 0x3D6FA8D0,
    .data2 = 0xFE05,
    .data3 = 0x11D0,
    .data4 = {0x9D, 0xDA, 0x00, 0xC0, 0x4F, 0xD7, 0xBA, 0x7C}};
inline constexpr native::Guid kImageClass{
    .data1 = 0x2CB15D1D,
    .data2 = 0x5FC1,
    .data3 = 0x11D2,
    .data4 = {0xAB, 0xE1, 0x00, 0xA0, 0xC9, 0x11, 0xF5, 0x18}};

// The events a session logs for what it lost, when it could (RT_LostEvent).
inline constexpr native::Guid kLostEventClass{
    .data1 = 0x6A399AE0,
    .data2 = 0x4BC6,
    .data3 = 0x4DE9,
    .data4 = {0x87, 0x0B, 0x36, 0x57, 0xF8, 0x94, 0x7E, 0x7E}};

// Classic flags (EnableFlags) the capture and rundown sessions use.
namespace classic_flag {
inline constexpr std::uint32_t kProcess = 0x00000001;    // EVENT_TRACE_FLAG_PROCESS
inline constexpr std::uint32_t kImageLoad = 0x00000004;  // EVENT_TRACE_FLAG_IMAGE_LOAD
inline constexpr std::uint32_t kDiskIo = 0x00000100;     // EVENT_TRACE_FLAG_DISK_IO
// EVENT_TRACE_FLAG_DISK_FILE_IO; documented as needing EVENT_TRACE_FLAG_DISK_IO too.
inline constexpr std::uint32_t kDiskFileIo = 0x00000200;
inline constexpr std::uint32_t kVaMap = 0x00008000;       // EVENT_TRACE_FLAG_VAMAP
inline constexpr std::uint32_t kRegistry = 0x00020000;    // EVENT_TRACE_FLAG_REGISTRY
inline constexpr std::uint32_t kFileIo = 0x02000000;      // EVENT_TRACE_FLAG_FILE_IO
inline constexpr std::uint32_t kFileIoInit = 0x04000000;  // EVENT_TRACE_FLAG_FILE_IO_INIT
}  // namespace classic_flag

// FileIo opcodes.
namespace file_io {
inline constexpr std::uint8_t kName = 0;
inline constexpr std::uint8_t kFileCreate = 32;
inline constexpr std::uint8_t kFileDelete = 35;
inline constexpr std::uint8_t kFileRundown = 36;
inline constexpr std::uint8_t kMapFile = 37;
inline constexpr std::uint8_t kUnmapFile = 38;
inline constexpr std::uint8_t kMapFileRundownStart = 39;
inline constexpr std::uint8_t kMapFileRundownEnd = 40;
inline constexpr std::uint8_t kCreate = 64;
inline constexpr std::uint8_t kFirstOperation = 65;        // Cleanup.
inline constexpr std::uint8_t kLastOperation = 77;         // Directory change notification.
inline constexpr std::uint8_t kFilterPreOperation = 0x60;  // A filter's callback begins.
}  // namespace file_io

// RT_LostEvent opcodes: a lost event, a lost buffer, a lost log file.
namespace lost_event {
inline constexpr std::uint8_t kEvent = 32;
inline constexpr std::uint8_t kFile = 34;
}  // namespace lost_event

// Registry opcodes: the operations on a key, and a key control block's create, delete and rundown.
namespace registry_op {
inline constexpr std::uint8_t kCreate = 10;
inline constexpr std::uint8_t kOpen = 11;
inline constexpr std::uint8_t kDelete = 12;
inline constexpr std::uint8_t kQuery = 13;
inline constexpr std::uint8_t kSetValue = 14;
inline constexpr std::uint8_t kDeleteValue = 15;
inline constexpr std::uint8_t kQueryValue = 16;
inline constexpr std::uint8_t kEnumerateKey = 17;
inline constexpr std::uint8_t kEnumerateValue = 18;
inline constexpr std::uint8_t kQueryMultipleValue = 19;
inline constexpr std::uint8_t kSetInformation = 20;
inline constexpr std::uint8_t kFlush = 21;
inline constexpr std::uint8_t kKcbCreate = 22;
inline constexpr std::uint8_t kKcbDelete = 23;
inline constexpr std::uint8_t kKcbRundownBegin = 24;
inline constexpr std::uint8_t kKcbRundownEnd = 25;
inline constexpr std::uint8_t kClose = 27;
inline constexpr std::uint8_t kSetSecurity = 28;
inline constexpr std::uint8_t kQuerySecurity = 29;

// Whether `opcode` is an operation on a key, whose event has the key's control block.
[[nodiscard]] constexpr bool IsKeyOperation(std::uint8_t opcode) noexcept {
  return (opcode >= kCreate && opcode <= kFlush) || (opcode >= kClose && opcode <= kQuerySecurity);
}
}  // namespace registry_op

// Process opcodes.
namespace process_op {
inline constexpr std::uint8_t kStart = 1;
inline constexpr std::uint8_t kEnd = 2;
inline constexpr std::uint8_t kRundownStart = 3;
}  // namespace process_op

// Image opcodes: the start rundown, one event per image a process has loaded, and each unload and
// load.
namespace image_op {
inline constexpr std::uint8_t kUnload = 2;
inline constexpr std::uint8_t kRundownStart = 3;
inline constexpr std::uint8_t kLoad = 10;
}  // namespace image_op

// A FileIo map event (MapFile, UnmapFile and their rundown). TDH has no schema for these events
// (Observed, 26300): ViewBase, FileKey, MiscInfo and ViewSize take the event's pointer size, then
// ByteOffset (8 bytes, absent in the shorter form), then ProcessId (4 bytes).
struct MapFileFields {
  std::uint64_t view_base = 0;
  std::uint64_t file_key = 0;
  std::uint64_t misc = 0;
  std::uint64_t view_size = 0;
  std::uint64_t byte_offset = 0;  // 0 in the shorter form.
  std::uint32_t pid = 0;

  friend bool operator==(const MapFileFields&, const MapFileFields&) = default;
};

// The fields of a map event; ERROR_INVALID_DATA for a payload of any size but the two forms'.
[[nodiscard]] Result<MapFileFields> ReadMapFile(std::span<const std::byte> payload,
                                                std::size_t pointer_size);

// A FileIo name event (Name, FileCreate, FileDelete, FileRundown; the FileIo_Name class): the file
// object, or the file key in a rundown, then a UTF-16 name that ends at its terminator, or at the
// payload's end without one.
struct FileNameFields {
  std::uint64_t file_object = 0;
  std::span<const std::byte> name{};  // UTF-16LE, without the terminator.
};

// The fields of a name event; ERROR_INVALID_DATA when the payload is shorter than the pointer or
// holds no name.
[[nodiscard]] Result<FileNameFields> ReadFileName(std::span<const std::byte> payload,
                                                  std::size_t pointer_size);

// An Image event (the Image_Load class): ImageBase and ImageSize take the event's pointer size,
// then ProcessId, ImageCheckSum, TimeDateStamp and four bytes of signature level, type and padding
// (4 bytes each), DefaultBase (pointer size), four reserved 4-byte fields, then the UTF-16 NT path,
// which ends as FileNameFields' name does.
struct ImageFields {
  std::uint64_t base = 0;
  std::uint64_t size = 0;
  std::uint32_t pid = 0;
  std::span<const std::byte> name{};  // UTF-16LE, without the terminator.
};

// The fields of an Image event; ERROR_INVALID_DATA when the payload ends before the name.
[[nodiscard]] Result<ImageFields> ReadImage(std::span<const std::byte> payload,
                                            std::size_t pointer_size);

}  // namespace qi::etw
