#include "module_checks.h"

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/enrich/file_facts.h"
#include "qi/services/operation.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {
namespace {

using Facts = std::shared_ptr<const enrich::FileFacts>;

// The answers to a run of requests, shared with their `done`, which can outlive the waiting search.
class Answers {
 public:
  // The `done` of one more request, whose answer is number `index`. Its destruction counts as the
  // end of the request.
  [[nodiscard]] static enrich::FileFactsDone Expect(const std::shared_ptr<Answers>& answers,
                                                    std::size_t index) {
    {
      const std::scoped_lock lock(answers->mutex_);
      answers->facts_.resize(std::max(answers->facts_.size(), index + 1));
      ++answers->open_;
    }
    return
        [index, slot = std::shared_ptr<Answers>(answers.get(), [answers, index](Answers* /*same*/) {
                  answers->End(index);
                })](const enrich::FileFactsResult& facts) { slot->Set(index, facts); };
  }

  // Waits for every answer, or the first request that ends without one. Such a request fails the
  // search with its error. One that was dropped has none: the search was canceled, or the shutdown
  // has begun, which drops requests before it requests `stop`.
  [[nodiscard]] Result<std::vector<Facts>> Wait(const std::stop_token& stop) {
    std::unique_lock lock(mutex_);
    static_cast<void>(ended_.wait(lock, stop, [this] { return open_ == 0 || unanswered_; }));
    if (error_ && !stop.stop_requested()) {
      return std::unexpected(*error_);
    }
    if (unanswered_ || stop.stop_requested()) {
      return std::unexpected(Error::Win32(kErrorCancelled, L"module checks canceled"));
    }
    return std::exchange(facts_, {});
  }

 private:
  void Set(std::size_t index, const enrich::FileFactsResult& facts) {
    const std::scoped_lock lock(mutex_);
    if (facts) {
      facts_.at(index) = *facts;
    } else if (!error_) {
      error_ = facts.error();
    }
  }
  void End(std::size_t index) {
    {
      const std::scoped_lock lock(mutex_);
      --open_;
      unanswered_ = unanswered_ || !facts_.at(index);
    }
    ended_.notify_one();
  }

  std::mutex mutex_;  // Guards the members below.
  std::condition_variable_any ended_;
  std::vector<Facts> facts_;
  std::size_t open_ = 0;
  bool unanswered_ = false;
  std::optional<Error> error_;
};

[[nodiscard]] bool Verified(const FoundModule& module) {
  return module.facts && module.facts->signature &&
         module.facts->signature->verdict == enrich::Verdict::kVerified;
}

}  // namespace

std::wstring CheckedPath(const snapshot::ModuleRow& row) {
  constexpr std::wstring_view kPrefix = L"\\\\?\\";  // Keeps a name as it is, a last dot too.
  if (!row.nt_path.empty()) {
    return std::wstring(kPrefix).append(L"GLOBALROOT").append(row.nt_path);
  }
  const std::wstring& loaded = row.loader_path;
  return loaded.substr(0, 3).ends_with(L":\\") ? std::wstring(kPrefix).append(loaded) : loaded;
}

Result<void> CheckModules(enrich::Enricher& enricher, const ModuleCheck& check,
                          std::vector<FoundModule>& rows, const std::stop_token& stop) {
  const auto answers = std::make_shared<Answers>();
  // The answer of each path, compared exactly: a folder can tell names apart by case.
  std::map<std::wstring, std::size_t> files;
  std::vector<std::optional<std::size_t>> answer_of;  // Of each row; nullopt without a file.
  std::vector<std::uint64_t> requests;
  answer_of.reserve(rows.size());
  for (const FoundModule& row : rows) {
    const std::wstring path = CheckedPath(row.row);
    if (path.empty()) {
      answer_of.emplace_back();
      continue;
    }
    const auto [file, added] = files.try_emplace(path, files.size());
    answer_of.emplace_back(file->second);
    if (added) {
      requests.push_back(enricher.Request({.path = path,
                                           .signature = true,
                                           .version = true,
                                           .mode = check.revocation,
                                           .priority = workers::Priority::kNormal},
                                          Answers::Expect(answers, file->second)));
    }
  }
  const Result<std::vector<Facts>> facts = answers->Wait(stop);
  if (!facts) {
    for (const std::uint64_t request : requests) {
      enricher.Drop(request);
    }
    return std::unexpected(facts.error());
  }
  for (std::size_t i = 0; i < rows.size(); ++i) {
    if (const std::optional<std::size_t> answer = answer_of.at(i)) {
      rows.at(i).facts = facts->at(*answer);
    }
  }
  if (check.unverified_only) {
    std::erase_if(rows, &Verified);
  }
  return {};
}

}  // namespace qi::services::detail
