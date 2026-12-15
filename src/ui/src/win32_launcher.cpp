#include "qi/ui/win32_launcher.h"

#include <objbase.h>
#include <shellapi.h>
#include <shlobj_core.h>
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

// A COM apartment for one shell call, released with the object: the shell may run an extension that
// needs a single-threaded one.
[[nodiscard]] auto ShellApartment() {
  const HRESULT initialized =
      CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  return wil::scope_exit([initialized]() noexcept {
    if (SUCCEEDED(initialized)) {
      CoUninitialize();
    }
  });
}

// ShellExecuteExW in an apartment of its own. The error names `target`.
[[nodiscard]] Result<void> Execute(SHELLEXECUTEINFOW& info, const std::wstring& target) {
  const auto apartment = ShellApartment();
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

Result<void> Win32Launcher::ShowInFolder(const std::wstring& path) {
  const auto apartment = ShellApartment();
  wil::unique_cotaskmem_ptr<ITEMIDLIST> item;
  // An item of the path itself: no verb, no command line, so nothing in the name is interpreted.
  const HRESULT parsed =
      SHParseDisplayName(path.c_str(), nullptr, wil::out_param(item), 0, nullptr);
  if (FAILED(parsed)) {
    return std::unexpected(Error::HResult(parsed, std::format(L"SHParseDisplayName({})", path)));
  }
  if (const HRESULT opened = SHOpenFolderAndSelectItems(item.get(), 0, nullptr, 0);
      FAILED(opened)) {
    return std::unexpected(
        Error::HResult(opened, std::format(L"SHOpenFolderAndSelectItems({})", path)));
  }
  return {};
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
