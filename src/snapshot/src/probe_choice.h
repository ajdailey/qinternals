#pragma once

#include <string_view>

#include "qi/common/error.h"

namespace qi::snapshot::detail {

// ERROR_NOT_SUPPORTED: "<what>: unavailable on this Windows build: <reason>".
[[nodiscard]] Error Unavailable(std::wstring_view what, std::wstring_view reason);

}  // namespace qi::snapshot::detail
