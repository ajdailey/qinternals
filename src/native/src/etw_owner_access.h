#pragma once

#include <cstdint>
#include <string>
#include <utility>

#include "qi/native/etw_owners.h"

namespace qi::native::detail {

// Wraps a handle from StartTraceW or OpenTraceW in its owner. Only the native-access library and
// its tests include this header: nothing above it creates ETW handles.
struct EtwOwnerAccess {
  // `name` is the session's name, kept for diagnostics; the stop uses the handle.
  [[nodiscard]] static EtwSession AdoptSession(std::uint64_t handle, std::wstring name) noexcept {
    return {handle, std::move(name)};
  }
  [[nodiscard]] static EtwTrace AdoptTrace(std::uint64_t handle) noexcept {
    return EtwTrace(handle);
  }
};

}  // namespace qi::native::detail
