#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "qi/enrich/file_facts.h"
#include "qi/native/values.h"
#include "qi/paths/file_identity.h"
#include "qi/services/busy.h"
#include "qi/services/checked_file.h"
#include "qi/services/operation.h"

namespace qi::enrich {
class Enricher;
}  // namespace qi::enrich

namespace qi::workers {
class Dispatcher;
class Workers;
}  // namespace qi::workers

namespace qi::services {

// The facts a request asks for; `mode` is the signature's.
struct FileWants {
  bool signature = false;
  bool version = false;
  bool packed = false;
  native::RevocationMode mode = native::RevocationMode::kCacheOnly;

  [[nodiscard]] bool any() const noexcept { return signature || version || packed; }

  friend bool operator==(const FileWants&, const FileWants&) = default;
};

// Whether `facts`, null for none, hold what `wants` asks. A signature checked with the servers
// answers both modes, one without them only its own.
[[nodiscard]] bool Answered(const enrich::FileFacts* facts, const FileWants& wants);

// Whether facts read from `before`, the file a part was answered for (nullopt for none), hold for
// `now`, the answer to a request for no fact: the same file, or one on a share, which a lazy
// request does not open. A file that cannot be opened now is another one, unless none could be
// before either. Never for a file with enrich::FileFacts::entry_place_ids, whose identity another
// file can take.
[[nodiscard]] bool SameFile(const std::optional<paths::FileIdentity>& before,
                            const enrich::FileFacts& now);

using FileFactsPointer = std::shared_ptr<const enrich::FileFacts>;

struct FileAnswer {
  std::uint64_t request = 0;
  // The facts wanted, never null: a file that could not be read, or a check without a thread, gives
  // facts that say so.
  FileFactsPointer facts{};
  // Another check would find the same, as long as the file does not change. Not so for a failure, a
  // file that changed meanwhile, and a verdict a server can change (enrich::CanKeep).
  bool lasting = true;
};

// How often a feed delivers.
inline constexpr std::chrono::milliseconds kFactsInterval{100};

// One list's lazy requests, for the rows on screen. Called on the controller thread; its end drops
// them.
class FileFactsFeed {
 public:
  FileFactsFeed() = default;
  FileFactsFeed(const FileFactsFeed&) = delete;
  FileFactsFeed& operator=(const FileFactsFeed&) = delete;
  FileFactsFeed(FileFactsFeed&&) = delete;
  FileFactsFeed& operator=(FileFactsFeed&&) = delete;
  virtual ~FileFactsFeed() = default;

  // Asks for `wants` of `file` at lazy priority, under an id the caller has not used before; for no
  // want, for its identity alone (enrich::FileFacts::file). A file on a share is not opened: its
  // facts say so. Continuous, with no guard.
  virtual void Request(std::uint64_t id, const CheckedFile& file, const FileWants& wants) = 0;
  // Forgets a request: its check does not start unless another request waits for it, and no answer
  // comes.
  virtual void Drop(std::uint64_t id) = 0;
};

// The checks of files, for the controllers, over the program's enrich::Enricher. Called on the
// controller thread; every answer arrives there through the Dispatcher.
class FileFactsService {
 public:
  // The answers since the last delivery, in one task at most every kFactsInterval.
  using Answers = std::move_only_function<void(const std::vector<FileAnswer>& answers)>;

  FileFactsService() = default;
  FileFactsService(const FileFactsService&) = delete;
  FileFactsService& operator=(const FileFactsService&) = delete;
  FileFactsService(FileFactsService&&) = delete;
  FileFactsService& operator=(FileFactsService&&) = delete;
  virtual ~FileFactsService() = default;

  [[nodiscard]] virtual std::unique_ptr<FileFactsFeed> OpenFeed(Answers answers) = 0;
  // Busy: the signature and the version of one file the user asked for, before every lazy check,
  // also of a file on a share. An I/O worker waits for the answer. Fails with ERROR_CANCELLED after
  // Cancel; a check that runs then goes on and its answer is dropped. `busy` must raise the busy
  // count.
  [[nodiscard]] virtual Ticket Verify(const CheckedFile& file, native::RevocationMode mode,
                                      std::uint64_t generation, BusyGuard busy,
                                      Completion<FileFactsPointer> done) = 0;
};

// The FileFactsService over `enricher`. All three outlive the service, which stays until Workers'
// shutdown has joined its threads: a queued task uses it.
[[nodiscard]] std::unique_ptr<FileFactsService> MakeFileFactsService(
    enrich::Enricher& enricher, workers::Workers& workers, workers::Dispatcher& dispatcher);

}  // namespace qi::services
