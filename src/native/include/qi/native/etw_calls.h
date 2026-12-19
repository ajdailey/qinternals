#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/etw_owners.h"

namespace qi::native {

inline constexpr std::size_t kGuidTailBytes = 8;

// A GUID in its in-memory form.
struct Guid {
  std::uint32_t data1 = 0;
  std::uint16_t data2 = 0;
  std::uint16_t data3 = 0;
  std::array<std::uint8_t, kGuidTailBytes> data4{};

  friend auto operator<=>(const Guid&, const Guid&) = default;
};

// One provider a session enables (EnableTraceEx2): events at `level` or below whose keywords
// match any bit of `keywords`.
struct EtwProvider {
  Guid id{};
  std::uint8_t level = 0;
  std::uint64_t keywords = 0;
};

// A session's loss counters (ControlTraceW, EVENT_TRACE_CONTROL_QUERY).
struct EtwLosses {
  std::uint32_t events_lost = 0;
  std::uint32_t real_time_buffers_lost = 0;
};

// One event, as the consumer callback receives it. Valid during the callback only.
struct EtwEvent {
  Guid provider{};
  std::uint16_t id = 0;
  std::uint8_t version = 0;
  std::uint8_t opcode = 0;
  std::uint32_t pid = 0;
  std::uint32_t tid = 0;
  std::int64_t timestamp = 0;                        // Query performance counter units.
  std::size_t pointer_size = sizeof(std::uint64_t);  // 4 for an event a 32-bit process logged.
  std::span<const std::byte> payload{};
  void* record = nullptr;  // The system's EVENT_RECORD, for QueryEventLayout.
};

// Receives the events of a trace on the thread in ProcessRealTimeTrace. Must not throw.
class EtwEventSink {
 public:
  EtwEventSink() = default;
  EtwEventSink(const EtwEventSink&) = delete;
  EtwEventSink& operator=(const EtwEventSink&) = delete;
  EtwEventSink(EtwEventSink&&) = delete;
  EtwEventSink& operator=(EtwEventSink&&) = delete;

  virtual void OnEvent(const EtwEvent& event) noexcept = 0;

 protected:
  ~EtwEventSink() = default;
};

// TDH in-types (TDH_INTYPE_*) the payload reader knows.
namespace etw_in_type {
inline constexpr std::uint16_t kUnicodeString = 1;
inline constexpr std::uint16_t kAnsiString = 2;
inline constexpr std::uint16_t kInt8 = 3;
inline constexpr std::uint16_t kUInt8 = 4;
inline constexpr std::uint16_t kInt16 = 5;
inline constexpr std::uint16_t kUInt16 = 6;
inline constexpr std::uint16_t kInt32 = 7;
inline constexpr std::uint16_t kUInt32 = 8;
inline constexpr std::uint16_t kInt64 = 9;
inline constexpr std::uint16_t kUInt64 = 10;
inline constexpr std::uint16_t kFloat = 11;
inline constexpr std::uint16_t kDouble = 12;
inline constexpr std::uint16_t kBoolean = 13;
inline constexpr std::uint16_t kBinary = 14;
inline constexpr std::uint16_t kGuid = 15;
inline constexpr std::uint16_t kPointer = 16;
inline constexpr std::uint16_t kFileTime = 17;
inline constexpr std::uint16_t kSystemTime = 18;
inline constexpr std::uint16_t kSid = 19;
inline constexpr std::uint16_t kHexInt32 = 20;
inline constexpr std::uint16_t kHexInt64 = 21;
inline constexpr std::uint16_t kManifestCountedString = 22;
inline constexpr std::uint16_t kManifestCountedAnsiString = 23;
inline constexpr std::uint16_t kManifestCountedBinary = 25;
inline constexpr std::uint16_t kCountedString = 300;
inline constexpr std::uint16_t kCountedAnsiString = 301;
inline constexpr std::uint16_t kUnicodeChar = 306;
inline constexpr std::uint16_t kAnsiChar = 307;
inline constexpr std::uint16_t kSizeT = 308;
inline constexpr std::uint16_t kHexDump = 309;
inline constexpr std::uint16_t kWbemSid = 310;
}  // namespace etw_in_type

// One top-level property of an event's schema (TdhGetEventInformation).
struct EtwField {
  std::wstring name{};
  std::uint16_t in_type = 0;
  std::uint16_t out_type = 0;
  bool is_struct = false;                    // Its members are not described here.
  std::uint16_t length = 0;                  // Fixed length in bytes; 0 when the type sets it.
  std::optional<std::size_t> length_from{};  // The property holding the length instead.
  std::uint16_t count = 1;                   // Fixed element count.
  std::optional<std::size_t> count_from{};   // The property holding the count instead.

  friend bool operator==(const EtwField&, const EtwField&) = default;
};

struct EtwLayout {
  std::vector<EtwField> fields;  // Top-level properties, in payload order.

  friend bool operator==(const EtwLayout&, const EtwLayout&) = default;
};

// The ETW controller and consumer calls. Documented APIs, statically imported; each blocks
// briefly in the kernel except ProcessRealTimeTrace, which blocks until the trace closes. Call
// them on a worker. Starting a session needs an administrator or a Performance Log Users member:
// otherwise ERROR_ACCESS_DENIED.

// Starts real-time session `name` with the system's buffer settings (StartTraceW with zero buffer
// sizes and counts) and query performance counter time stamps.
[[nodiscard]] Result<EtwSession> StartRealTimeSession(const std::wstring& name);

// EnableTraceEx2 with EVENT_CONTROL_CODE_ENABLE_PROVIDER.
[[nodiscard]] Result<void> EnableProvider(const EtwSession& session, const EtwProvider& provider);

[[nodiscard]] Result<EtwLosses> QueryLosses(const EtwSession& session);

// The names of every session this token can see (QueryAllTracesW).
[[nodiscard]] Result<std::vector<std::wstring>> ListSessionNames();

// ControlTraceW(EVENT_TRACE_CONTROL_STOP) by name.
[[nodiscard]] Result<void> StopSessionByName(const std::wstring& name);

// OpenTraceW on real-time session `session_name`, delivering each event to `sink`, which must
// outlive the trace's ProcessRealTimeTrace call.
[[nodiscard]] Result<EtwTrace> OpenRealTimeTrace(const std::wstring& session_name,
                                                 EtwEventSink& sink);

// ProcessTrace on the handle of an EtwTrace: blocks until the trace is closed (EtwTrace
// destroyed or replaced) or its session stops. Returns ProcessTrace's error, ERROR_CANCELLED
// included.
[[nodiscard]] Result<void> ProcessRealTimeTrace(std::uint64_t trace);

// The top-level properties of `event`'s schema (TdhGetEventInformation). Call it from the sink
// during the event's callback only.
[[nodiscard]] Result<EtwLayout> QueryEventLayout(const EtwEvent& event);

}  // namespace qi::native
