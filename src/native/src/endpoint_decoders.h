#pragma once

#include <cstddef>
#include <span>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/endpoints.h"

namespace qi::native::detail {

// The bytes before a table's first row (the row count, padded to the row alignment), and one row.
[[nodiscard]] std::size_t EndpointTableHeader(EndpointFamily family) noexcept;
[[nodiscard]] std::size_t EndpointRowSize(EndpointFamily family) noexcept;

// The rows of one table reply. Bytes past the last row are ignored. Fails with ERROR_INVALID_DATA
// when the reply is shorter than its header, or its row count passes its end.
[[nodiscard]] Result<std::vector<EndpointEntry>> DecodeEndpointTable(
    EndpointFamily family, std::span<const std::byte> reply);

}  // namespace qi::native::detail
