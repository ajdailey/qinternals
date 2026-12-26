#pragma once

#include <cstddef>

namespace qi::native::testing {

// The memory of this process that is in physical memory now; 0 when Windows does not tell.
[[nodiscard]] std::size_t WorkingSetBytes() noexcept;

}  // namespace qi::native::testing
