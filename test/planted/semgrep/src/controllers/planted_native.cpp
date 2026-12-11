// Planted: a controller source includes a native query header, calls a blocking query and
// Workers::Shutdown, holds, aliases and constructs a Workers, holds a ConsoleDispatcher, and
// reopens native. controllers-no-blocking-calls fires on lines 6, 11, 12, 17, 18, 21, 25, 28 and
// 29, not on the value-only header.

#include "qi/native/processes.h"
#include "qi/native/values.h"
#include "qi/workers/workers.h"

void PlantedNative(qi::workers::Workers& workers, qi::native::IoCounters& io) {
  static_cast<void>(qi::native::QuerySystemProcesses());
  workers.Shutdown(  // Window close.
      qi::workers::Trigger::kWindowClose);
}

struct PlantedOwner {
  qi::workers::Workers workers;
  qi::workers::ConsoleDispatcher dispatcher;
};

namespace qi::native {
void PlantedReopened() { static_cast<void>(QuerySystemTimes()); }
}  // namespace qi::native

using PlantedWorkers = qi::workers::Workers;

void PlantedOwned(const qi::workers::Config& config, qi::LogSink& log) {
  auto owned = qi::workers::Workers(config, log);
  std::optional<const qi::workers::Workers> held;
}
