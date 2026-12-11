// A TLS callback in this test executable. The loader runs TLS callbacks for DLL_THREAD_ATTACH
// with the loader lock held (assumed; ShutdownTest.JoinExpiryWithTheLoaderLockHeldEndsTheProcess
// fails without it), so a thread parked in one holds the lock.

#include "loader_lock_fixture.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <expected>
#include <initializer_list>
#include <optional>
#include <utility>

namespace qi::workers::test_util {
namespace {

struct Armed {
  std::atomic<bool> armed{false};
  const LockHold* park = nullptr;
};

[[nodiscard]] Armed& TheArmed() noexcept {
  static Armed armed;
  return armed;
}

void NTAPI ParkOnAttach(PVOID /*module*/, DWORD reason, PVOID /*reserved*/) {
  Armed& armed = TheArmed();
  if (reason != DLL_THREAD_ATTACH || !armed.armed.exchange(false)) {
    return;
  }
  const LockHold& park = *armed.park;
  park.holding.Set();
  try {
    if (!park.release.WaitFor(park.hold)) {
      park.timed_out.Set();
    }
  } catch (...) {
    park.timed_out.Set();  // A failed wait ends the hold, as a timeout does.
  }
}

}  // namespace

Result<LockHold> LockHold::Create(std::optional<std::chrono::milliseconds> hold) {
  Result<native::KernelEvent> holding = native::KernelEvent::Create();
  Result<native::KernelEvent> release = native::KernelEvent::Create();
  Result<native::KernelEvent> timed_out = native::KernelEvent::Create();
  for (const Result<native::KernelEvent>* event : {&holding, &release, &timed_out}) {
    if (!*event) {
      return std::unexpected(event->error());
    }
  }
  return LockHold{.holding = std::move(*holding),
                  .release = std::move(*release),
                  .timed_out = std::move(*timed_out),
                  .hold = hold};
}

void ParkNextThreadStart(const LockHold& park) {
  Armed& armed = TheArmed();
  armed.park = &park;
  armed.armed.store(true);
}

void DisarmThreadStartPark() noexcept { TheArmed().armed.store(false); }

}  // namespace qi::workers::test_util

// The CRT calls every callback placed between .CRT$XLA and .CRT$XLZ; /INCLUDE keeps the TLS
// directory and this entry in the image.
#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:qi_test_park_on_attach")
#pragma section(".CRT$XLB", long, read)
extern "C" __declspec(allocate(".CRT$XLB")) const PIMAGE_TLS_CALLBACK qi_test_park_on_attach =
    qi::workers::test_util::ParkOnAttach;
