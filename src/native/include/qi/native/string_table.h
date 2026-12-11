#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "qi/common/expected.h"

namespace qi::native {

// Entry `index` (0 to 15) of an RT_STRING resource block. The block holds 16 entries, each a
// little-endian UTF-16 code-unit count followed by that many code units. Returns nullopt for an
// empty entry, an index above 15, or a block that ends inside an entry it must read or skip.
[[nodiscard]] std::optional<std::wstring> ParseStringBlock(std::span<const std::byte> block,
                                                           std::size_t index);

// String `id` from the running executable's English (United States) string table, read with
// kernel32 calls only (LoadStringW imports user32). Fails with the Win32 error of the resource
// lookup (ERROR_RESOURCE_TYPE_NOT_FOUND without a string table, ERROR_RESOURCE_NAME_NOT_FOUND
// without the id's block), ERROR_RESOURCE_DATA_NOT_FOUND for an empty resource, or
// ERROR_RESOURCE_NAME_NOT_FOUND for an empty entry or a malformed block.
[[nodiscard]] Result<std::wstring> LoadResourceString(std::uint16_t id);

}  // namespace qi::native
