#pragma once

#include <memory>

#include "helper_process.h"
#include "qi/common/expected.h"
#include "qi/native/symbol_helper.h"

namespace qi::native {

// The SymbolHelper over `process`: SymbolHelper::Start with a real helper, a test with a child that
// answers wrong.
[[nodiscard]] Result<std::unique_ptr<SymbolHelper>> MakeSymbolHelper(HelperProcess process);

}  // namespace qi::native
