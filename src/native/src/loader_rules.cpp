#include "qi/native/loader_rules.h"

#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <expected>
#include <format>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "qi/native/text.h"

namespace qi::native {
namespace {

constexpr std::wstring_view kPrefix = L"DBGHELP_";

// The names of this process's environment variables that start with kPrefix, ignoring case.
[[nodiscard]] Result<std::vector<std::wstring>> PrefixedVariables() {
  const wil::unique_environstrings_ptr block(GetEnvironmentStringsW());
  if (!block) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"GetEnvironmentStringsW"));
  }
  std::vector<std::wstring> names;
  // "name=value" strings, each NUL-terminated, ended by an empty one.
  for (const wchar_t* next = block.get(); *next != L'\0';) {
    const std::wstring_view entry(next);
    if (EqualsIgnoringCase(entry.substr(0, kPrefix.size()), kPrefix)) {
      names.emplace_back(entry.substr(0, entry.find(L'=')));
    }
    next = std::next(next, static_cast<std::ptrdiff_t>(entry.size() + 1));
  }
  return names;
}

}  // namespace

Result<void> ApplyLoaderRules() {
  if (SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_USER_DIRS) == 0) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"SetDefaultDllDirectories"));
  }
  const Result<std::vector<std::wstring>> names = PrefixedVariables();
  if (!names) {
    return std::unexpected(names.error());
  }
  for (const std::wstring& name : *names) {
    if (SetEnvironmentVariableW(name.c_str(), nullptr) == 0) {
      const DWORD error = GetLastError();
      return std::unexpected(
          Error::Win32(error, std::format(L"SetEnvironmentVariableW({})", name)));
    }
  }
  return {};
}

}  // namespace qi::native
