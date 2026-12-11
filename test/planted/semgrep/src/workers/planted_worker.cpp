// Planted: a thread started inside src\workers. threads-through-workers must stay silent here
// (its directory exclude).

#include <thread>

void PlantedWorker() {
  std::thread worker([] {});
  worker.join();
}
