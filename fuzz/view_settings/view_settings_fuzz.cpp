// The choices the Processes and the Network tab keep in qinternals.conf: any file that parses gives
// choices within their limits, which written to a file and read back are the same.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <vector>

#include "network_view_setting.h"
#include "processes_view_setting.h"
#include "qi/services/network_choices.h"
#include "qi/services/settings_service.h"
#include "qi/settings/settings.h"
#include "qi/settings/settings_file.h"
#include "qi/snapshot/column_choice.h"
#include "qi/snapshot/column_layout.h"

namespace qi::services::fuzz {
namespace {

using settings::Settings;

template <typename Columns>
[[nodiscard]] bool Fits(const Columns& columns, std::size_t most) {
  return !columns.empty() && columns.size() <= most &&
         std::ranges::all_of(columns, [](const auto& shown) {
           return shown.width >= snapshot::kNarrowestColumn &&
                  shown.width <= snapshot::kWidestColumn;
         });
}

// `settings` through the bytes of a file.
[[nodiscard]] Settings ThroughAFile(const Settings& settings) {
  const auto bytes = settings::SerializeSettings(settings.values());
  const auto values = bytes ? settings::ParseSettings(*bytes) : settings::ParseSettings({});
  if (!bytes || !values) {
    std::abort();
  }
  return Settings(*values);
}

}  // namespace

int ViewSettingsOneInput(const std::uint8_t* data, std::size_t size) {
  const auto values = settings::ParseSettings(std::as_bytes(std::span(data, size)));
  if (!values) {
    return 0;
  }
  const Settings settings(*values);
  const ProcessesViewChoice processes = detail::ProcessesViewOf(settings);
  if (!Fits(processes.columns.columns(), snapshot::kProcessColumnCount) ||
      processes.column_sets.size() > snapshot::kMostColumnSets ||
      !std::ranges::all_of(processes.column_sets, [](const snapshot::NamedColumns& set) {
        return !set.name.empty() && set.name.size() <= snapshot::kLongestSetName &&
               Fits(set.columns.columns(), snapshot::kProcessColumnCount);
      })) {
    std::abort();
  }
  const NetworkViewChoice network = detail::NetworkViewOf(settings);
  if (!Fits(network.columns.columns(), snapshot::kNetworkColumnCount)) {
    std::abort();
  }
  const Settings written = ThroughAFile(detail::WithResolve(
      detail::WithNetworkColumns(detail::WithProcessesView(Settings(), processes), network.columns,
                                 network.order),
      network.resolve));
  if (detail::ProcessesViewOf(written) != processes || detail::NetworkViewOf(written) != network) {
    std::abort();
  }
  return 0;
}

}  // namespace qi::services::fuzz

// The unit test compiles this file with QI_FUZZ_REPLAY and calls ViewSettingsOneInput.
#ifndef QI_FUZZ_REPLAY
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  return qi::services::fuzz::ViewSettingsOneInput(data, size);
}
#endif
