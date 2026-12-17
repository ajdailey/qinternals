#pragma once

#include <memory>
#include <optional>
#include <stop_token>

#include "qi/common/expected.h"
#include "qi/enrich/enricher.h"
#include "qi/paths/path_map.h"
#include "qi/query/regex.h"
#include "qi/services/module_service.h"
#include "qi/snapshot/module_snapshotter.h"

namespace qi::services::detail {

// What the search tasks share with the service; held by shared_ptr so a queued task keeps it.
// Building it blocks (the path map, the case table).
struct ModuleSearchSources {
  ModuleSearchSources(snapshot::ModuleSources system, std::unique_ptr<paths::DeviceSource> devices,
                      std::unique_ptr<enrich::Enricher> files);

  snapshot::ModuleSnapshotter snapshotter;
  paths::PathMap paths;
  std::shared_ptr<const query::CaseTable> fold;
  std::unique_ptr<enrich::Enricher> enricher;
};

// One ModuleService::Search, run on an I/O worker. No process handle stays open after it.
[[nodiscard]] Result<ModuleSearchResult> RunModuleSearch(ModuleSearchSources& sources,
                                                         const ModuleQuery& query,
                                                         const std::optional<ModuleOrder>& order,
                                                         const std::stop_token& stop);

}  // namespace qi::services::detail
