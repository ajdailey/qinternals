#include "qi/etw/classic_layouts.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qi/etw/classic_events.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

namespace in = native::etw_in_type;

constexpr std::uint16_t kOutPid = 18;  // TDH_OUTTYPE_PID
constexpr std::uint16_t kFourBytes = 4;
constexpr std::uint16_t kEightBytes = 8;

struct Field {
  std::wstring_view name;
  std::uint16_t in_type = 0;
  // TDH's: 8 for a pointer, which PayloadReader reads in the event's own pointer size.
  std::uint16_t length = 0;
  std::uint16_t out_type = 0;
};

[[nodiscard]] constexpr Field Pointer(std::wstring_view name) {
  return {.name = name, .in_type = in::kPointer, .length = kEightBytes};
}
[[nodiscard]] constexpr Field U32(std::wstring_view name, std::uint16_t out_type = 0) {
  return {.name = name, .in_type = in::kUInt32, .length = kFourBytes, .out_type = out_type};
}
[[nodiscard]] constexpr Field Utf16(std::wstring_view name) {
  return {.name = name, .in_type = in::kUnicodeString};
}

constexpr std::array kFileName{Pointer(L"FileObject"), Utf16(L"FileName")};
constexpr std::array kFileCreate{
    Pointer(L"IrpPtr"),     Pointer(L"FileObject"), U32(L"TTID"),       U32(L"CreateOptions"),
    U32(L"FileAttributes"), U32(L"ShareAccess"),    Utf16(L"OpenPath"),
};
constexpr std::array kFileSimple{Pointer(L"IrpPtr"), Pointer(L"FileObject"), Pointer(L"FileKey"),
                                 U32(L"TTID")};
constexpr std::array kFileReadWrite{
    Field{.name = L"Offset", .in_type = in::kUInt64, .length = kEightBytes},
    Pointer(L"IrpPtr"),
    Pointer(L"FileObject"),
    Pointer(L"FileKey"),
    U32(L"TTID"),
    U32(L"IoSize"),
    U32(L"IoFlags"),
};
constexpr std::array kFileInfo{Pointer(L"IrpPtr"),    Pointer(L"FileObject"), Pointer(L"FileKey"),
                               Pointer(L"ExtraInfo"), U32(L"TTID"),           U32(L"InfoClass")};
constexpr std::array kFileDirectory{
    Pointer(L"IrpPtr"), Pointer(L"FileObject"), Pointer(L"FileKey"), U32(L"TTID"),
    U32(L"Length"),     U32(L"InfoClass"),      U32(L"FileIndex"),   Utf16(L"FileName"),
};
constexpr std::array kFilterCallback{
    Pointer(L"RoutineAddr"), Pointer(L"FileObject"),      Pointer(L"FileContext"),
    Pointer(L"IrpPtr"),      Pointer(L"CallbackDataPtr"), U32(L"MajorFunction"),
};
constexpr std::array kRegistryKey{
    Field{.name = L"InitialTime", .in_type = in::kInt64, .length = kEightBytes},
    U32(L"Status"),
    U32(L"Index"),
    Pointer(L"KeyHandle"),
    Utf16(L"KeyName"),
};
constexpr std::array kProcess{
    Pointer(L"UniqueProcessKey"),
    U32(L"ProcessId", kOutPid),
    U32(L"ParentId", kOutPid),
    U32(L"SessionId"),
    Field{.name = L"ExitStatus", .in_type = in::kInt32, .length = kFourBytes},
    Pointer(L"DirectoryTableBase"),
    U32(L"Flags"),
    Field{.name = L"UserSID", .in_type = in::kWbemSid},
    Field{.name = L"ImageFileName", .in_type = in::kAnsiString},
    Utf16(L"CommandLine"),
    Utf16(L"PackageFullName"),
    Utf16(L"ApplicationId"),
};

constexpr std::array<std::uint8_t, 4> kNameOpcodes{file_io::kName, file_io::kFileCreate,
                                                   file_io::kFileDelete, file_io::kFileRundown};
constexpr std::array<std::uint8_t, 1> kCreateOpcodes{file_io::kCreate};
constexpr std::array<std::uint8_t, 3> kSimpleOpcodes{65, 66, 73};        // Cleanup, close, flush.
constexpr std::array<std::uint8_t, 2> kReadWriteOpcodes{67, 68};         // Read, write.
constexpr std::array<std::uint8_t, 5> kInfoOpcodes{69, 70, 71, 74, 75};  // Set, delete, rename,
                                                                         // query, FSCTL.
constexpr std::array<std::uint8_t, 2> kDirectoryOpcodes{72, 77};  // Enumeration, notification.
constexpr std::array<std::uint8_t, 1> kFilterOpcodes{file_io::kFilterPreOperation};
constexpr std::array<std::uint8_t, 19> kKeyOpcodes{
    registry_op::kCreate,          registry_op::kOpen,
    registry_op::kDelete,          registry_op::kQuery,
    registry_op::kSetValue,        registry_op::kDeleteValue,
    registry_op::kQueryValue,      registry_op::kEnumerateKey,
    registry_op::kEnumerateValue,  registry_op::kQueryMultipleValue,
    registry_op::kSetInformation,  registry_op::kFlush,
    registry_op::kKcbCreate,       registry_op::kKcbDelete,
    registry_op::kKcbRundownBegin, registry_op::kKcbRundownEnd,
    registry_op::kClose,           registry_op::kSetSecurity,
    registry_op::kQuerySecurity};
constexpr std::array<std::uint8_t, 3> kProcessOpcodes{process_op::kStart, process_op::kEnd,
                                                      process_op::kRundownStart};

// The events that share one layout.
struct EventClass {
  native::Guid provider{};
  std::uint8_t version = 0;
  std::span<const std::uint8_t> opcodes;
  std::span<const Field> fields;
};

constexpr std::uint8_t kNameVersion = 2;
constexpr std::uint8_t kFileIoVersion = 3;
constexpr std::uint8_t kRegistryVersion = 2;
constexpr std::uint8_t kProcessVersion = 4;

constexpr std::array<EventClass, 9> kClasses{{
    {.provider = kFileIoClass,
     .version = kNameVersion,
     .opcodes = kNameOpcodes,
     .fields = kFileName},
    {.provider = kFileIoClass,
     .version = kFileIoVersion,
     .opcodes = kCreateOpcodes,
     .fields = kFileCreate},
    {.provider = kFileIoClass,
     .version = kFileIoVersion,
     .opcodes = kSimpleOpcodes,
     .fields = kFileSimple},
    {.provider = kFileIoClass,
     .version = kFileIoVersion,
     .opcodes = kReadWriteOpcodes,
     .fields = kFileReadWrite},
    {.provider = kFileIoClass,
     .version = kFileIoVersion,
     .opcodes = kInfoOpcodes,
     .fields = kFileInfo},
    {.provider = kFileIoClass,
     .version = kFileIoVersion,
     .opcodes = kDirectoryOpcodes,
     .fields = kFileDirectory},
    {.provider = kFileIoClass,
     .version = kFileIoVersion,
     .opcodes = kFilterOpcodes,
     .fields = kFilterCallback},
    {.provider = kRegistryClass,
     .version = kRegistryVersion,
     .opcodes = kKeyOpcodes,
     .fields = kRegistryKey},
    {.provider = kProcessClass,
     .version = kProcessVersion,
     .opcodes = kProcessOpcodes,
     .fields = kProcess},
}};

[[nodiscard]] native::EtwLayout LayoutOf(std::span<const Field> fields) {
  native::EtwLayout layout;
  layout.fields.reserve(fields.size());
  for (const Field& field : fields) {
    layout.fields.push_back({.name = std::wstring(field.name),
                             .in_type = field.in_type,
                             .out_type = field.out_type,
                             .length = field.length});
  }
  return layout;
}

}  // namespace

std::optional<native::EtwLayout> ClassicLayout(const native::EtwEvent& event) {
  if (event.id != 0) {
    return std::nullopt;
  }
  for (const EventClass& known : kClasses) {
    if (known.provider == event.provider && known.version == event.version &&
        std::ranges::contains(known.opcodes, event.opcode)) {
      return LayoutOf(known.fields);
    }
  }
  return std::nullopt;
}

std::vector<ClassicLayoutKey> ClassicLayoutKeys() {
  std::vector<ClassicLayoutKey> keys;
  for (const EventClass& known : kClasses) {
    for (const std::uint8_t opcode : known.opcodes) {
      keys.push_back({.provider = known.provider, .version = known.version, .opcode = opcode});
    }
  }
  return keys;
}

}  // namespace qi::etw
