#include "file_answers.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <utility>
#include <vector>

#include "qi/services/operation.h"

namespace qi::services::detail {

enrich::FileFactsDone FileAnswers::Expect(const std::shared_ptr<FileAnswers>& answers,
                                          std::size_t index) {
  {
    const std::scoped_lock lock(answers->mutex_);
    answers->facts_.resize(std::max(answers->facts_.size(), index + 1));
    ++answers->open_;
  }
  return [index, slot = std::shared_ptr<FileAnswers>(
                     answers.get(), [answers, index](FileAnswers* /*same*/) {
                       answers->End(index);
                     })](const enrich::FileFactsResult& facts) { slot->Set(index, facts); };
}

Result<std::vector<FactsPointer>> FileAnswers::Wait(
    const std::function<void(const ModuleCheckProgress&)>& progress, const std::stop_token& stop) {
  std::unique_lock lock(mutex_);
  std::optional<ModuleCheckProgress> reported;
  const auto ended = [this] { return open_ == 0 || unanswered_; };
  while (!ended() && !stop.stop_requested()) {
    const ModuleCheckProgress count{.checked = facts_.size() - open_, .files = facts_.size()};
    if (progress && count != reported) {
      reported = count;
      lock.unlock();
      progress(count);
      lock.lock();
    }
    static_cast<void>(ended_.wait_for(lock, stop, kCheckProgressInterval, ended));
  }
  if (error_ && !stop.stop_requested()) {
    return std::unexpected(*error_);
  }
  if (unanswered_ || stop.stop_requested()) {
    return std::unexpected(Error::Win32(kErrorCancelled, L"file checks canceled"));
  }
  return std::exchange(facts_, {});
}

void FileAnswers::Set(std::size_t index, const enrich::FileFactsResult& facts) {
  const std::scoped_lock lock(mutex_);
  if (facts) {
    facts_.at(index) = *facts;
  } else if (!error_) {
    error_ = facts.error();
  }
}

void FileAnswers::End(std::size_t index) {
  {
    const std::scoped_lock lock(mutex_);
    --open_;
    unanswered_ = unanswered_ || !facts_.at(index);
  }
  ended_.notify_one();
}

}  // namespace qi::services::detail
