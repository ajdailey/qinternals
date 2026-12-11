#include "qi/ui/win32_gui_resources.h"

#include <windows.h>

#include <cstdint>
#include <expected>
#include <format>
#include <optional>

#include "qi/common/error.h"

namespace qi::ui {
namespace {

// One count: 0 is also the failure value, told apart by the last error.
[[nodiscard]] Result<std::uint32_t> Count(HANDLE process, DWORD kind) {
  SetLastError(ERROR_SUCCESS);
  const DWORD count = GetGuiResources(process, kind);
  if (count == 0) {
    const DWORD error = GetLastError();
    if (error != ERROR_SUCCESS) {
      return std::unexpected(Error::Win32(error, L"GetGuiResources"));
    }
  }
  return count;
}

}  // namespace

Win32GuiResources::Win32GuiResources() {
  DWORD session = 0;
  if (ProcessIdToSessionId(GetCurrentProcessId(), &session) != FALSE) {
    session_ = session;
  }
}

Result<snapshot::GuiObjectCounts> Win32GuiResources::Counts(void* process,
                                                            std::optional<std::uint32_t> session) {
  if (session && session_ && *session != *session_) {
    return std::unexpected(Error::Win32(snapshot::kErrorOtherSession,
                                        std::format(L"GetGuiResources: session {}", *session)));
  }
  const Result<std::uint32_t> gdi = Count(process, GR_GDIOBJECTS);
  if (!gdi) {
    return std::unexpected(gdi.error());
  }
  const Result<std::uint32_t> user = Count(process, GR_USEROBJECTS);
  if (!user) {
    return std::unexpected(user.error());
  }
  return snapshot::GuiObjectCounts{.gdi = *gdi, .user = *user};
}

}  // namespace qi::ui
