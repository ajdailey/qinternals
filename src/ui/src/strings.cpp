#include "qi/ui/strings.h"

#include <cstdint>
#include <format>
#include <string>

#include "qi/native/string_table.h"

namespace qi::ui {

std::wstring Text(int id) {
  auto text = native::LoadResourceString(static_cast<std::uint16_t>(id));
  return text ? *std::move(text) : std::format(L"#{}", id);
}

std::wstring Filled(const std::wstring& pattern, const std::wstring& value) {
  try {
    return std::vformat(pattern, std::make_wformat_args(value));
  } catch (const std::format_error&) {
    return pattern;
  }
}

}  // namespace qi::ui
