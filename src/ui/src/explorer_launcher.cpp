#include "qi/ui/explorer_launcher.h"

#include <windows.h>
// Before the interfaces: these two define what their headers use, ShellExecute's macro included.
#include <ole2.h>
#include <shellapi.h>
// The shell's interfaces.
#include <exdisp.h>
#include <servprov.h>
#include <shldisp.h>
#include <shlguid.h>
#include <shlobj_core.h>
#include <shobjidl_core.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <expected>
#include <format>
#include <memory>
#include <string>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/ui/win32_launcher.h"
#include "shell_apartment.h"

namespace qi::ui {
namespace {

[[nodiscard]] Error Failed(HRESULT result, const std::wstring& target, const wchar_t* step) {
  return Error::HResult(result, std::format(L"open {} through Explorer: {}", target, step));
}

// The automation object of the Explorer that shows the desktop: it lives in that process.
[[nodiscard]] Result<wil::com_ptr_nothrow<IShellDispatch2>> DesktopExplorer(
    const std::wstring& target) {
  wil::com_ptr_nothrow<IShellWindows> windows;
  if (const HRESULT made = CoCreateInstance(__uuidof(ShellWindows), nullptr, CLSCTX_LOCAL_SERVER,
                                            IID_PPV_ARGS(windows.put()));
      FAILED(made)) {
    return std::unexpected(Failed(made, target, L"ShellWindows"));
  }
  VARIANT desktop{};
  desktop.vt = VT_I4;
  desktop.lVal = CSIDL_DESKTOP;
  VARIANT none{};
  long window = 0;
  wil::com_ptr_nothrow<IDispatch> found;
  // S_FALSE without a desktop window: no Explorer runs as the shell.
  if (const HRESULT result = windows->FindWindowSW(&desktop, &none, SWC_DESKTOP, &window,
                                                   SWFO_NEEDDISPATCH, found.put());
      result != S_OK || !found) {
    return std::unexpected(
        Failed(FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_NOT_FOUND), target, L"desktop"));
  }
  wil::com_ptr_nothrow<IServiceProvider> services;
  if (const HRESULT result = found.query_to(services.put()); FAILED(result)) {
    return std::unexpected(Failed(result, target, L"IServiceProvider"));
  }
  wil::com_ptr_nothrow<IShellBrowser> browser;
  if (const HRESULT result =
          services->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(browser.put()));
      FAILED(result)) {
    return std::unexpected(Failed(result, target, L"IShellBrowser"));
  }
  wil::com_ptr_nothrow<IShellView> view;
  if (const HRESULT result = browser->QueryActiveShellView(view.put()); FAILED(result) || !view) {
    return std::unexpected(Failed(FAILED(result) ? result : E_NOINTERFACE, target, L"IShellView"));
  }
  wil::com_ptr_nothrow<IShellFolderViewDual> folder_view;
  if (const HRESULT result = view->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(folder_view.put()));
      FAILED(result)) {
    return std::unexpected(Failed(result, target, L"IShellFolderViewDual"));
  }
  wil::com_ptr_nothrow<IDispatch> application;
  if (const HRESULT result = folder_view->get_Application(application.put());
      FAILED(result) || !application) {
    return std::unexpected(Failed(FAILED(result) ? result : E_NOINTERFACE, target, L"Application"));
  }
  wil::com_ptr_nothrow<IShellDispatch2> shell;
  if (const HRESULT result = application.query_to(shell.put()); FAILED(result)) {
    return std::unexpected(Failed(result, target, L"IShellDispatch2"));
  }
  return shell;
}

// Has the desktop's Explorer open `file`, with `arguments` if any. The errors name `target`.
[[nodiscard]] Result<void> OpenThroughExplorer(const std::wstring& file,
                                               const std::wstring& arguments,
                                               const std::wstring& target) {
  const auto apartment = ShellApartment();
  const Result<wil::com_ptr_nothrow<IShellDispatch2>> shell = DesktopExplorer(target);
  if (!shell) {
    return std::unexpected(shell.error());
  }
  // Lets the window it opens come to the front; without it the window opens behind.
  static_cast<void>(CoAllowSetForegroundWindow(shell->get(), nullptr));
  const wil::unique_bstr name(SysAllocString(file.c_str()));
  const wil::unique_bstr parameters(SysAllocString(arguments.c_str()));
  const wil::unique_bstr verb(SysAllocString(L"open"));
  if (!name || !parameters || !verb) {
    return std::unexpected(Failed(E_OUTOFMEMORY, target, L"SysAllocString"));
  }
  // The strings stay this function's: a VARIANT is not cleared by going out of scope.
  VARIANT argument{};
  argument.vt = VT_BSTR;
  argument.bstrVal = parameters.get();
  VARIANT operation{};
  operation.vt = VT_BSTR;
  operation.bstrVal = verb.get();
  VARIANT show{};
  show.vt = VT_I4;
  show.lVal = SW_SHOWNORMAL;
  const VARIANT folder{};
  if (const HRESULT opened = (*shell)->ShellExecute(name.get(), argument, folder, operation, show);
      FAILED(opened)) {
    return std::unexpected(Failed(opened, target, L"ShellExecute"));
  }
  return {};
}

[[nodiscard]] Result<std::wstring> ExplorerPath() {
  std::wstring folder(64, L'\0');
  for (;;) {
    const UINT length = GetSystemWindowsDirectoryW(folder.data(), static_cast<UINT>(folder.size()));
    if (length == 0) {
      const DWORD error = GetLastError();
      return std::unexpected(Error::Win32(error, L"GetSystemWindowsDirectoryW"));
    }
    const bool fits = length < folder.size();
    folder.resize(length);
    if (fits) {
      return folder + L"\\explorer.exe";
    }
  }
}

}  // namespace

ExplorerLauncher::ExplorerLauncher() : direct_(std::make_unique<Win32Launcher>()) {}
ExplorerLauncher::~ExplorerLauncher() = default;

Result<void> ExplorerLauncher::Open(const std::wstring& target) {
  return OpenThroughExplorer(target, {}, target);
}

Result<void> ExplorerLauncher::ShowInFolder(const std::wstring& path) {
  // No Windows file name holds one; in one the rest would be another argument.
  if (path.empty() || path.contains(L'"')) {
    return std::unexpected(Error::Win32(ERROR_INVALID_NAME, std::format(L"show {}", path)));
  }
  const Result<std::wstring> explorer = ExplorerPath();
  if (!explorer) {
    return std::unexpected(explorer.error());
  }
  return OpenThroughExplorer(*explorer, std::format(L"/select,\"{}\"", path), path);
}

Result<services::OwnedProcess> ExplorerLauncher::RunElevated(const std::wstring& program,
                                                             const std::wstring& arguments) {
  return direct_->RunElevated(program, arguments);
}

std::shared_ptr<services::Launcher> MakeLauncher(const Result<bool>& elevated) {
  if (elevated && !*elevated) {
    return std::make_shared<Win32Launcher>();
  }
  return std::make_shared<ExplorerLauncher>();
}

}  // namespace qi::ui
