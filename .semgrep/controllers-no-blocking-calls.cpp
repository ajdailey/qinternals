// ruleid: controllers-no-blocking-calls
#include "qi/native/processes.h"
// ruleid: controllers-no-blocking-calls
#include <qi/native/threads.h>
// ok: controllers-no-blocking-calls
#include "qi/native/values.h"
// ok: controllers-no-blocking-calls
#include "qi/workers/workers.h"

// ruleid: controllers-no-blocking-calls
using namespace qi::native;
// ruleid: controllers-no-blocking-calls
namespace nt = ::qi::native;

void Bad(qi::workers::Workers& workers, qi::workers::Workers* pointer) {
  // ruleid: controllers-no-blocking-calls
  auto list = native::QuerySystemProcesses();
  // ruleid: controllers-no-blocking-calls
  auto name = qi::native::AccountNameOfSid(sid);
  // ruleid: controllers-no-blocking-calls
  auto handle = native::ProcessHandle::Open(pid, access);
  // ruleid: controllers-no-blocking-calls
  workers.Shutdown(qi::workers::Trigger::kWindowClose);
  // ruleid: controllers-no-blocking-calls
  pointer->Shutdown(trigger);
  // ruleid: controllers-no-blocking-calls
  auto& worker = workers.Terminable(L"names");
  // ruleid: controllers-no-blocking-calls
  auto owned = std::make_unique<qi::workers::Workers>(config, log);
  // ruleid: controllers-no-blocking-calls
  std::optional<workers::Workers> held;
  // ruleid: controllers-no-blocking-calls
  /* // */ native::QuerySystemTimes();
  // ruleid: controllers-no-blocking-calls
  workers.Shutdown(  // Window close.
      qi::workers::Trigger::kWindowClose);
  // ruleid: controllers-no-blocking-calls
  pointer->Shutdown(
      // The trigger.
      trigger);
  // ruleid: controllers-no-blocking-calls
  qi::workers::ConsoleDispatcher dispatcher;
  // ruleid: controllers-no-blocking-calls
  auto by_value = qi::workers::Workers(config, log);
  // ruleid: controllers-no-blocking-calls
  auto* raw = new Workers(config, log);
  // ruleid: controllers-no-blocking-calls
  std::optional<const Workers> constant;
}

// ruleid: controllers-no-blocking-calls
using OwnedWorkers = qi::workers::Workers;

class Owner {
  // ruleid: controllers-no-blocking-calls
  workers::Workers workers_;
};

// ruleid: controllers-no-blocking-calls
namespace qi::native {
void Reopened() { static_cast<void>(QuerySystemProcesses()); }
}  // namespace qi::native

namespace qi {
// ruleid: controllers-no-blocking-calls
namespace native {
void Nested() { static_cast<void>(QuerySystemTimes()); }
}  // namespace native
}  // namespace qi

void Good(const qi::native::IoCounters& io, qi::workers::Workers& workers) {
  // ok: controllers-no-blocking-calls
  native::SystemTimes times;
  // ok: controllers-no-blocking-calls
  std::optional<native::UserSid> sid;
  // ok: controllers-no-blocking-calls
  const native::ProcessorCounters counters{};
  // ok: controllers-no-blocking-calls
  native::PerformanceCounters memory;
  // ok: controllers-no-blocking-calls
  controller.Stop();
  // ok: controllers-no-blocking-calls
  std::unique_ptr<WorkersView> view;
  // ok: controllers-no-blocking-calls
  const qi::workers::Workers& borrowed = workers;
  // native::QuerySystemProcesses() in a comment.
  int x = 0;  // workers.Shutdown(trigger) in a trailing comment.
}
