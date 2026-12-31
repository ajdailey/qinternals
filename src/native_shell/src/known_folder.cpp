#include "qi/native_shell/known_folder.h"

#include <wil/resource.h>
#include <windows.h>
// These need windows.h first.
#include <combaseapi.h>
#include <shlobj_core.h>

#include <expected>
#include <format>
#include <string>

#include "qi/common/error.h"
#include "qi/common/expected.h"

namespace qi::native_shell {
namespace {

// FOLDERID_LocalAppData, whose definition is in uuid.lib.
constexpr GUID kLocalAppData{.Data1 = 0xF1B32785,
                             .Data2 = 0x6FBA,
                             .Data3 = 0x4FCF,
                             .Data4 = {0x9D, 0x55, 0x7B, 0x8E, 0x7F, 0x15, 0x70, 0x91}};

// `name` of the system's `module`, loaded for good. At run time: a core target imports neither
// shell32 nor ole32.
template <typename Function>
[[nodiscard]] Result<Function> SystemFunction(const wchar_t* module, const char* name) {
  const HMODULE loaded = LoadLibraryExW(module, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (loaded == nullptr) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, std::format(L"LoadLibraryExW({})", module)));
  }
  const auto found =
      reinterpret_cast<Function>(reinterpret_cast<void (*)()>(GetProcAddress(loaded, name)));
  if (found == nullptr) {
    const DWORD error = GetLastError();
    return std::unexpected(
        Error::Win32(error, std::format(L"GetProcAddress({}) for a known folder", module)));
  }
  return found;
}

}  // namespace

Result<std::wstring> LocalAppDataFolder() {
  const auto get =
      SystemFunction<decltype(&SHGetKnownFolderPath)>(L"shell32.dll", "SHGetKnownFolderPath");
  if (!get) {
    return std::unexpected(get.error());
  }
  const auto free = SystemFunction<decltype(&CoTaskMemFree)>(L"ole32.dll", "CoTaskMemFree");
  if (!free) {
    return std::unexpected(free.error());
  }
  PWSTR path = nullptr;
  const HRESULT result = (*get)(kLocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &path);
  // Also after a failure, as its documentation asks.
  const auto release = wil::scope_exit([&path, &free]() noexcept { (*free)(path); });
  if (FAILED(result) || path == nullptr) {
    return std::unexpected(Error::HResult(result, L"SHGetKnownFolderPath(LocalAppData)"));
  }
  return std::wstring(path);
}

}  // namespace qi::native_shell
