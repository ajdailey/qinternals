// Command-line parser: the input is UTF-16LE code units, NUL-separated into arguments, parsed for
// both programs. Any input parses or is refused without a crash; a refusal names an argument
// from the input, or none for a -d without its level.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "qi/log/command_line.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  // wchar_t is UTF-16LE on Windows.
  std::wstring text(size / sizeof(wchar_t), L'\0');
  std::memcpy(text.data(), data, text.size() * sizeof(wchar_t));
  std::vector<std::wstring_view> arguments;
  std::wstring_view rest = text;
  while (!rest.empty()) {
    const std::size_t end = rest.find(L'\0');
    arguments.push_back(rest.substr(0, end));
    rest = end == std::wstring_view::npos ? std::wstring_view() : rest.substr(end + 1);
  }
  for (const auto program : {qi::log::Program::kQi, qi::log::Program::kQinternals}) {
    const auto parsed = qi::log::ParseCommandLine(arguments, program);
    if (parsed) {
      continue;
    }
    const std::wstring& refused = parsed.error().argument;
    const bool named = std::ranges::find(arguments, std::wstring_view(refused)) != arguments.end();
    if (parsed.error().problem == qi::log::UsageProblem::kMissingLevel ? !refused.empty()
                                                                       : !named) {
      std::abort();
    }
  }
  return 0;
}
