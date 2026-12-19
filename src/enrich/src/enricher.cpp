#include "qi/enrich/enricher.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "check_queue.h"
#include "facts_cache.h"
#include "process_file_check.h"
#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/process_key.h"
#include "qi/enrich/verdict.h"
#include "qi/native/files.h"
#include "qi/native/text.h"
#include "qi/native/threads.h"
#include "qi/paths/share.h"

namespace qi::enrich {
namespace {

using detail::Check;
using detail::ProcessFileCheck;
using detail::Waiter;
using detail::Wanted;

constexpr std::uint32_t kErrorNotSupported = 50;   // ERROR_NOT_SUPPORTED
constexpr std::uint32_t kErrorFileInvalid = 1006;  // ERROR_FILE_INVALID: altered meanwhile.
constexpr std::uint32_t kErrorInternal = 1359;     // ERROR_INTERNAL_ERROR

// The wanted facts when there is no answer: `verdict`, with `error` for the others.
[[nodiscard]] FileFacts NoFacts(const Wanted& wanted, Verdict verdict, const Error& error) {
  FileFacts facts;
  facts.file = std::unexpected(error);
  if (wanted.signature) {
    facts.signature = Signature{.verdict = verdict, .mode = wanted.mode};
    if (verdict == Verdict::kUnreadable) {
      facts.signature->error = error.ToString();
    }
  }
  if (wanted.version) {
    facts.version = std::unexpected(error);
  }
  if (wanted.packed) {
    facts.packed = std::unexpected(error);
  }
  return facts;
}

// Calls each waiter's `done`, also after one throws; the first exception is the task's.
void CallAll(std::vector<Waiter>& waiters, const FileFactsResult& facts) {
  std::exception_ptr first;
  for (Waiter& waiter : waiters) {
    try {
      waiter.done(facts);
    } catch (...) {
      if (!first) {
        first = std::current_exception();
      }
    }
  }
  if (first) {
    std::rethrow_exception(first);
  }
}

// In the catch block of a thread start that failed: gives the waiters that error. Nothing leaves
// it: out of memory, they go uncalled.
void FailAll(std::vector<Waiter>& waiters) noexcept {
  try {
    CallAll(waiters, std::unexpected(Error::Win32(
                         kErrorInternal, L"file check: no thread: " + CurrentExceptionText())));
  } catch (...) {
    return;
  }
}

// What `read` returns, in background mode for a lazy check. `read` takes no lock: preempted there,
// the thread would hold up every other user of it.
template <typename Read>
[[nodiscard]] auto InModeOf(bool lazy, const Read& read) {
  if (lazy) {
    const native::BackgroundModeScope background;
    return read();
  }
  return read();
}

// `facts` with the wanted ones it lacks, read from `opened`. A file written since its identity was
// read gives no facts.
[[nodiscard]] FileFacts ReadMissing(const ProcessFileCheck::OpenedFile& opened,
                                    const Wanted& wanted, FileFacts facts) {
  SourceFile& file = *opened.file;
  if (wanted.signature && !facts.signature) {
    const Result<native::SignatureFacts> signature = file.Signature(wanted.mode);
    facts.signature = signature
                          ? Judge(*signature, wanted.mode)
                          : NoFacts(wanted, Verdict::kUnreadable, signature.error()).signature;
  }
  if (wanted.version && !facts.version) {
    facts.version = file.Version();
  }
  if (wanted.packed && !facts.packed) {
    facts.packed = file.Packed();
  }
  const Result<paths::FileIdentity> after = file.Identity();
  if (!after) {
    return NoFacts(wanted, Verdict::kUnreadable, after.error());
  }
  if (*after != opened.identity) {
    return NoFacts(wanted, Verdict::kChanged,
                   Error::Win32(kErrorFileInvalid, L"the file changed while it was read"));
  }
  return facts;
}

}  // namespace

// What the threads share. The two locks are never held together, and neither across a check or a
// `done`.
class Enricher::State {
 public:
  State(workers::Workers& workers, std::shared_ptr<FileSource> files, std::size_t cached_files)
      : workers_(&workers),
        files_(std::move(files)),
        queue_({.lazy = kMostLazyChecks, .lazy_signatures = kMostLazySignatures}),
        cache_(cached_files) {}

  // The new request's id, and whether another thread should start for it.
  struct Added {
    std::uint64_t id = 0;
    std::optional<std::size_t> start{};  // The number of the thread to start.
  };
  [[nodiscard]] Added Add(const FileRequest& request, FileFactsDone done) {
    Added added;
    {
      const std::scoped_lock lock(mutex_);
      if (closed_) {
        return added;  // `done` goes with the caller's parameter, uncalled.
      }
      added.id = next_id_++;
      queue_.Add(request.file,
                 {.signature = request.signature,
                  .version = request.version,
                  .mode = request.mode,
                  .packed = request.packed},
                 request.priority == workers::Priority::kLazy,
                 {.id = added.id, .done = std::move(done)});
      if (queue_.waiting() > idle_ && threads_ < kMostChecks) {
        added.start = ++threads_;
      }
    }
    queued_.notify_one();
    return added;
  }

  // After a thread did not start: nullopt when another one is there to take the requests. Without
  // one, every waiter, taken out of the queue.
  [[nodiscard]] std::optional<std::vector<Waiter>> TakeStranded() {
    const std::scoped_lock lock(mutex_);
    return --threads_ > 0 ? std::nullopt : std::optional(queue_.Clear());
  }

  void Drop(std::uint64_t id) {
    std::optional<Waiter> dropped;  // Destroyed after the lock.
    const std::scoped_lock lock(mutex_);
    dropped = queue_.Drop(id);
  }

  // From here no check starts, no `done` gets facts and `workers` is not used. One whose thread
  // failed to start just before can still get that error after it, on the `qi-verify` thread.
  void Close() {
    {
      const std::scoped_lock lock(workers_mutex_);
      workers_ = nullptr;
    }
    std::vector<Waiter> dropped;  // Destroyed after the lock.
    {
      const std::scoped_lock lock(mutex_);
      closed_ = true;
      dropped = queue_.Clear();
    }
    queued_.notify_all();
  }

  // The loop of one thread.
  void Run(const std::stop_token& stop) {
    while (const std::shared_ptr<Check> check = Next(stop)) {
      Perform(check, stop);
    }
  }

  [[nodiscard]] FileSource& files() const noexcept { return *files_; }

 private:
  // Waits for a check to run; null once closed.
  [[nodiscard]] std::shared_ptr<Check> Next(const std::stop_token& stop) {
    std::unique_lock lock(mutex_);
    ++idle_;
    const bool woken = queued_.wait(lock, stop, [this] { return closed_ || queue_.CanStart(); });
    --idle_;
    return woken && !closed_ ? queue_.Start() : nullptr;
  }

  // Reads the facts and answers. Nothing leaves it: out of memory, the waiters are destroyed
  // uncalled.
  void Perform(const std::shared_ptr<Check>& check, const std::stop_token& stop) noexcept {
    std::shared_ptr<const FileFacts> facts;
    try {
      std::optional<FileFacts> read = Read(*check, stop);
      if (read) {
        facts = std::make_shared<const FileFacts>(*std::move(read));
      }
    } catch (...) {
      facts = Failure(check->wanted);
    }
    std::vector<Waiter> waiters;
    {
      const std::scoped_lock lock(mutex_);
      waiters = queue_.Finish(check);
    }
    if (facts && !waiters.empty()) {
      Answer(std::move(waiters), std::move(facts));
    }
  }

  // The facts of a check that threw, in its catch block; null when out of memory.
  [[nodiscard]] static std::shared_ptr<const FileFacts> Failure(const Wanted& wanted) noexcept {
    try {
      return std::make_shared<const FileFacts>(
          NoFacts(wanted, Verdict::kUnreadable,
                  Error::Win32(kErrorInternal, L"file check: " + CurrentExceptionText())));
    } catch (...) {
      return nullptr;
    }
  }

  // Calls the waiters on the I/O pool, whose threads the shutdown joins: what they use can go right
  // after it, when this thread can still be running.
  void Answer(std::vector<Waiter> waiters, std::shared_ptr<const FileFacts> facts) noexcept {
    // Shared with the task: a refused or failed Submit destroys the task under the lock, and the
    // waiters must outlast that.
    std::shared_ptr<std::vector<Waiter>> held;
    try {
      held = std::make_shared<std::vector<Waiter>>(std::move(waiters));
      const std::scoped_lock lock(workers_mutex_);
      if (workers_ == nullptr) {
        return;
      }
      static_cast<void>(workers_->Submit(
          workers::Pool::kIo, L"file facts",
          [held, answer = FileFactsResult(std::move(facts))](const std::stop_token& /*stop*/) {
            std::vector<Waiter> answered = std::exchange(*held, {});  // They end on this thread.
            CallAll(answered, answer);
          }));
    } catch (...) {
      if (held) {
        FailAll(*held);  // No I/O thread, and none can start.
      }
    }
  }

  // The facts, through one open of the file; nullopt when another check of the file answers the
  // waiters.
  [[nodiscard]] std::optional<FileFacts> Read(Check& check, const std::stop_token& stop) {
    const Wanted& wanted = check.wanted;
    const FileTarget& target = check.target;
    const Result<std::wstring> path =
        target.process ? InModeOf(check.lazy, [this, &target] { return process_.Locate(target); })
                       : Result<std::wstring>(target.path);
    if (!path) {
      return NoFacts(wanted, Verdict::kUnreadable, path.error());
    }
    // A base that maps another file than the row's, compared exactly: a folder can tell names
    // apart by case.
    if (target.base && *path != target.path) {
      return NoFacts(wanted, Verdict::kChanged,
                     Error::Win32(kErrorFileInvalid, L"another file is mapped at the base"));
    }
    if ((check.target.stated && !native::OnLocalDrive(*path)) ||
        (check.lazy && paths::OnShare(*path))) {
      return NoFacts(wanted, Verdict::kNotChecked,
                     Error::Win32(kErrorNotSupported, L"not read: on a share"));
    }
    Result<ProcessFileCheck::OpenedFile> opened =
        InModeOf(check.lazy, [this, &path] { return process_.Open(*path); });
    if (!opened) {
      return NoFacts(wanted, Verdict::kUnreadable, opened.error());
    }
    // Before an answer from the cache or from another check of the file, in normal mode: the lock
    // keeps others from renaming the file while it is held. A mapped data file changes under any
    // check, so it takes no lock. The check goes on through the opened file, so a rename after this
    // changes nothing.
    if (target.process && !target.data) {
      if (const std::optional<Error> error = process_.NotItsFile(target, *path, *opened)) {
        return NoFacts(wanted, Verdict::kChanged, *error);
      }
    }
    // A process's image: compared with the file for this process alone, given to this check's
    // waiters, which can still join another check of the file or take the cache's facts.
    if (target.process && (!target.base || target.main_image) && wanted.signature) {
      const ProcessFileCheck::ImageFinding finding = InModeOf(check.lazy, [&] {
        return process_.CompareImages(*opened, *target.process, *path, stop);
      });
      const std::scoped_lock lock(mutex_);
      for (Waiter& waiter : check.waiters) {
        waiter.done = ProcessFileCheck::WithFinding(std::move(waiter.done), finding);
      }
    }
    // On FAT and exFAT another file can take the identity (SourceFile::EntryPlaceIds): such a file
    // is read by each check, never answered from the cache or another check. Unknown counts as FAT.
    if (InModeOf(check.lazy, [&opened] { return opened->file->EntryPlaceIds(); }).value_or(true)) {
      FileFacts own;
      own.file = opened->identity;
      own.entry_place_ids = true;
      return InModeOf(check.lazy, [&opened, &wanted, &own] {
        return ReadMissing(*opened, wanted, std::move(own));
      });
    }
    FileFacts facts;
    bool known = false;
    {
      const std::scoped_lock lock(mutex_);
      facts = cache_.Find(opened->identity, wanted);
      facts.file = opened->identity;
      known = (facts.signature || !wanted.signature) && (facts.version || !wanted.version) &&
              (facts.packed || !wanted.packed);
      if (known) {
        return facts;
      }
      if (queue_.Join(check, opened->identity)) {
        return std::nullopt;
      }
    }
    if (!known) {
      facts = InModeOf(check.lazy, [&opened, &wanted, &facts] {
        return ReadMissing(*opened, wanted, std::move(facts));
      });
      const std::scoped_lock lock(mutex_);
      cache_.Keep(opened->identity, facts);
    }
    return facts;
  }

  std::mutex workers_mutex_;  // Guards workers_, held across its Submit.
  workers::Workers* workers_;
  const std::shared_ptr<FileSource> files_;
  const ProcessFileCheck process_{*files_};

  std::mutex mutex_;  // Guards the members below.
  std::condition_variable_any queued_;
  detail::CheckQueue queue_;
  detail::FactsCache cache_;
  std::uint64_t next_id_ = 1;
  std::size_t threads_ = 0;
  std::size_t idle_ = 0;
  bool closed_ = false;
};

Enricher::Enricher(workers::Workers& workers, std::shared_ptr<FileSource> files,
                   std::size_t cached_files)
    : workers_(&workers), state_(std::make_shared<State>(workers, std::move(files), cached_files)) {
  workers.AddShutdownStep(workers::Phase::kCancel, L"file checks",
                          [state = state_] { state->Close(); });
}

Enricher::~Enricher() { state_->Close(); }

std::uint64_t Enricher::Request(const FileRequest& request, FileFactsDone done) {
  const State::Added added = state_->Add(request, std::move(done));
  if (!added.start) {
    return added.id;
  }
  try {
    const workers::OperationHandle thread = workers_->DedicatedAbandonable(
        std::format(L"verify-{}", *added.start),
        [state = state_](const std::stop_token& stop) { state->Run(stop); });
    if (thread.status() == workers::OperationStatus::kRefused) {
      static_cast<void>(state_->TakeStranded());  // The shutdown has begun: they go uncalled.
    }
  } catch (...) {
    if (std::optional<std::vector<Waiter>> stranded = state_->TakeStranded()) {
      std::erase_if(*stranded, [&added](const Waiter& waiter) { return waiter.id == added.id; });
      FailAll(*stranded);
      throw;
    }
  }
  return added.id;
}

void Enricher::Drop(std::uint64_t request) { state_->Drop(request); }

Result<void> Enricher::WhileLocked(const std::wstring& path, const FileSource::Held& held) {
  return detail::WhileLockedRetried(state_->files(), path, held);
}

}  // namespace qi::enrich
