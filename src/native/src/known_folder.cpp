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

// At run time: a core library does not import userenv.
using GetUserProfileDirectoryFn = BOOL(WINAPI*)(HANDLE token, LPWSTR path, LPDWORD size);

// `name` of the system's `module`, which stays loaded.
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
        Error::Win32(error, std::format(L"GetProcAddress({}) for the profile folder", module)));
  }
  return found;
}

}  // namespace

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
