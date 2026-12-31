#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/enrich/symbol_server.h"
#include "qi/native/https_get.h"
#include "qi/pe/debug_info.h"
#include "qi/workers/workers.h"

namespace qi::native {
class PrivateFolder;
class RunUser;
}  // namespace qi::native

namespace qi::enrich {

// The HTTPS GET of a symbol download: the seam the tests replace.
class SymbolTransport {
 public:
  SymbolTransport() = default;
  SymbolTransport(const SymbolTransport&) = delete;
  SymbolTransport& operator=(const SymbolTransport&) = delete;
  SymbolTransport(SymbolTransport&&) = delete;
  SymbolTransport& operator=(SymbolTransport&&) = delete;
  virtual ~SymbolTransport() = default;

  // native::HttpsGet's contract: blocks until the body is in `sink`, the server has answered 404,
  // the transfer failed, or `stop` was requested (ERROR_CANCELLED at once).
  [[nodiscard]] virtual Result<native::HttpsStatus> Get(const std::wstring& url,
                                                        const std::stop_token& stop,
                                                        const native::HttpsBodySink& sink) = 0;
};

// native::HttpsGet with the user agent QInternals/<version> and the default limits.
[[nodiscard]] std::unique_ptr<SymbolTransport> MakeHttpsTransport();

// The PdbKey of `reference`: its name as UTF-16. Fails with ERROR_INVALID_NAME for a name that is
// not valid UTF-8 or not IsPlainFileName.
[[nodiscard]] Result<PdbKey> KeyOf(const pe::PdbReference& reference);
// The PdbKey of the image file at `image`, from its CodeView record. Blocks on the file.
[[nodiscard]] Result<PdbKey> ReadPdbKey(const std::wstring& image);

// What ClearSymbolCache deleted.
struct CacheCleared {
  std::size_t removed = 0;  // PDB and partial files deleted.
  std::size_t kept = 0;     // Files of the layout that could not be deleted (in use).
};

// The cache folder `cache`, created owner-only when missing (its parent too); its final path. An
// existing folder keeps its security but is refused when another account owns it or can write in
// it (native::PrivateFolder), as is a junction or symbolic link on the way. Blocks on the file
// system.
// With `chosen`, the folders above it are checked too (SymbolServerConfig::chosen).
[[nodiscard]] Result<std::wstring> PrepareSymbolCache(const std::wstring& cache, bool chosen);
// Deletes what the cache layout holds in `cache`: each <name>\<key>\<name> file, the folders it
// leaves empty, and leftover partial files. Any other file stays, and a junction or link is not
// followed. A missing folder clears nothing; one PrepareSymbolCache would refuse fails as it does.
// Checks `stop` between files. Blocks on the file system.
[[nodiscard]] Result<CacheCleared> ClearSymbolCache(const std::wstring& cache, bool chosen,
                                                    const std::stop_token& stop);

// A PDB in the cache.
struct FetchedPdb {
  std::wstring folder;  // The folder that holds it, for DbgHelp's search path.
  std::uint64_t size = 0;
  bool downloaded = false;  // False: it was in the cache.
  // The checked handles of the cache folder, the folders below it and the PDB, the file shared for
  // read only. Keep it until the lookup that reads `folder` returns: while it lives nobody renames,
  // replaces or deletes any of them, so DbgHelp's open by path reaches the file that was checked.
  std::shared_ptr<const void> hold;
};

using FetchDone = std::move_only_function<void(Result<FetchedPdb>)>;

// Finds PDBs in the cache folder and downloads missing ones from the server, each checked against
// the PDB asked for before it is kept or used; a PDB in the cache that is another one is deleted
// and downloaded again. One download at a time per downloader; a request for a PDB another request
// is fetching joins it. Any thread calls it.
//
// The cache folder is a native::PrivateFolder: its owner and DACL checked, and every folder and
// file below it created and opened by handle. A download writes qi-download-<pid>-<n>.partial in
// the cache folder and renames it by handle to <cache>\<name>\<key>\<name> once it is whole and
// checked; a failed or canceled one is deleted. Nothing is asked of a server unless the config of
// the request names one.
class SymbolDownloader {
 public:
  // `workers`, `log` outlive the downloader. `user` decides how a chosen cache is used
  // (native::PrivateFolder::Open); null: the process's user.
  SymbolDownloader(workers::Workers& workers, LogSink& log,
                   std::unique_ptr<SymbolTransport> transport, SymbolServerConfig config,
                   std::shared_ptr<const native::RunUser> user = nullptr);
  SymbolDownloader(const SymbolDownloader&) = delete;
  SymbolDownloader& operator=(const SymbolDownloader&) = delete;
  SymbolDownloader(SymbolDownloader&&) = delete;
  SymbolDownloader& operator=(SymbolDownloader&&) = delete;
  ~SymbolDownloader();

  // The config the symbol engine's lookups use. A download in progress keeps the one it began with.
  void Configure(SymbolServerConfig config);
  [[nodiscard]] SymbolServerConfig config() const;

  // `pdb` in the current config's cache, checked and held; nullopt when it is not there. Blocks on
  // the file system.
  [[nodiscard]] std::optional<FetchedPdb> Cached(const PdbKey& pdb) const;

  // Returns at once with an id for Cancel. `done` gets the PDB on an I/O-pool thread: from the
  // cache, or downloaded from `config.server`; ERROR_FILE_NOT_FOUND when it is in neither, or the
  // config names no server; ERROR_CANCELLED once canceled. A request the shutdown overtakes is
  // destroyed with the downloader, `done` uncalled. Throws when no thread can start; `done` is
  // then never called, and the other waiting requests get the failure on the calling thread.
  std::uint64_t Fetch(PdbKey pdb, SymbolServerConfig config, FetchDone done);
  // Answers request `id` with ERROR_CANCELLED on the calling thread, unless it has been answered.
  // A download no other request waits for stops: the transfer ends, and its partial file is
  // deleted.
  void Cancel(std::uint64_t id);

  // Deletes the partial files of `cache` left by downloads that ended without cleaning up (a
  // process that was ended); creates nothing. Blocks: call it from a worker.
  void RemoveLeftovers(const SymbolServerConfig& config);

 private:
  struct Waiter {
    std::uint64_t id = 0;
    FetchDone done;
  };
  struct Job {
    PdbKey pdb;
    SymbolServerConfig config;
    std::deque<Waiter> waiters;
    std::stop_source stop;
    bool running = false;
  };

  void SubmitNext();
  void RunOne(const std::stop_token& stop);
  void AnswerAllWithFailure();
  [[nodiscard]] Result<FetchedPdb> Work(const Job& job, const std::stop_token& stop);
  [[nodiscard]] Result<FetchedPdb> Download(
      const Job& job, const std::shared_ptr<const native::PrivateFolder>& cache,
      const std::stop_token& stop);

  workers::Workers* workers_;
  LogSink* log_;
  std::unique_ptr<SymbolTransport> transport_;  // Used by the one running task only.
  std::shared_ptr<const native::RunUser> user_;
  mutable std::mutex mutex_;  // Guards the members below.
  SymbolServerConfig config_;
  std::deque<std::shared_ptr<Job>> jobs_;
  std::uint64_t next_id_ = 1;
  std::uint64_t downloads_ = 0;  // Names the partial files.
  bool active_ = false;          // A task is queued or running.
};

}  // namespace qi::enrich
