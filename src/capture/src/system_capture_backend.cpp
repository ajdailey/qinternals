#include <memory>
#include <stop_token>
#include <utility>

#include "qi/capture/capture_sessions.h"
#include "qi/capture/open_objects.h"
#include "qi/common/expected.h"
#include "qi/etw/schema_cache.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/native/etw_calls.h"
#include "qi/native/processes.h"

namespace qi::capture {
namespace {

class SystemCaptureBackend final : public CaptureBackend {
 public:
  explicit SystemCaptureBackend(std::unique_ptr<OpenObjectSource> open_objects)
      : sessions_(etw::MakeSystemSessionBackend()), open_objects_(std::move(open_objects)) {}

  bool Elevated() override { return sessions_->Elevated(); }
  Result<std::unique_ptr<etw::TraceSession>> Start(const etw::SessionSpec& spec) override {
    return sessions_->Start(spec);
  }
  Result<void> StopByName(const etw::SessionSpec& spec) override {
    return sessions_->StopByName(spec);
  }
  OpenObjects ReadOpenObjects(const std::stop_token& stop) override {
    OpenObjects open = open_objects_->ReadFiles(stop);
    if (const Result<native::SystemProcessList> running = native::QuerySystemProcesses()) {
      for (const native::SystemProcessRecord& process : running->records) {
        open.processes.push_back({.key = {.pid = process.pid, .create_time = process.create_time},
                                  .parent_pid = process.parent_pid,
                                  .name = process.name});
      }
    }
    return open;
  }
  OpenKeys ReadOpenKeys(const std::stop_token& stop) override {
    return open_objects_->ReadKeys(stop);
  }
  etw::LayoutLookup Layouts() override { return native::QueryEventLayout; }

 private:
  std::unique_ptr<etw::SessionBackend> sessions_;
  std::unique_ptr<OpenObjectSource> open_objects_;
};

}  // namespace

std::unique_ptr<CaptureBackend> MakeSystemCaptureBackend(
    std::unique_ptr<OpenObjectSource> open_objects) {
  return std::make_unique<SystemCaptureBackend>(std::move(open_objects));
}

}  // namespace qi::capture
