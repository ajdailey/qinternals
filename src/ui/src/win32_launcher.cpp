#include "qi/ui/win32_launcher.h"

#include <objbase.h>
#include <shellapi.h>
#include <wil/resource.h>
#include <windows.h>

#include <expected>
#include <format>
#include <string>
#include <utility>

#include "qi/common/error.h"
#include "qi/common/expected.h"

namespace qi::ui {
namespace {

// ShellExecuteExW in a COM apartment of its own: the shell may run an extension that needs a
// single-threaded one. The error names `target`.
[[nodiscard]] Result<void> Execute(SHELLEXECUTEINFOW& info, const std::wstring& target) {
  const HRESULT initialized =
      CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  const auto uninitialize = wil::scope_exit([initialized]() noexcept {
    if (SUCCEEDED(initialized)) {
      CoUninitialize();
    }
  });
  if (ShellExecuteExW(&info) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, std::format(L"ShellExecuteExW({})", target)));
  }
  return {};
}

// The foreground window when it is this program's; null otherwise.
[[nodiscard]] HWND OwnForegroundWindow() noexcept {
  const HWND window = GetForegroundWindow();
  DWORD process = 0;
  return window != nullptr && GetWindowThreadProcessId(window, &process) != 0 &&
                 process == GetCurrentProcessId()
             ? window
             : nullptr;
}

void Close(void* process) {
  if (process != nullptr) {
    static_cast<void>(CloseHandle(process));
  }
}

}  // namespace

Result<void> Win32Launcher::Open(const std::wstring& target) {
  SHELLEXECUTEINFOW info{};
  info.cbSize = sizeof(SHELLEXECUTEINFOW);
  info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  info.lpVerb = L"open";
  info.lpFile = target.c_str();
  info.nShow = SW_SHOWNORMAL;
  return Execute(info, target);
}

Result<services::OwnedProcess> Win32Launcher::RunElevated(const std::wstring& program,
                                                          const std::wstring& arguments) {
  SHELLEXECUTEINFOW info{};
  info.cbSize = sizeof(SHELLEXECUTEINFOW);
  info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOCLOSEPROCESS;
  info.hwnd = OwnForegroundWindow();
  info.lpVerb = L"runas";
  info.lpFile = program.c_str();
  info.lpParameters = arguments.c_str();
  info.nShow = SW_SHOWNORMAL;
  const Result<void> started = Execute(info, program);
  services::OwnedProcess process(info.hProcess, &Close);
  if (!started) {
    return std::unexpected(started.error());
  }
  return process;
}

}  // namespace qi::ui
