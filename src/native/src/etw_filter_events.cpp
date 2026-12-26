#include "qi/native/etw_filter_events.h"

#include <windows.h>
// evntrace.h needs windows.h first.
#include <evntrace.h>

#include <array>
#include <cstddef>
#include <expected>
#include <format>
#include <string>

#include "qi/common/error.h"

namespace qi::native {
namespace {

// The buffer of TraceSystemTraceEnableFlagsInfo: eight 32-bit group masks, the first the session's
// EnableFlags. The SDK documents the class and not the buffer.
constexpr std::size_t kGroupMasks = 8;
using GroupMasks = std::array<ULONG, kGroupMasks>;
constexpr ULONG kGroupMaskBytes = sizeof(GroupMasks);

constexpr std::size_t kFilterMask = 4;
constexpr ULONG kFilterInitiation = 0x00080000;  // Callback initiation; no completion or failure.

[[nodiscard]] Result<GroupMasks> ReadMasks(const EtwSession& session) {
  GroupMasks masks{};
  ULONG returned = 0;
  const ULONG status = TraceQueryInformation(session.handle(), TraceSystemTraceEnableFlagsInfo,
                                             masks.data(), kGroupMaskBytes, &returned);
  if (status != ERROR_SUCCESS) {
    return std::unexpected(Error::Win32(
        status, std::format(L"TraceQueryInformation(enable flags {})", session.name())));
  }
  if (returned != kGroupMaskBytes) {
    return std::unexpected(
        Error::Win32(ERROR_NOT_SUPPORTED,
                     std::format(L"TraceQueryInformation(enable flags {}): {} bytes, expected {}",
                                 session.name(), returned, kGroupMaskBytes)));
  }
  return masks;
}

[[nodiscard]] ULONG WriteMasks(const EtwSession& session, GroupMasks& masks) noexcept {
  return TraceSetInformation(session.handle(), TraceSystemTraceEnableFlagsInfo, masks.data(),
                             kGroupMaskBytes);
}

}  // namespace

Result<void> EnableFilterEvents(const EtwSession& session) {
  Result<GroupMasks> before = ReadMasks(session);
  if (!before) {
    return std::unexpected(before.error());
  }
  GroupMasks wanted = *before;
  wanted.at(kFilterMask) |= kFilterInitiation;
  const ULONG status = WriteMasks(session, wanted);
  if (status != ERROR_SUCCESS) {
    return std::unexpected(
        Error::Win32(status, std::format(L"TraceSetInformation(enable flags {})", session.name())));
  }
  const Result<GroupMasks> after = ReadMasks(session);
  if (!after || (after->at(kFilterMask) & kFilterInitiation) == 0) {
    // Without the check the events may be on: a failure must leave them off. The write's own
    // failure changes nothing here.
    static_cast<void>(WriteMasks(session, *before));
  }
  if (!after) {
    return std::unexpected(after.error());
  }
  if ((after->at(kFilterMask) & kFilterInitiation) == 0) {
    return std::unexpected(Error::Win32(
        ERROR_NOT_SUPPORTED,
        std::format(L"TraceSetInformation(enable flags {}): the group is not set after it",
                    session.name())));
  }
  return {};
}

}  // namespace qi::native
