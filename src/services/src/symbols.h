#pragma once

#include <memory>

#include "qi/services/shell_services.h"
#include "qi/services/symbol_service.h"
#include "shared_settings.h"

namespace qi::services::detail {

// The SymbolService over `context`'s downloader and engine, which may be null, saving through
// `shared`.
[[nodiscard]] std::unique_ptr<SymbolService> MakeSymbolService(
    const ShellContext& context, std::shared_ptr<SharedSettings> shared);

}  // namespace qi::services::detail
