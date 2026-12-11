#pragma once

#include <expected>

#include "qi/common/error.h"

namespace qi {

// The return type of an operation whose failure the caller is expected to handle.
template <typename T>
using Result = std::expected<T, Error>;

}  // namespace qi
