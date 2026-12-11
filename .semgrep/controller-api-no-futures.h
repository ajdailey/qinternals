// ruleid: controller-api-no-futures
#include <future>
#include <memory>

class ProcessesService {
 public:
  // ruleid: controller-api-no-futures
  std::future<Snapshot> Refresh();
  // ruleid: controller-api-no-futures
  std::shared_future<Snapshot> Latest();
  // ruleid: controller-api-no-futures
  /* // */ std::future<Snapshot> Pending();
  // ok: controller-api-no-futures
  void Refresh(Generation generation, std::function<void(Snapshot)> done);
  // ok: controller-api-no-futures
  // A comment may name std::future.
};
