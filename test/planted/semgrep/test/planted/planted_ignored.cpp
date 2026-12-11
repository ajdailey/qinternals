// Planted: a file under a .semgrepignore directory. It must not be scanned at all.

#include <thread>

void PlantedIgnored() {
  std::thread worker([] {});
  worker.join();
}
