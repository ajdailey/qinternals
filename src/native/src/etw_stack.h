#pragma once

#include <windows.h>
// evntcons.h needs windows.h first.
#include <evntcons.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "qi/native/etw_calls.h"

namespace qi::native::detail {

using EtwStackBuffer = std::array<std::uint64_t, kMaxEtwStackFrames>;

struct EtwStack {
  std::uint64_t match = 0;  // EtwEvent::stack_match.
  std::span<const std::uint64_t> addresses{};
};

// The stack trace item of `record`, its return addresses copied into `buffer`: a 32-bit one's are
// widened, and what does not fit is cut. Nothing for a record without one or with one too short for
// its match id.
[[nodiscard]] EtwStack ReadStack(const EVENT_RECORD& record, EtwStackBuffer& buffer);

// EtwEvent::own_schema: whether `record` has a schema item (EVENT_HEADER_EXT_TYPE_EVENT_SCHEMA_TL).
[[nodiscard]] bool HasOwnSchema(const EVENT_RECORD& record);

// The EVENT_FILTER_EVENT_ID of an EVENT_FILTER_TYPE_STACKWALK filter that lets in the events of
// `ids` only.
[[nodiscard]] std::vector<std::byte> StackFilter(std::span<const std::uint16_t> ids);

}  // namespace qi::native::detail
