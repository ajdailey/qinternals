#include "qi/native/known_folder.h"

#include <wil/resource.h>
#include <windows.h>

#include <expected>
#include <format>
#include <string>

#include "qi/common/error.h"
#include "qi/common/expected.h"

namespace qi::native {
namespace {

using SHGetKnownFolderPathFn = HRESULT(WINAPI*)(const GUID& folder, DWORD flags, HANDLE token,
                                                PWSTR* path);
// ole32's: combaseapi.h, which declares it, needs window types that a core library leaves out.
using CoTaskMemFreeFn = void(WINAPI*)(void* memory);
// At run time: a core library does not import userenv.
using GetUserProfileDirectoryFn = BOOL(WINAPI*)(HANDLE token, LPWSTR path, LPDWORD size);
constexpr GUID kLocalAppData{.Data1 = 0xF1B32785,
                             .Data2 = 0x6FBA,
                             .Data3 = 0x4FCF,
                             .Data4 = {0x9D, 0x55, 0x7B, 0x8E, 0x7F, 0x15, 0x70, 0x91}};
constexpr DWORD kDoNotVerify = 0x00004000;  // KF_FLAG_DONT_VERIFY

// `name` of the system's `module`, which stays loaded: shell32 starts threads.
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
  // At run time: a core library does not import shell32.
  const auto get = SystemFunction<SHGetKnownFolderPathFn>(L"shell32.dll", "SHGetKnownFolderPath");
  if (!get) {
    return std::unexpected(get.error());
  }
  const auto free = SystemFunction<CoTaskMemFreeFn>(L"ole32.dll", "CoTaskMemFree");
  if (!free) {
    return std::unexpected(free.error());
  }
  PWSTR path = nullptr;
  const HRESULT result = (*get)(kLocalAppData, kDoNotVerify, nullptr, &path);
  // Also after a failure, as its documentation asks.
  const auto release = wil::scope_exit([&path, &free]() noexcept { (*free)(path); });
  if (FAILED(result) || path == nullptr) {
    return std::unexpected(Error::HResult(result, L"SHGetKnownFolderPath(LocalAppData)"));
  }
  return std::wstring(path);
}

Result<std::wstring> UserProfileFolder() {
  const auto get =
      SystemFunction<GetUserProfileDirectoryFn>(L"userenv.dll", "GetUserProfileDirectoryW");
  if (!get) {
    return std::unexpected(get.error());
  }
  wil::unique_handle token;
  if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put()) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"OpenProcessToken(TOKEN_QUERY)"));
  }
  // The size counts the terminating null, on the way in and out.
  std::wstring path;
  DWORD size = 0;
  while ((*get)(token.get(), path.empty() ? nullptr : path.data(), &size) == 0) {
    const DWORD error = GetLastError();
    if (error != ERROR_INSUFFICIENT_BUFFER || size <= path.size()) {
      return std::unexpected(Error::Win32(error, L"GetUserProfileDirectoryW"));
    }
    path.resize(size);
  }
  path.resize(path.find(L'\0') == std::wstring::npos ? path.size() : path.find(L'\0'));
  if (path.empty()) {
    return std::unexpected(Error::Win32(ERROR_PATH_NOT_FOUND, L"GetUserProfileDirectoryW"));
  }
  return path;
}

}  // namespace qi::native
