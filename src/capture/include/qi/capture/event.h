#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

#include "qi/capture/string_pool.h"
#include "qi/common/process_key.h"

namespace qi::capture {

// What a displayed row reports. event_text.h names each one. The values and those of event_flag are
// in capture files (docs/qic-format.md): they keep their meaning, and a new one goes at the end.
enum class EventKind : std::uint8_t {
  kDropped,  // The marker of a gap: `value` records a channel dropped here.
  kFileCreate,
  kFileCleanup,
  kFileClose,
  kFileRead,
  kFileWrite,
  kFileSetInformation,
  kFileDelete,   // SetInformation: the delete disposition.
  kFileRename,   // SetInformation: detail is the new path.
  kFileSetLink,  // SetInformation: detail is the link's path.
  kFileDirectory,
  kFileDirectoryNotify,
  kFileFlush,
  kFileQueryInformation,
  kFileControl,
  kFileSetSecurity,
  kFileQuerySecurity,
  kFileQueryEa,
  kFileSetEa,
  kFileMap,
  kFileUnmap,
  kVolumeQuery,  // The four of the costly option.
  kVolumeSet,
  kDeviceControl,
  kInternalDeviceControl,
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
  kProcessCreate,  // The parent's row; kProcessStart is the new process's.
  kProcessStart,
  kProcessExit,
  kThreadCreate,
  kThreadExit,
  kImageLoad,
  kImageUnload,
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
};
inline constexpr std::size_t kEventKinds = static_cast<std::size_t>(EventKind::kUdpReceive) + 1;

namespace event_flag {
inline constexpr std::uint8_t kHasStatus = 0x01;
// The operation's completion did not arrive within the reorder window, or the source has none.
inline constexpr std::uint8_t kUnpaired = 0x02;
// The record arrived after the window: the row stands after rows of a later time.
inline constexpr std::uint8_t kLate = 0x04;
// The path or process name was learned before a gap, so an event the gap swallowed may have ended
// its use.
inline constexpr std::uint8_t kNameBeforeGap = 0x08;
// A registry path whose key is unknown: only the end of the name, as the operation gave it.
inline constexpr std::uint8_t kPartialPath = 0x10;
// The command line of the row's process can be cut: it has a length at which Windows cuts one, and
// could not be read from the process.
inline constexpr std::uint8_t kCutCommandLine = 0x20;
// So can the one in the row's detail: a process create's, which is the new process's.
inline constexpr std::uint8_t kCutDetail = 0x40;
// The stack has its kernel part only: Windows gave the user part apart, and it did not come within
// the reorder window.
inline constexpr std::uint8_t kHalfStack = 0x80;
}  // namespace event_flag

// The channel a record came through; also the order of records with one time stamp.
enum class Channel : std::uint8_t { kKernel, kManifest };
inline constexpr std::size_t kChannels = 2;

inline constexpr std::int64_t kNoDuration = -1;

// One row as an EventChunk stores it. The ids and rows are those of the chunk's segment. The
// number fields per kind are in src/capture/docs/merge.md.
struct StoredEvent {
  std::int64_t time = 0;                // Query performance counter units,
  std::int64_t duration = kNoDuration;  // as is the time from the operation to its completion.
  std::uint64_t value = 0;
  std::uint64_t value2 = 0;
  std::uint32_t process = 0;  // A ProcessRow.
  std::uint32_t tid = 0;
  StringId path = 0;  // An NT path or key name, an address pair; 0 when no name is known.
  StringId detail = 0;
  std::uint32_t status = 0;  // NTSTATUS, with event_flag::kHasStatus.
  std::uint32_t size = 0;
  std::uint32_t info = 0;
  std::uint32_t info2 = 0;
  std::uint32_t frame_offset = 0;  // The stack's first frame index in the chunk.
  std::uint16_t frames = 0;
  EventKind kind = EventKind::kDropped;
  std::uint8_t flags = 0;
};
static_assert(std::is_trivially_copyable_v<StoredEvent>);
inline constexpr std::size_t kStoredEventBytes = 72;
static_assert(sizeof(StoredEvent) == kStoredEventBytes);

// One process instance, at one state of what is known of it.
struct ProcessRow {
  std::uint64_t create_time = 0;  // FILETIME; 0 when no source gave it.
  std::uint32_t pid = 0;
  std::uint32_t parent_pid = 0;
  StringId image = 0;  // The image's NT path, or its file name.
  StringId command_line = 0;
};

struct ModuleRow {
  std::uint64_t base = 0;
  std::uint64_t size = 0;
  StringId path = 0;
};

inline constexpr std::uint32_t kNoModule = ~std::uint32_t{0};

// One return address and the module that held it when the event happened.
struct FrameRow {
  std::uint64_t address = 0;
  std::uint32_t module = kNoModule;
};

// A process instance for the store. `id` is unique per instance and `revision` changes with the
// other fields, so the store keeps one row per state.
struct ProcessInfo {
  std::uint32_t id = 0;
  std::uint32_t revision = 0;
  ProcessKey key{};  // create_time 0 when no source gave it.
  std::uint32_t parent_pid = 0;
  std::wstring image{};
  std::wstring command_line{};
  bool command_line_cut = false;  // event_flag::kCutCommandLine.
};

// A loaded module, immutable; `id` is unique per load.
struct ModuleInfo {
  std::uint64_t id = 0;
  std::uint64_t base = 0;
  std::uint64_t size = 0;
  std::wstring path{};
};

// The user and the kernel modules of one moment, each by a number that no other list and no other
// state of the same list has; 0 for a list without a module.
struct ModuleVersions {
  std::uint64_t user = 0;
  std::uint64_t kernel = 0;

  friend bool operator==(const ModuleVersions&, const ModuleVersions&) = default;
};

// The modules a stack's addresses lie in.
class ModuleSource {
 public:
  ModuleSource() = default;
  ModuleSource(const ModuleSource&) = delete;
  ModuleSource& operator=(const ModuleSource&) = delete;
  ModuleSource(ModuleSource&&) = delete;
  ModuleSource& operator=(ModuleSource&&) = delete;
  virtual ~ModuleSource() = default;

  [[nodiscard]] virtual ModuleVersions Versions() const = 0;
  // The module that holds `address`, or null. The same for as long as the version of the address's
  // half (IsKernelAddress) is.
  [[nodiscard]] virtual const ModuleInfo* ModuleAt(std::uint64_t address) const = 0;
};

[[nodiscard]] constexpr bool IsKernelAddress(std::uint64_t address) noexcept {
  constexpr unsigned kTopBit = 63;
  return (address >> kTopBit) != 0;
}

// Return addresses, the innermost first.
struct DraftStack {
  std::span<const std::uint64_t> addresses{};
  const ModuleSource* modules = nullptr;  // Null: no frame has a module.
};

// A row before the store interns its strings: `fields` without process, path, detail and frames.
struct EventDraft {
  StoredEvent fields{};
  const ProcessInfo* process = nullptr;  // Null for a marker.
  std::wstring_view path{};
  std::wstring_view detail{};
  DraftStack stack{};
};

}  // namespace qi::capture
