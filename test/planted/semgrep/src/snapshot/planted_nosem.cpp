// Planted: a banned call with a Semgrep suppression comment. The gate scans with suppression
// comments disabled, so threads-through-workers still fires, and nolint-only-in-resource-ids
// fires on the comment. Line 8 is the only text either rule matches.

#include <thread>

void PlantedNosem() {
  std::thread worker([] {});  // nosemgrep
  worker.join();
}
