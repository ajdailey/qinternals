#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "qi/common/expected.h"
#include "qi/enrich/file_facts.h"
#include "qi/enrich/file_source.h"
#include "qi/native/values.h"
#include "qi/workers/workers.h"

namespace qi::enrich {

struct FileRequest {
  std::wstring path;  // As CreateFileW takes it.
  bool signature = false;
  bool version = false;
  native::RevocationMode mode = native::RevocationMode::kCacheOnly;  // Of the signature.
  // kLazy for a file nobody asked for by itself, such as one of a row that came on screen: it waits
  // for every normal request, runs in background mode, and is not opened on a share, where its
  // verdict is kNotChecked.
  workers::Priority priority = workers::Priority::kLazy;
};

// The answer: at least the facts asked for, never null. An error when no thread was there to check
// the file or to answer, with the reason its start failed.
using FileFactsResult = Result<std::shared_ptr<const FileFacts>>;
using FileFactsDone = std::move_only_function<void(const FileFactsResult& facts)>;

// Reads signatures and versions of files, for any thread. Two requests for one file under one mode
// share one check, also under two names, and the answers are kept in memory for the life of the
// object (FactsCache).
//
// A check runs on one of the `qi-verify-<n>` threads (Workers::DedicatedAbandonable): it cannot be
// interrupted, and a server that does not answer, or a large file on a slow disk, can hold it past
// the shutdown's join bound. Shutdown step 2 drops every request still waiting; a check still
// running is left behind.
class Enricher {
 public:
  // How many checks run at once, and how many lazy ones: an explicit request finds a thread while
  // servers that do not answer hold the lazy checks.
  static constexpr std::size_t kMostChecks = 4;
  static constexpr std::size_t kMostLazyChecks = 3;
  // Files the cache holds; `qi modules` listed 3472 on one system.
  static constexpr std::size_t kMostCachedFiles = 8192;

  Enricher(workers::Workers& workers, std::shared_ptr<FileSource> files,
           std::size_t cached_files = kMostCachedFiles);
  Enricher(const Enricher&) = delete;
  Enricher& operator=(const Enricher&) = delete;
  Enricher(Enricher&&) = delete;
  Enricher& operator=(Enricher&&) = delete;
  // Drops every request. Comes before the end of `workers`.
  ~Enricher();

  // Returns at once; `done` gets the facts on an I/O-pool thread, or an error on the thread that
  // could not start another one, so it must own what it uses. A request that is dropped, that the
  // shutdown overtakes, or for whose answer there is no memory has its `done` destroyed uncalled.
  // No lock is held in either case. Throws when no thread runs and none can start: this `done` is
  // then destroyed uncalled, and every other waiting one gets the error. Returns the request's id
  // for Drop.
  std::uint64_t Request(const FileRequest& request, FileFactsDone done);
  // Forgets a request: a check nobody else waits for does not start. One that runs goes on, and its
  // answer is kept. `done` can still run once its task is submitted.
  void Drop(std::uint64_t request);

 private:
  class State;

  workers::Workers* workers_;
  std::shared_ptr<State> state_;  // Shared with the threads, which can outlive this object.
};

}  // namespace qi::enrich
