// Planted: a snapshot source starts its own thread. The Semgrep rule threads-through-workers
// reports it; check-planted.ps1 scans a copy laid out as src/snapshot.

#include <thread>

namespace qi::planted {

void Refresh() {
  std::thread worker([] {});
  worker.join();
}

}  // namespace qi::planted
