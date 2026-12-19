#pragma once

#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_facts.h"
#include "qi/services/module_service.h"

namespace qi::services::detail {

using FactsPointer = std::shared_ptr<const enrich::FileFacts>;

// The answers to a run of Enricher requests that one task waits for, shared with their `done`,
// which can outlive the waiting task.
class FileAnswers {
 public:
  // The `done` of one more request, whose answer is number `index`. Its destruction counts as the
  // end of the request.
  [[nodiscard]] static enrich::FileFactsDone Expect(const std::shared_ptr<FileAnswers>& answers,
                                                    std::size_t index);

  // Waits for every answer, or the first request that ends without one. Such a request fails the
  // task with its error. One that was dropped has none: the task was canceled, or the shutdown has
  // begun, which drops requests before it requests `stop`. `progress`, which may be empty, gets
  // the count at once and, when it changed, once per kCheckProgressInterval, with no lock held.
  [[nodiscard]] Result<std::vector<FactsPointer>> Wait(
      const std::function<void(const ModuleCheckProgress&)>& progress, const std::stop_token& stop);

 private:
  void Set(std::size_t index, const enrich::FileFactsResult& facts);
  void End(std::size_t index);

  std::mutex mutex_;  // Guards the members below.
  std::condition_variable_any ended_;
  std::vector<FactsPointer> facts_;
  std::size_t open_ = 0;
  bool unanswered_ = false;
  std::optional<Error> error_;
};

}  // namespace qi::services::detail
