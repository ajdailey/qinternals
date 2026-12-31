#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <stop_token>
#include <string>

#include "qi/common/expected.h"
#include "qi/services/launcher.h"

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::services::detail {

// Launcher::Open and ShowInFolder, each call on a thread of its own, qi-launch, that the shutdown
// can leave behind: a shell or a server that does not answer holds it. At most one such thread is
// alive for the object and its copies, one of which each service has; while it runs, another call
// fails at once with ERROR_BUSY. Each member blocks until the answer, or until `stop` is requested
// (ERROR_CANCELLED): use it on a Dedicated thread, never a pool's, which would lack that thread for
// other work.
class LaunchCalls {
 public:
  LaunchCalls(workers::Workers& workers, std::shared_ptr<Launcher> launcher);

  [[nodiscard]] Result<void> Open(const std::wstring& target, const std::stop_token& stop) const;
  [[nodiscard]] Result<void> ShowInFolder(const std::wstring& path,
                                          const std::stop_token& stop) const;

 private:
  [[nodiscard]] Result<void> Make(std::function<Result<void>(Launcher&)> call,
                                  const std::stop_token& stop) const;

  workers::Workers* workers_;
  std::shared_ptr<Launcher> launcher_;
  std::shared_ptr<std::atomic<bool>> running_ = std::make_shared<std::atomic<bool>>(false);
};

}  // namespace qi::services::detail
