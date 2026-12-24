#include "qi/capture/event_text.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include "qi/capture/event.h"
#include "qi/capture/event_store.h"

namespace qi::capture {
namespace {

constexpr std::array<std::wstring_view, kEventKinds> kNames{
    L"",
    L"CreateFile",
    L"Cleanup",
    L"CloseFile",
    L"ReadFile",
    L"WriteFile",
    L"SetInformationFile",
    L"DeleteFile",
    L"RenameFile",
    L"CreateLink",
    L"QueryDirectory",
    L"NotifyChangeDirectory",
    L"FlushBuffersFile",
    L"QueryInformationFile",
    L"FileSystemControl",
    L"SetSecurityFile",
    L"QuerySecurityFile",
    L"QueryEaFile",
    L"SetEaFile",
    L"MapFile",
    L"UnmapFile",
    L"QueryVolumeInformation",
    L"SetVolumeInformation",
    L"DeviceIoControl",
    L"InternalDeviceIoControl",
    L"RegCreateKey",
    L"RegOpenKey",
    L"RegDeleteKey",
    L"RegQueryKey",
    L"RegSetValue",
    L"RegDeleteValue",
    L"RegQueryValue",
    L"RegEnumKey",
    L"RegEnumValue",
    L"RegQueryMultipleValueKey",
    L"RegSetInfoKey",
    L"RegFlushKey",
    L"RegCloseKey",
    L"RegQueryKeySecurity",
    L"RegSetKeySecurity",
    L"Process Create",
    L"Process Start",
    L"Process Exit",
    L"Thread Create",
    L"Thread Exit",
    L"Load Image",
    L"Unload Image",
    L"TCP Send",
    L"TCP Receive",
    L"TCP Connect",
    L"TCP Disconnect",
    L"TCP Retransmit",
    L"TCP Accept",
    L"TCP Reconnect",
    L"TCP Copy",
    L"UDP Send",
    L"UDP Receive",
};

struct StatusName {
  std::uint32_t status;
  std::wstring_view name;
};

// The statuses file and registry operations return most (ntstatus.h).
constexpr std::array kStatusNames{
    StatusName{.status = 0x00000000, .name = L"SUCCESS"},
    StatusName{.status = 0x00000103, .name = L"PENDING"},
    StatusName{.status = 0x00000104, .name = L"REPARSE"},
    StatusName{.status = 0x00000105, .name = L"MORE ENTRIES"},
    StatusName{.status = 0x0000010C, .name = L"NOTIFY ENUM DIR"},
    StatusName{.status = 0x00000216, .name = L"OPLOCK HANDLE CLOSED"},
    StatusName{.status = 0x00000368, .name = L"REPARSE GLOBAL"},
    StatusName{.status = 0x80000005, .name = L"BUFFER OVERFLOW"},
    StatusName{.status = 0x80000006, .name = L"NO MORE FILES"},
    StatusName{.status = 0x8000001A, .name = L"NO MORE ENTRIES"},
    StatusName{.status = 0xC0000002, .name = L"NOT IMPLEMENTED"},
    StatusName{.status = 0xC0000003, .name = L"INVALID INFO CLASS"},
    StatusName{.status = 0xC0000004, .name = L"INFO LENGTH MISMATCH"},
    StatusName{.status = 0xC0000008, .name = L"INVALID HANDLE"},
    StatusName{.status = 0xC000000D, .name = L"INVALID PARAMETER"},
    StatusName{.status = 0xC000000F, .name = L"NO SUCH FILE"},
    StatusName{.status = 0xC0000010, .name = L"INVALID DEVICE REQUEST"},
    StatusName{.status = 0xC0000011, .name = L"END OF FILE"},
    StatusName{.status = 0xC0000022, .name = L"ACCESS DENIED"},
    StatusName{.status = 0xC0000023, .name = L"BUFFER TOO SMALL"},
    StatusName{.status = 0xC0000024, .name = L"OBJECT TYPE MISMATCH"},
    StatusName{.status = 0xC0000033, .name = L"NAME INVALID"},
    StatusName{.status = 0xC0000034, .name = L"NAME NOT FOUND"},
    StatusName{.status = 0xC0000035, .name = L"NAME COLLISION"},
    StatusName{.status = 0xC000003A, .name = L"PATH NOT FOUND"},
    StatusName{.status = 0xC000003B, .name = L"PATH SYNTAX BAD"},
    StatusName{.status = 0xC0000043, .name = L"SHARING VIOLATION"},
    StatusName{.status = 0xC0000052, .name = L"NO EAS ON FILE"},
    StatusName{.status = 0xC0000054, .name = L"FILE LOCK CONFLICT"},
    StatusName{.status = 0xC0000056, .name = L"DELETE PENDING"},
    StatusName{.status = 0xC0000061, .name = L"PRIVILEGE NOT HELD"},
    StatusName{.status = 0xC000007F, .name = L"DISK FULL"},
    StatusName{.status = 0xC000009A, .name = L"INSUFFICIENT RESOURCES"},
    StatusName{.status = 0xC00000BA, .name = L"IS DIRECTORY"},
    StatusName{.status = 0xC00000BB, .name = L"NOT SUPPORTED"},
    StatusName{.status = 0xC00000E2, .name = L"OPLOCK NOT GRANTED"},
    StatusName{.status = 0xC0000101, .name = L"DIRECTORY NOT EMPTY"},
    StatusName{.status = 0xC0000103, .name = L"NOT A DIRECTORY"},
    StatusName{.status = 0xC0000120, .name = L"CANCELLED"},
    StatusName{.status = 0xC0000121, .name = L"CANNOT DELETE"},
    StatusName{.status = 0xC0000123, .name = L"FILE DELETED"},
    StatusName{.status = 0xC0000128, .name = L"FILE CLOSED"},
    StatusName{.status = 0xC000014B, .name = L"PIPE BROKEN"},
    StatusName{.status = 0xC000017C, .name = L"KEY DELETED"},
    StatusName{.status = 0xC0000225, .name = L"NOT FOUND"},
    StatusName{.status = 0xC0000275, .name = L"NOT REPARSE POINT"},
    StatusName{.status = 0xC00002F0, .name = L"OBJECTID NOT FOUND"},
};

constexpr unsigned kDispositionShift = 24;
constexpr std::uint32_t kOptionsMask = 0x00FFFFFF;

// Not through std::format, which is slow for a CSV export of a million rows.
[[nodiscard]] std::wstring Hex(std::uint64_t value) {
  constexpr std::wstring_view kDigits = L"0123456789ABCDEF";
  constexpr unsigned kDigitBits = 4;
  constexpr unsigned kLastDigit = 0xF;
  std::wstring text = L"0x";
  unsigned shift = 0;
  while ((value >> shift) > kLastDigit) {
    shift += kDigitBits;
  }
  for (;; shift -= kDigitBits) {
    text.push_back(kDigits.at((value >> shift) & kLastDigit));
    if (shift == 0) {
      return text;
    }
  }
}

// The name at `index`, or the number.
template <std::size_t N>
[[nodiscard]] std::wstring NameAt(const std::array<std::wstring_view, N>& names,
                                  std::uint64_t index) {
  return index < N ? std::wstring(names.at(static_cast<std::size_t>(index))) : Hex(index);
}

[[nodiscard]] std::wstring Disposition(std::uint32_t create_options) {
  constexpr std::array<std::wstring_view, 6> kDispositions{
      L"Supersede", L"Open", L"Create", L"OpenIf", L"Overwrite", L"OverwriteIf"};
  return NameAt(kDispositions, create_options >> kDispositionShift);
}

[[nodiscard]] std::wstring OpenResult(std::uint64_t information) {
  constexpr std::array<std::wstring_view, 6> kResults{L"Superseded",  L"Opened", L"Created",
                                                      L"Overwritten", L"Exists", L"Does not exist"};
  return NameAt(kResults, information);
}

[[nodiscard]] std::wstring ShareAccess(std::uint64_t access) {
  constexpr std::array<std::wstring_view, 3> kShares{L"Read", L"Write", L"Delete"};
  std::wstring text;
  for (std::size_t bit = 0; bit < kShares.size(); ++bit) {
    if (((access >> bit) & 1U) != 0) {
      text += text.empty() ? L"" : L", ";
      text += kShares.at(bit);
    }
  }
  return text.empty() ? L"None" : text;
}

[[nodiscard]] std::wstring ValueType(std::uint32_t type) {
  constexpr std::array<std::wstring_view, 12> kTypes{L"REG_NONE",
                                                     L"REG_SZ",
                                                     L"REG_EXPAND_SZ",
                                                     L"REG_BINARY",
                                                     L"REG_DWORD",
                                                     L"REG_DWORD_BIG_ENDIAN",
                                                     L"REG_LINK",
                                                     L"REG_MULTI_SZ",
                                                     L"REG_RESOURCE_LIST",
                                                     L"REG_FULL_RESOURCE_DESCRIPTOR",
                                                     L"REG_RESOURCE_REQUIREMENTS_LIST",
                                                     L"REG_QWORD"};
  return NameAt(kTypes, type);
}

// Builds a row's fields.
class Fields {
 public:
  Fields& Add(std::wstring_view name, std::wstring value) {
    fields_.push_back({.name = name, .value = std::move(value)});
    return *this;
  }
  Fields& Path(std::wstring_view name, std::wstring value) {
    fields_.push_back({.name = name, .value = std::move(value), .nt_path = true});
    return *this;
  }
  Fields& Number(std::wstring_view name, std::uint64_t value) {
    return Add(name, std::to_wstring(value));
  }
  Fields& Missing(std::wstring_view name) { return Add(name, std::wstring(kNotCaptured)); }
  [[nodiscard]] std::vector<DetailField> Take() && { return std::move(fields_); }

 private:
  std::vector<DetailField> fields_;
};

void AddFile(Fields& fields, const EventRow& row) {
  const StoredEvent& event = row.event();
  const bool completed = (event.flags & event_flag::kHasStatus) != 0;
  switch (event.kind) {
    case EventKind::kFileCreate:
      fields.Missing(L"Access")
          .Add(L"Disposition", Disposition(event.info))
          .Add(L"Options", Hex(event.info & kOptionsMask))
          .Add(L"Attributes", Hex(event.info2))
          .Add(L"Share", ShareAccess(event.value2))
          .Add(L"Open result", completed ? OpenResult(event.value) : std::wstring(kNotCaptured));
      return;
    case EventKind::kFileRead:
    case EventKind::kFileWrite:
      fields.Number(L"Offset", event.value).Number(L"Length", event.size);
      if (completed) {
        fields.Number(L"Transferred", event.value2);
      }
      return;
    case EventKind::kFileRename:
    case EventKind::kFileSetLink:
      fields.Path(L"New path",
                  event.detail != 0 ? std::wstring(row.Detail()) : std::wstring(kNotCaptured));
      return;
    case EventKind::kFileDirectory:
    case EventKind::kFileDirectoryNotify:
      fields.Number(L"Class", event.info);
      if (event.detail != 0) {
        fields.Add(L"Filter", std::wstring(row.Detail()));
      }
      return;
    case EventKind::kFileSetInformation:
      fields.Number(L"Class", event.info).Missing(L"Data");
      return;
    case EventKind::kFileQueryInformation:
      fields.Number(L"Class", event.info).Missing(L"Query result");
      return;
    case EventKind::kFileControl:
      fields.Add(L"Control code", Hex(event.info));
      return;
    case EventKind::kFileMap:
    case EventKind::kFileUnmap:
      fields.Number(L"Offset", event.value2).Number(L"Size", event.value);
      return;
    case EventKind::kVolumeQuery:
      fields.Missing(L"Class").Missing(L"Query result");
      return;
    case EventKind::kVolumeSet:
      fields.Missing(L"Class").Missing(L"Data");
      return;
    case EventKind::kDeviceControl:
    case EventKind::kInternalDeviceControl:
      fields.Missing(L"Control code");
      return;
    default:
      return;
  }
}

void AddRegistry(Fields& fields, const StoredEvent& event) {
  switch (event.kind) {
    case EventKind::kRegCreateKey:
      fields.Missing(L"Access").Add(L"Disposition", event.info == 1   ? L"Created"
                                                    : event.info == 2 ? L"Opened"
                                                                      : std::wstring(kNotCaptured));
      return;
    case EventKind::kRegOpenKey:
      fields.Missing(L"Access");
      return;
    case EventKind::kRegSetValue:
      fields.Add(L"Type", ValueType(event.info)).Number(L"Length", event.size).Missing(L"Data");
      return;
    case EventKind::kRegQueryKey:
    case EventKind::kRegQueryValue:
    case EventKind::kRegQueryMultipleValue:
      fields.Number(L"Class", event.info).Missing(L"Query result");
      return;
    case EventKind::kRegEnumKey:
    case EventKind::kRegEnumValue:
      fields.Number(L"Index", event.info2).Number(L"Class", event.info).Missing(L"Query result");
      return;
    case EventKind::kRegSetInfoKey:
      fields.Number(L"Class", event.info).Missing(L"Data");
      return;
    default:
      return;
  }
}

[[nodiscard]] std::wstring CommandLine(std::wstring_view text, bool cut) {
  return text.empty() ? std::wstring(kNotCaptured)
                      : std::format(L"{}{}", text, cut ? kCutShort : std::wstring_view());
}

void AddProcess(Fields& fields, const EventRow& row) {
  const StoredEvent& event = row.event();
  const auto command_line = [&row] {
    return CommandLine(row.Detail(), (row.event().flags & event_flag::kCutDetail) != 0);
  };
  switch (event.kind) {
    case EventKind::kProcessCreate:
      fields.Number(L"PID", event.value).Add(L"Command line", command_line());
      return;
    case EventKind::kProcessStart:
      fields.Number(L"Parent PID", event.info2).Add(L"Command line", command_line());
      return;
    case EventKind::kProcessExit:
      fields.Add(L"Exit status", Hex(event.info2)).Missing(L"Counters");
      return;
    case EventKind::kThreadCreate:
    case EventKind::kThreadExit:
      fields.Number(L"Thread ID", event.value);
      return;
    case EventKind::kImageLoad:
    case EventKind::kImageUnload:
      fields.Add(L"Image base", Hex(event.value2)).Add(L"Image size", Hex(event.value));
      return;
    default:
      return;
  }
}

}  // namespace

std::wstring_view OperationName(EventKind kind) noexcept {
  const auto index = static_cast<std::size_t>(kind);
  return index < kNames.size() ? kNames.at(index) : std::wstring_view();
}

std::wstring ResultText(const StoredEvent& event) {
  if (event.kind == EventKind::kDropped) {
    return {};
  }
  if ((event.flags & event_flag::kHasStatus) == 0) {
    return (event.flags & event_flag::kUnpaired) != 0 ? L"(no completion)"
                                                      : std::wstring(kNotCaptured);
  }
  const auto known = std::ranges::find(kStatusNames, event.status, &StatusName::status);
  return known != kStatusNames.end() ? std::wstring(known->name)
                                     : std::format(L"0x{:08X}", event.status);
}

std::wstring MarkerText(const StoredEvent& marker) {
  return std::format(L"{} {} dropped (buffer full)", marker.value,
                     marker.value == 1 ? L"event" : L"events");
}

std::wstring ProcessCommandLine(const EventRow& row) {
  return CommandLine(row.Text(row.Process().command_line),
                     (row.event().flags & event_flag::kCutCommandLine) != 0);
}

std::wstring PathText(const EventRow& row) {
  const StoredEvent& event = row.event();
  const std::wstring_view path = row.Path();
  if ((event.flags & event_flag::kPartialPath) != 0) {
    return std::format(L"{}\\{}", kNotCaptured, path);
  }
  const bool named = event.kind >= EventKind::kFileCreate && event.kind < EventKind::kProcessCreate;
  return std::wstring(path.empty() && named ? kNotCaptured : path);
}

std::vector<DetailField> DetailFields(const EventRow& row) {
  Fields fields;
  const EventKind kind = row.event().kind;
  if (kind == EventKind::kDropped) {
    return {};
  }
  if (kind < EventKind::kRegCreateKey) {
    AddFile(fields, row);
  } else if (kind < EventKind::kProcessCreate) {
    AddRegistry(fields, row.event());
  } else if (kind < EventKind::kTcpSend) {
    AddProcess(fields, row);
  } else {
    fields.Number(L"Length", row.event().size);
  }
  return std::move(fields).Take();
}

}  // namespace qi::capture
