#pragma once

#include <memory>
#include <stop_token>

#include "qi/capture/capture_sessions.h"
#include "qi/capture/key_block_names.h"
#include "qi/etw/rundown_session.h"
#include "qi/etw/session.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::capture::detail {

// The spec of QInternals-keys-<pid>-<create time>: the system logger with the registry flag.
[[nodiscard]] etw::SessionSpec KeyRundownSpec();

// The control block names of the keys in use: Windows lists them at the stop of a registry session.
// The capture's own session gives its list too late, at the capture's end.
class KeyRundown {
 public:
  // `backend` is the capture's.
  KeyRundown(workers::Workers& workers, LogSink& log, std::shared_ptr<CaptureBackend> backend);

  // Starts the session and stops it at once. No names, and why, when the run failed or was stopped,
  // or an event was lost. Blocks for the stop, 0.2 to 1.3 s: call it from a worker, one at a time.
  [[nodiscard]] KeyBlockNames Read(const std::stop_token& stop);

 private:
  std::shared_ptr<CaptureBackend> backend_;
  etw::RundownSession session_;
};

}  // namespace qi::capture::detail
