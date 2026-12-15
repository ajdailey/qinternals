#include "format_text.h"

#include <cstdint>
#include <expected>
#include <string>
#include <utility>

#include "qi/native/string_table.h"

namespace qi::cli::detail {

Result<void> LoadText(std::uint16_t id, std::wstring& into) {
  Result<std::wstring> text = native::LoadResourceString(id);
  if (!text) {
    return std::unexpected(text.error());
  }
  into = *std::move(text);
  return {};
}

}  // namespace qi::cli::detail
