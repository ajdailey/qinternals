#pragma once

#include <algorithm>
#include <string_view>

namespace qi {

// Whether `path` is a name followed by `extension`, which is in lower case with its dot; A to Z in
// `path` match in any case.
[[nodiscard]] constexpr bool HasExtension(std::wstring_view path, std::wstring_view extension) {
  return path.size() > extension.size() &&
         std::ranges::equal(path.substr(path.size() - extension.size()), extension,
                            [](wchar_t given, wchar_t lower) {
                              return given == lower ||
                                     (given >= L'A' && given <= L'Z' &&
                                      static_cast<wchar_t>(given - L'A' + L'a') == lower);
                            });
}

}  // namespace qi
