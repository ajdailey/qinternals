#include "qi/services/file_facts_service.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <utility>
#include <vector>

#include "delivering_task.h"
#include "delivery.h"
#include "file_answers.h"
#include "module_checks.h"
#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/verdict.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using detail::DeliveringTask;
using detail::TicketOf;

constexpr std::uint32_t kErrorNotSupported = 50;  // ERROR_NOT_SUPPORTED: a file on a share.

// The facts for a check that could not be made.
[[nodiscard]] FileFactsPointer Failed(const FileWants& wants, const Error& error) {
  enrich::FileFacts facts;
  facts.file = std::unexpected(error);
  if (wants.signature) {
    facts.signature = enrich::Signature{
        .verdict = enrich::Verdict::kUnreadable, .mode = wants.mode, .error = error.ToString()};
  }
  if (wants.version) {
    facts.version = std::unexpected(error);
  }
  if (wants.packed) {
    facts.packed = std::unexpected(error);
  }
  return std::make_shared<const enrich::FileFacts>(std::move(facts));
}

// Whether a fact that is a value or an error stays so: a share stays one.
template <typename T>
[[nodiscard]] bool Lasts(const std::optional<Result<T>>& fact) {
  return !fact || *fact || fact->error().code() == kErrorNotSupported;
}
[[nodiscard]] bool Lasts(const enrich::FileFacts& facts) {
  const bool signature = !facts.signature || enrich::CanKeep(*facts.signature) ||
                         facts.signature->verdict == enrich::Verdict::kNotChecked;
  return signature && Lasts(facts.version) && Lasts(facts.packed);
}

// What a feed shares with the requests' `done` and the timer's task, which can outlive it.
// `deliver` runs, and ends, on the controller thread.
class FeedState : public std::enable_shared_from_this<FeedState> {
 public:
  FeedState(workers::Workers& workers, workers::Dispatcher& dispatcher,
            FileFactsService::Answers deliver)
      : workers_(&workers), dispatcher_(&dispatcher), deliver_(std::move(deliver)) {}

  // One more request is open; the first starts the timer.
  void Open() {
    const std::scoped_lock lock(mutex_);
    if (!ticking_) {
      timer_ = workers_->Every(kFactsInterval, workers::Pool::kCpu, L"file facts updates",
                               [state = weak_from_this()](const std::stop_token& /*stop*/) {
                                 if (const std::shared_ptr<FeedState> alive = state.lock()) {
                                   alive->Tick();
                                 }
                               });
      ticking_ = true;
    }
    ++open_;
  }
  void Add(FileAnswer answer) {
    const std::scoped_lock lock(mutex_);
    ready_.push_back(std::move(answer));
  }
  void End() {
    const std::scoped_lock lock(mutex_);
    --open_;
  }
  // Delivers what is ready now, without the timer.
  void Flush() { Tick(); }
  // Controller thread: the Enricher's id of each request without an answer.
  [[nodiscard]] std::map<std::uint64_t, std::uint64_t>& requests() noexcept { return requests_; }
  // The feed ends: no answer is delivered from here on.
  void Close() {
    deliver_ = nullptr;
    const std::scoped_lock lock(mutex_);
    timer_.Cancel();
    ticking_ = true;  // Nothing starts it again.
  }

 private:
  void Tick() {
    std::vector<FileAnswer> answers;
    {
      const std::scoped_lock lock(mutex_);
      if (ready_.empty()) {
        if (open_ == 0 && ticking_) {
          timer_.Cancel();
          ticking_ = false;
        }
        return;
      }
      answers = std::exchange(ready_, {});
    }
    dispatcher_->Post(L"file facts answers",
                      [state = shared_from_this(), answers = std::move(answers)] {
                        for (const FileAnswer& answer : answers) {
                          state->requests_.erase(answer.request);
                        }
                        if (state->deliver_) {
                          state->deliver_(answers);
                        }
                      });
  }

  workers::Workers* workers_;
  workers::Dispatcher* dispatcher_;
  FileFactsService::Answers deliver_;
  std::map<std::uint64_t, std::uint64_t> requests_;

  std::mutex mutex_;  // Guards the members below.
  workers::TimerHandle timer_;
  bool ticking_ = false;
  std::size_t open_ = 0;
  std::vector<FileAnswer> ready_;
};

// Ends one open request on every path of its `done`.
class OpenRequest {
 public:
  explicit OpenRequest(std::shared_ptr<FeedState> state) : state_(std::move(state)) {
    state_->Open();
  }
  OpenRequest(const OpenRequest&) = delete;
  OpenRequest& operator=(const OpenRequest&) = delete;
  OpenRequest(OpenRequest&&) noexcept = default;
  OpenRequest& operator=(OpenRequest&&) = delete;
  ~OpenRequest() {
    if (state_) {
      state_->End();
    }
  }

  void Answer(FileAnswer answer) const { state_->Add(std::move(answer)); }

 private:
  std::shared_ptr<FeedState> state_;
};

class EnricherFeed final : public FileFactsFeed {
 public:
  EnricherFeed(enrich::Enricher& enricher, std::shared_ptr<FeedState> state)
      : enricher_(&enricher), state_(std::move(state)) {}
  EnricherFeed(const EnricherFeed&) = delete;
  EnricherFeed& operator=(const EnricherFeed&) = delete;
  EnricherFeed(EnricherFeed&&) = delete;
  EnricherFeed& operator=(EnricherFeed&&) = delete;
  ~EnricherFeed() override {
    state_->Close();
    for (const auto& [id, request] : state_->requests()) {
      enricher_->Drop(request);
    }
  }

  void Request(std::uint64_t id, const CheckedFile& file, const FileWants& wants) override {
    try {
      const std::uint64_t request = enricher_->Request(
          {.file = detail::TargetOf(file),
           .signature = wants.signature,
           .version = wants.version,
           .packed = wants.packed,
           .mode = wants.mode,
           .priority = workers::Priority::kLazy},
          [id, wants, open = OpenRequest(state_)](const enrich::FileFactsResult& facts) {
            open.Answer(facts
                            ? FileAnswer{.request = id, .facts = *facts, .lasting = Lasts(**facts)}
                            : FileAnswer{.request = id,
                                         .facts = Failed(wants, facts.error()),
                                         .lasting = false});
          });
      state_->requests().emplace(id, request);
    } catch (...) {
      // No thread for the check, and none to be had: an answer like any other.
      state_->Add({.request = id,
                   .facts = Failed(wants, Error::Win32(detail::kErrorInternal,
                                                       L"file check: " + CurrentExceptionText())),
                   .lasting = false});
      state_->Flush();  // The timer may be what failed to start.
    }
  }

  void Drop(std::uint64_t id) override {
    if (const auto request = state_->requests().extract(id)) {
      enricher_->Drop(request.mapped());
    }
  }

 private:
  enrich::Enricher* enricher_;
  std::shared_ptr<FeedState> state_;
};

class EnricherFactsService final : public FileFactsService {
 public:
  EnricherFactsService(enrich::Enricher& enricher, workers::Workers& workers,
                       workers::Dispatcher& dispatcher)
      : enricher_(&enricher), workers_(&workers), dispatcher_(&dispatcher) {}

  [[nodiscard]] std::unique_ptr<FileFactsFeed> OpenFeed(Answers answers) override {
    return std::make_unique<EnricherFeed>(
        *enricher_, std::make_shared<FeedState>(*workers_, *dispatcher_, std::move(answers)));
  }

  // The Submit states its site's busy kind in the Delivery it builds (BusyCoverageTest).
  Ticket Verify(const CheckedFile& file, native::RevocationMode mode, std::uint64_t generation,
                BusyGuard busy, Completion<FileFactsPointer> done) override {
    const FileWants wants{.signature = true, .version = true, .packed = false, .mode = mode};
    return TicketOf(workers_->Submit(
        workers::Pool::kIo, L"verify signature",
        DeliveringTask(MakeDelivery(L"verify signature result", generation, std::move(busy),
                                    Busy::kBusy, std::move(done)),
                       [enricher = enricher_, file = file, wants](const std::stop_token& stop) {
                         return Check(*enricher, file, wants, stop);
                       })));
  }

 private:
  [[nodiscard]] std::unique_ptr<detail::Delivery<FileFactsPointer>> MakeDelivery(
      workers::TaskName name, std::uint64_t generation, BusyGuard busy, Busy stated,
      Completion<FileFactsPointer> done) {
    return std::make_unique<detail::Delivery<FileFactsPointer>>(
        *dispatcher_, name, generation, std::move(busy), stated, std::move(done));
  }
  // One check, waited for on an I/O worker.
  [[nodiscard]] static Result<FileFactsPointer> Check(enrich::Enricher& enricher,
                                                      const CheckedFile& file,
                                                      const FileWants& wants,
                                                      const std::stop_token& stop) {
    const auto answers = std::make_shared<detail::FileAnswers>();
    const std::uint64_t request = enricher.Request({.file = detail::TargetOf(file),
                                                    .signature = wants.signature,
                                                    .version = wants.version,
                                                    .mode = wants.mode,
                                                    .priority = workers::Priority::kNormal},
                                                   detail::FileAnswers::Expect(answers, 0));
    const Result<std::vector<FileFactsPointer>> facts = answers->Wait({}, stop);
    if (!facts) {
      enricher.Drop(request);
      return std::unexpected(facts.error());
    }
    return facts->front();
  }

  enrich::Enricher* enricher_;
  workers::Workers* workers_;
  workers::Dispatcher* dispatcher_;
};

}  // namespace

bool Answered(const enrich::FileFacts* facts, const FileWants& wants) {
  if (facts == nullptr) {
    return !wants.any();
  }
  const bool signature =
      !wants.signature ||
      (facts->signature && (wants.mode == native::RevocationMode::kCacheOnly ||
                            facts->signature->mode == native::RevocationMode::kOnline));
  return signature && (!wants.version || facts->version) && (!wants.packed || facts->packed);
}

bool SameFile(const std::optional<paths::FileIdentity>& before, const enrich::FileFacts& now) {
  if (!now.file) {
    return !before;
  }
  if (*now.file) {
    return !now.entry_place_ids && before && *before == **now.file;
  }
  return now.file->error().code() == kErrorNotSupported || !before;
}

std::unique_ptr<FileFactsService> MakeFileFactsService(enrich::Enricher& enricher,
                                                       workers::Workers& workers,
                                                       workers::Dispatcher& dispatcher) {
  return std::make_unique<EnricherFactsService>(enricher, workers, dispatcher);
}

}  // namespace qi::services
