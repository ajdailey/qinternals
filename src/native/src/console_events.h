#pragma once

#include <windows.h>

#include <optional>

#include "qi/native/console_control.h"

namespace qi::native {

// The event a HandlerRoutine control type names; nullopt for a type QInternals does not handle.
[[nodiscard]] std::optional<ConsoleEvent> ConsoleEventFromControlType(DWORD type) noexcept;

}  // namespace qi::native
