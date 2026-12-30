#include "qi/ui/explorer_launcher.h"

#include <windows.h>
// Before the interfaces: these two define what their headers use, ShellExecute's macro included.
#include <ole2.h>
#include <shellapi.h>
// The shell's interfaces.
#include <exdisp.h>
#include <propvarutil.h>
#include <servprov.h>
#include <shldisp.h>
#include <shlguid.h>
#include <shlobj_core.h>
#include <shobjidl_core.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <cstddef>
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
  wil::unique_variant desktop;
  if (const HRESULT made = InitVariantFromInt32(CSIDL_DESKTOP, desktop.addressof()); FAILED(made)) {
    return std::unexpected(Failed(made, target, L"VARIANT"));
  }
  wil::unique_variant none;
  long window = 0;
  wil::com_ptr_nothrow<IDispatch> found;
  // S_FALSE without a desktop window: no Explorer runs as the shell.
  if (const HRESULT result =
          windows->FindWindowSW(desktop.addressof(), none.addressof(), SWC_DESKTOP, &window,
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
  // GetItemObject gives the view's automation object as IDispatch only; asked for
  // IShellFolderViewDual it answers E_NOINTERFACE.
  wil::com_ptr_nothrow<IDispatch> background;
  if (const HRESULT result = view->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(background.put()));
      FAILED(result) || !background) {
    return std::unexpected(
        Failed(FAILED(result) ? result : E_NOINTERFACE, target, L"SVGIO_BACKGROUND"));
  }
  wil::com_ptr_nothrow<IShellFolderViewDual> folder_view;
  if (const HRESULT result = background.query_to(folder_view.put()); FAILED(result)) {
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

struct Request {
  std::wstring file;
  std::wstring arguments;
  std::wstring target;  // What the errors name.
};

// Has the desktop's Explorer open the file, with the arguments if any.
[[nodiscard]] Result<void> OpenThroughExplorer(const Request& request) {
  const auto apartment = ShellApartment();
  const Result<wil::com_ptr_nothrow<IShellDispatch2>> shell = DesktopExplorer(request.target);
  if (!shell) {
    return std::unexpected(shell.error());
  }
  // Lets the window it opens come to the front; without it the window opens behind.
  static_cast<void>(CoAllowSetForegroundWindow(shell->get(), nullptr));
  const wil::unique_bstr name(SysAllocString(request.file.c_str()));
  if (!name) {
    return std::unexpected(Failed(E_OUTOFMEMORY, request.target, L"SysAllocString"));
  }
  wil::unique_variant arguments;
  wil::unique_variant folder;
  wil::unique_variant verb;
  wil::unique_variant show;
  for (const HRESULT made :
       {InitVariantFromString(request.arguments.c_str(), arguments.addressof()),
        InitVariantFromString(L"open", verb.addressof()),
        InitVariantFromInt32(SW_SHOWNORMAL, show.addressof())}) {
    if (FAILED(made)) {
      return std::unexpected(Failed(made, request.target, L"VARIANT"));
    }
  }
  if (const HRESULT opened =
          (*shell)->ShellExecute(name.get(), *arguments.addressof(), *folder.addressof(),
                                 *verb.addressof(), *show.addressof());
      FAILED(opened)) {
    return std::unexpected(Failed(opened, request.target, L"ShellExecute"));
  }
  return {};
}

[[nodiscard]] Result<std::wstring> ExplorerPath() {
  constexpr std::size_t kFirstSize = 64;
  std::wstring folder(kFirstSize, L'\0');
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
  return OpenThroughExplorer({.file = target, .arguments = {}, .target = target});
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
  return OpenThroughExplorer(
      {.file = *explorer, .arguments = std::format(L"/select,\"{}\"", path), .target = path});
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
