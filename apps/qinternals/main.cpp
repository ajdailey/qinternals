#include <windows.h>

#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "program.h"
#include "qi/native/console_output.h"
#include "qi/native/loader_rules.h"
#include "qi/native/symbol_helper.h"

int WINAPI wWinMain(_In_ HINSTANCE /*instance*/, _In_opt_ HINSTANCE /*previous*/,
                    _In_ LPWSTR /*command_line*/, _In_ int show) {
  if (const qi::Result<void> rules = qi::native::ApplyLoaderRules(); !rules) {
    static_cast<void>(qi::native::WriteStandardLine(qi::native::StandardStream::kError,
                                                    L"qinternals: " + rules.error().ToString(),
                                                    qi::native::LineKind::kText));
    return 1;
  }
  // Before anything else runs in the process: a helper has no log, thread or settings.
  if (const std::optional<int> helper = qi::native::RunSymbolHelperWhenAsked()) {
    return *helper;
  }
  // The CRT splits the command line for wWinMain as for wmain.
  const std::span<wchar_t*> all(__wargv, static_cast<std::size_t>(__argc));
  std::vector<std::wstring_view> arguments;
  for (const wchar_t* argument : all.subspan(all.empty() ? 0 : 1)) {
    arguments.emplace_back(argument);
  }
  return RunProgram(arguments, show);
}
