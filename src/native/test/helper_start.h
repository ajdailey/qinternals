// How the tests start a real symbol helper process.

#pragma once

#include <cstddef>

#include "helper_process.h"
#include "qi/native/symbol_helper.h"
#include "symbol_helper_mode.h"

namespace qi::native {

inline constexpr std::size_t kTestPipeBytes = 65536;

[[nodiscard]] inline HelperStart RealHelper() {
  return {.arguments = kSymbolHelperArgument,
          .most_memory = SymbolHelper::kMostMemory,
          .request_pipe = kTestPipeBytes,
          .reply_pipe = kTestPipeBytes};
}

}  // namespace qi::native
