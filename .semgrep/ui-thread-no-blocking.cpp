// ruleid: ui-thread-no-blocking
#include <filesystem>
// ruleid: ui-thread-no-blocking
#include <fstream>
// ruleid: ui-thread-no-blocking
#include <latch>
#include <memory>
// ruleid: ui-thread-no-blocking
#include "qi/native/signatures.h"
// ok: ui-thread-no-blocking
#include "qi/enrich/file_facts.h"

void Bad() {
  // ruleid: ui-thread-no-blocking
  worker.join();
  // ruleid: ui-thread-no-blocking
  condition.wait(lock);
  // ruleid: ui-thread-no-blocking
  flag.wait(false);
  // ruleid: ui-thread-no-blocking
  done.wait_for(lock, timeout);
  // ruleid: ui-thread-no-blocking
  result.wait();
  // ruleid: ui-thread-no-blocking
  pending->wait_until(deadline);
  // ruleid: ui-thread-no-blocking
  std::future<int> result = Start();
  // ruleid: ui-thread-no-blocking
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  // ruleid: ui-thread-no-blocking
  sleep_for(10ms);
  // ruleid: ui-thread-no-blocking
  this_thread::sleep_until(deadline);
  // ruleid: ui-thread-no-blocking
  latch.arrive_and_wait();
  // ruleid: ui-thread-no-blocking
  semaphore.acquire();
  // ruleid: ui-thread-no-blocking
  semaphore.try_acquire_for(timeout);
  // ruleid: ui-thread-no-blocking
  slots->try_acquire_until(deadline);
  // ruleid: ui-thread-no-blocking
  /* // */ worker.join();
  // ruleid: ui-thread-no-blocking
  std::condition_variable changed;
  // ruleid: ui-thread-no-blocking
  const bool exists = std::filesystem::exists(path);
  // ruleid: ui-thread-no-blocking
  std::ifstream in(path);
  DWORD index = 0;
  // ruleid: ui-thread-no-blocking
  CoWaitForMultipleHandles(0, INFINITE, 1, &event, &index);
  // ruleid: ui-thread-no-blocking
  CoWaitForMultipleObjects(0, INFINITE, 1, &event, &index);
  // ruleid: ui-thread-no-blocking
  auto facts = qi::native::ReadSignature(file, mode);
  // ruleid: ui-thread-no-blocking
  const auto url = L"http://example.invalid"; worker.join();
  // ruleid: ui-thread-no-blocking
  Run([ready = latch->wait(lock)] { Use(ready); });
  // ruleid: ui-thread-no-blocking
  Run([&] { return worker.joinable() && (worker.join(), true); });
  // ruleid: ui-thread-no-blocking
  const Result held(slots.acquire());
}

void Good(ProcessesService& service) {
  // ok: ui-thread-no-blocking
  service.Refresh(generation);
  // ok: ui-thread-no-blocking
  const auto names = Join(parts);
  // ok: ui-thread-no-blocking
  const auto text = parts.join(L", ");
  // ok: ui-thread-no-blocking
  const bool acquired = semaphore.try_acquire();
  // ok: ui-thread-no-blocking
  Refresh();  // a trailing comment may name worker.join() and sleep_for(1ms).
  // ok: ui-thread-no-blocking
  // A comment may name std::filesystem and worker.join().
}

// ruleid: ui-thread-no-blocking
#define QI_MOCK_JOIN(worker) (worker).join()

// ruleid: ui-thread-no-blocking
Mock::Mock(State& state) : ready_(state.changed.wait_for(state.lock, kBound)) {}
