#include "qi/native/etw_calls.h"

#include <windows.h>
// evntrace.h, evntcons.h and tdh.h need windows.h first.
#include <evntcons.h>
#include <evntrace.h>
#include <tdh.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "etw_owner_access.h"
#include "etw_trace_logfile.h"

namespace qi::native {
namespace {

// The longest session or log file name ControlTraceW and QueryAllTracesW write back, in characters.
constexpr std::size_t kNameChars = 1024;
// QueryAllTracesW fills at most this many entries per call; ERROR_MORE_DATA doubles it.
constexpr std::size_t kFirstSessionSlots = 64;
constexpr std::size_t kMaxSessionSlots = 1024;
constexpr std::size_t kPointer32 = 4;
constexpr std::size_t kPointer64 = 8;
// EVENT_EXTENDED_ITEM_STACK_TRACE64 and 32 start with a 64-bit match id.
constexpr std::size_t kStackMatchIdBytes = 8;

// EVENT_TRACE_PROPERTIES with room for the session and log file names.
struct Properties {
  EVENT_TRACE_PROPERTIES properties;
  std::array<wchar_t, kNameChars> session_name;
  std::array<wchar_t, kNameChars> log_file_name;
};

// Properties for a query or a stop: both name offsets set, so neither call fails with
// ERROR_MORE_DATA.
[[nodiscard]] Properties ControlProperties() {
  Properties control{};
  control.properties.Wnode.BufferSize = sizeof(control);
  control.properties.LoggerNameOffset = offsetof(Properties, session_name);
  control.properties.LogFileNameOffset = offsetof(Properties, log_file_name);
  return control;
}

[[nodiscard]] GUID ToGuid(const Guid& guid) {
  GUID out{};
  out.Data1 = guid.data1;
  out.Data2 = guid.data2;
  out.Data3 = guid.data3;
  std::ranges::copy(guid.data4, std::begin(out.Data4));
  return out;
}

[[nodiscard]] Guid FromGuid(const GUID& guid) {
  Guid out;
  out.data1 = guid.Data1;
  out.data2 = guid.Data2;
  out.data3 = guid.Data3;
  std::ranges::copy(guid.Data4, out.data4.begin());
  return out;
}

// The event's stack trace item, if it has one: a 64-bit match id, then the return addresses.
void ReadStack(const EVENT_RECORD& record, EtwEvent& event) {
  if (record.ExtendedData == nullptr) {
    return;
  }
  const std::span<const EVENT_HEADER_EXTENDED_DATA_ITEM> items(record.ExtendedData,
                                                               record.ExtendedDataCount);
  for (const EVENT_HEADER_EXTENDED_DATA_ITEM& item : items) {
    std::size_t frame_bytes = 0;
    if (item.ExtType == EVENT_HEADER_EXT_TYPE_STACK_TRACE64) {
      frame_bytes = kPointer64;
    } else if (item.ExtType == EVENT_HEADER_EXT_TYPE_STACK_TRACE32) {
      frame_bytes = kPointer32;
    } else {
      continue;
    }
    if (item.DataPtr == 0 || item.DataSize < kStackMatchIdBytes) {
      return;
    }
    const std::size_t frames = (item.DataSize - kStackMatchIdBytes) / frame_bytes;
    const std::span<const std::byte> data(
        std::bit_cast<const std::byte*>(static_cast<std::uintptr_t>(item.DataPtr)), item.DataSize);
    event.stack = data.subspan(kStackMatchIdBytes, frames * frame_bytes);
    event.stack_frame_bytes = frame_bytes;
    return;
  }
}

void WINAPI OnEventRecord(PEVENT_RECORD record) {
  if (record == nullptr || record->UserContext == nullptr) {
    return;
  }
  const EVENT_HEADER& header = record->EventHeader;
  EtwEvent event;
  event.provider = FromGuid(header.ProviderId);
  event.id = header.EventDescriptor.Id;
  event.version = header.EventDescriptor.Version;
  event.opcode = header.EventDescriptor.Opcode;
  event.pid = header.ProcessId;
  event.tid = header.ThreadId;
  event.timestamp = header.TimeStamp.QuadPart;
  if ((header.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER) != 0) {
    event.pointer_size = kPointer32;
  } else if ((header.Flags & EVENT_HEADER_FLAG_64_BIT_HEADER) != 0) {
    event.pointer_size = kPointer64;
  } else {
    event.pointer_size = sizeof(void*);
  }
  if (record->UserData != nullptr) {
    event.payload = std::span(static_cast<const std::byte*>(record->UserData),
                              static_cast<std::size_t>(record->UserDataLength));
  }
  ReadStack(*record, event);
  event.record = record;
  static_cast<EtwEventSink*>(record->UserContext)->OnEvent(event);
}

// The T at `offset` of `bytes`, read without naming a union member; the caller checks the bounds.
template <typename T>
[[nodiscard]] T ReadAt(std::span<const std::byte> bytes, std::size_t offset) {
  T value{};
  std::memcpy(&value, bytes.subspan(offset, sizeof(T)).data(), sizeof(T));
  return value;
}

// Writes `value` at `offset` of `object`: a member of an anonymous union.
template <typename Object, typename T>
void WriteAt(Object& object, std::size_t offset, const T& value) {
  const std::span<std::byte> bytes = std::as_writable_bytes(std::span(&object, 1));
  const std::span<const std::byte> source = std::as_bytes(std::span(&value, 1));
  std::ranges::copy(source, bytes.subspan(offset, sizeof(T)).begin());
}

// The NUL-terminated name at `offset` of `buffer`; empty when it does not end inside it.
[[nodiscard]] std::wstring NameAt(std::span<const std::byte> buffer, ULONG offset) {
  if (offset == 0 || offset >= buffer.size()) {
    return {};
  }
  const std::span<const std::byte> rest = buffer.subspan(offset);
  std::wstring name;
  for (std::size_t i = 0; i + 1 < rest.size(); i += 2) {
    const auto unit = ReadAt<wchar_t>(rest, i);
    if (unit == L'\0') {
      return name;
    }
    name.push_back(unit);
  }
  return {};
}

}  // namespace

Result<EtwSession> StartSession(const std::wstring& name, const EtwSessionSettings& settings) {
  if (name.empty() || name.size() >= kNameChars) {
    return std::unexpected(Error::Win32(ERROR_INVALID_PARAMETER, L"StartTraceW: session name"));
  }
  Properties start{};
  start.properties.Wnode.BufferSize = sizeof(start);
  start.properties.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
  start.properties.Wnode.ClientContext = 1;  // Query performance counter time stamps.
  start.properties.LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
  if (settings.mode == EtwLoggerMode::kSystemLogger) {
    start.properties.LogFileMode |= EVENT_TRACE_SYSTEM_LOGGER_MODE;
    start.properties.EnableFlags = settings.classic_flags;
  }
  start.properties.BufferSize = settings.buffer_kib;
  start.properties.MinimumBuffers = settings.minimum_buffers;
  start.properties.MaximumBuffers = settings.maximum_buffers;
  start.properties.FlushTimer = settings.flush_seconds;
  start.properties.LoggerNameOffset = offsetof(Properties, session_name);
  // A real-time session takes no log file name: the offset stays 0.
  CONTROLTRACE_ID handle = 0;
  const ULONG status = StartTraceW(&handle, name.c_str(), &start.properties);
  if (status != ERROR_SUCCESS) {
    return std::unexpected(Error::Win32(status, std::format(L"StartTraceW({})", name)));
  }
  return detail::EtwOwnerAccess::AdoptSession(handle, name);
}

Result<EtwSession> StartRealTimeSession(const std::wstring& name) {
  return StartSession(name, EtwSessionSettings{});
}

Result<void> EnableProvider(const EtwSession& session, const EtwProvider& provider) {
  const GUID id = ToGuid(provider.id);
  ENABLE_TRACE_PARAMETERS parameters{};
  parameters.Version = ENABLE_TRACE_PARAMETERS_VERSION_2;
  parameters.EnableProperty = provider.stacks ? EVENT_ENABLE_PROPERTY_STACK_TRACE : 0;
  ULONG status = EnableTraceEx2(session.handle(), &id, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                                provider.level, provider.keywords, 0, 0, &parameters);
  if (status != ERROR_SUCCESS) {
    return std::unexpected(
        Error::Win32(status, std::format(L"EnableTraceEx2({})", session.name())));
  }
  if (provider.rundown_keywords != 0) {
    status = EnableTraceEx2(session.handle(), &id, EVENT_CONTROL_CODE_CAPTURE_STATE, provider.level,
                            provider.rundown_keywords, 0, 0, nullptr);
    if (status != ERROR_SUCCESS) {
      return std::unexpected(
          Error::Win32(status, std::format(L"EnableTraceEx2(capture state {})", session.name())));
    }
  }
  return {};
}

Result<EtwLosses> QueryLosses(const EtwSession& session) {
  Properties query = ControlProperties();
  const ULONG status =
      ControlTraceW(session.handle(), nullptr, &query.properties, EVENT_TRACE_CONTROL_QUERY);
  if (status != ERROR_SUCCESS) {
    return std::unexpected(
        Error::Win32(status, std::format(L"ControlTraceW(query {})", session.name())));
  }
  return EtwLosses{.events_lost = query.properties.EventsLost,
                   .real_time_buffers_lost = query.properties.RealTimeBuffersLost};
}

Result<void> FlushSession(const EtwSession& session) {
  Properties flush = ControlProperties();
  const ULONG status =
      ControlTraceW(session.handle(), nullptr, &flush.properties, EVENT_TRACE_CONTROL_FLUSH);
  if (status != ERROR_SUCCESS) {
    return std::unexpected(
        Error::Win32(status, std::format(L"ControlTraceW(flush {})", session.name())));
  }
  return {};
}

Result<std::vector<std::wstring>> ListSessionNames() {
  for (std::size_t slots = kFirstSessionSlots; slots <= kMaxSessionSlots; slots *= 2) {
    std::vector<Properties> entries(slots);
    std::vector<EVENT_TRACE_PROPERTIES*> pointers(slots);
    for (std::size_t i = 0; i < slots; ++i) {
      entries.at(i) = ControlProperties();
      pointers.at(i) = &entries.at(i).properties;
    }
    ULONG count = 0;
    const ULONG status = QueryAllTracesW(pointers.data(), static_cast<ULONG>(slots), &count);
    if (status == ERROR_MORE_DATA) {
      continue;
    }
    if (status != ERROR_SUCCESS) {
      return std::unexpected(Error::Win32(status, L"QueryAllTracesW"));
    }
    std::vector<std::wstring> names;
    for (std::size_t i = 0; i < std::min<std::size_t>(count, slots); ++i) {
      const std::array<wchar_t, kNameChars>& name = entries.at(i).session_name;
      const auto length = static_cast<std::size_t>(std::ranges::find(name, L'\0') - name.begin());
      names.emplace_back(name.data(), length);
    }
    return names;
  }
  return std::unexpected(Error::Win32(ERROR_MORE_DATA, L"QueryAllTracesW"));
}

Result<void> StopSessionByName(const std::wstring& name) {
  Properties stop = ControlProperties();
  const ULONG status = ControlTraceW(0, name.c_str(), &stop.properties, EVENT_TRACE_CONTROL_STOP);
  if (status != ERROR_SUCCESS) {
    return std::unexpected(Error::Win32(status, std::format(L"ControlTraceW(stop {})", name)));
  }
  return {};
}

EVENT_TRACE_LOGFILEW detail::RealTimeLogfile(std::wstring& name, EtwEventSink& sink) {
  EVENT_TRACE_LOGFILEW logfile{};
  logfile.LoggerName = name.data();
  // ProcessTraceMode and EventRecordCallback are members of anonymous unions.
  const ULONG mode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD |
                     PROCESS_TRACE_MODE_RAW_TIMESTAMP;
  WriteAt(logfile, offsetof(EVENT_TRACE_LOGFILEW, ProcessTraceMode), mode);
  const PEVENT_RECORD_CALLBACK callback = OnEventRecord;
  WriteAt(logfile, offsetof(EVENT_TRACE_LOGFILEW, EventRecordCallback), callback);
  logfile.Context = &sink;
  return logfile;
}

Result<EtwTrace> OpenRealTimeTrace(const std::wstring& session_name, EtwEventSink& sink) {
  std::wstring name = session_name;  // OpenTraceW takes a writable string.
  EVENT_TRACE_LOGFILEW logfile = detail::RealTimeLogfile(name, sink);
  const PROCESSTRACE_HANDLE handle = OpenTraceW(&logfile);
  if (handle == INVALID_PROCESSTRACE_HANDLE) {
    return std::unexpected(
        Error::Win32(GetLastError(), std::format(L"OpenTraceW({})", session_name)));
  }
  return detail::EtwOwnerAccess::AdoptTrace(handle);
}

Result<void> ProcessRealTimeTrace(std::uint64_t trace) {
  PROCESSTRACE_HANDLE handle = trace;
  const ULONG status = ProcessTrace(&handle, 1, nullptr, nullptr);
  if (status != ERROR_SUCCESS) {
    return std::unexpected(Error::Win32(status, L"ProcessTrace"));
  }
  return {};
}

Result<EtwLayout> QueryEventLayout(const EtwEvent& event) {
  auto* record = static_cast<PEVENT_RECORD>(event.record);
  if (record == nullptr) {
    return std::unexpected(Error::Win32(ERROR_INVALID_PARAMETER, L"TdhGetEventInformation"));
  }
  ULONG size = 0;
  ULONG status = TdhGetEventInformation(record, 0, nullptr, nullptr, &size);
  std::vector<std::byte> buffer;
  // The schema can be loaded between the two calls; one more round takes the new size.
  for (int attempt = 0; attempt < 2 && status == ERROR_INSUFFICIENT_BUFFER; ++attempt) {
    buffer.assign(size, std::byte{0});
    status = TdhGetEventInformation(record, 0, nullptr,
                                    reinterpret_cast<PTRACE_EVENT_INFO>(buffer.data()), &size);
  }
  if (status != ERROR_SUCCESS) {
    return std::unexpected(
        Error::Win32(status, std::format(L"TdhGetEventInformation(event {} version {})", event.id,
                                         static_cast<unsigned>(event.version))));
  }
  if (buffer.size() < sizeof(TRACE_EVENT_INFO)) {
    return std::unexpected(Error::Win32(ERROR_INVALID_DATA, L"TdhGetEventInformation"));
  }
  const auto top_level = ReadAt<ULONG>(buffer, offsetof(TRACE_EVENT_INFO, TopLevelPropertyCount));
  const auto count = ReadAt<ULONG>(buffer, offsetof(TRACE_EVENT_INFO, PropertyCount));
  const std::size_t array_offset = offsetof(TRACE_EVENT_INFO, EventPropertyInfoArray);
  if (top_level > count ||
      array_offset + (std::size_t{count} * sizeof(EVENT_PROPERTY_INFO)) > buffer.size()) {
    return std::unexpected(Error::Win32(ERROR_INVALID_DATA, L"TdhGetEventInformation"));
  }
  EtwLayout layout;
  for (std::size_t i = 0; i < top_level; ++i) {
    const std::span<const std::byte> property = std::span<const std::byte>(buffer).subspan(
        array_offset + (i * sizeof(EVENT_PROPERTY_INFO)), sizeof(EVENT_PROPERTY_INFO));
    const auto flags = ReadAt<ULONG>(property, offsetof(EVENT_PROPERTY_INFO, Flags));
    EtwField field;
    field.name = NameAt(buffer, ReadAt<ULONG>(property, offsetof(EVENT_PROPERTY_INFO, NameOffset)));
    field.is_struct = (flags & PropertyStruct) != 0;
    if (!field.is_struct) {
      // nonStructType: InType, then OutType.
      const std::size_t types = offsetof(EVENT_PROPERTY_INFO, nonStructType);
      field.in_type = ReadAt<USHORT>(property, types);
      field.out_type = ReadAt<USHORT>(property, types + sizeof(USHORT));
    }
    // count and countPropertyIndex share their place, as length and lengthPropertyIndex do.
    const auto length = ReadAt<USHORT>(property, offsetof(EVENT_PROPERTY_INFO, length));
    if ((flags & PropertyParamLength) != 0) {
      field.length_from = length;
    } else {
      field.length = length;
    }
    const auto elements = ReadAt<USHORT>(property, offsetof(EVENT_PROPERTY_INFO, count));
    if ((flags & PropertyParamCount) != 0) {
      field.count_from = elements;
    } else {
      field.count = elements;
    }
    layout.fields.push_back(std::move(field));
  }
  return layout;
}

}  // namespace qi::native
