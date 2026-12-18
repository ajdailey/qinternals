#include "qi/enrich/symbol_engine.h"

#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <format>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string_view>
#include <utility>
#include <variant>

#include "qi/enrich/symbol_downloader.h"
#include "qi/enrich/version_facts.h"
#include "qi/native/files.h"
#include "qi/native/kits_feedback.h"
#include "qi/native/system_info.h"
#include "qi/pe/pe_image.h"

namespace qi::enrich {
namespace {

constexpr std::wstring_view kComponent = L"symbols";

// The file version of an RT_VERSION resource; empty when it holds none.
[[nodiscard]] std::wstring FileVersion(std::span<const std::byte> resource) {
  const Result<pe::VersionInfo> version = pe::ParseVersionResource(resource);
  return version && version->fixed ? FileVersionText(*version->fixed) : std::wstring();
}

// The session, with its requests run one at a time: one I/O-pool task at most is queued or running,
// takes one request and submits the next. No lock is held across a DbgHelp call. With a
// downloader, a request whose PDB is not in the cache waits outside the queue while the PDB is
// fetched, then comes back to it.
class BundledDbgHelp final : public SymbolEngine {
 public:
  BundledDbgHelp(native::SymbolSession session, workers::Workers& workers,
                 SymbolDownloader* downloader)
      : session_(std::move(session)),
        workers_(&workers),
        downloader_(downloader),
        info_{.folder = session_.folder(),
              .dbghelp_version = FileVersion(session_.versions().dbghelp),
              .msdia_version = FileVersion(session_.versions().msdia)} {}

  [[nodiscard]] const native::SymbolEngineInfo& info() const noexcept override { return info_; }

  void Find(SymbolQuery query, SymbolDone done) override {
    std::uint64_t id = 0;
    {
      const std::scoped_lock lock(mutex_);
      id = next_id_++;
      requests_.push_back({.id = id, .query = std::move(query), .done = std::move(done)});
      if (std::exchange(active_, true)) {
        return;
      }
    }
    try {
      SubmitNext();
    } catch (...) {
      Recover(id);  // The caller sees the failure, so its request never runs.
      throw;
    }
  }

 private:
  struct Request {
    std::uint64_t id = 0;
    SymbolQuery query;
    SymbolDone done;
    bool fetched = false;  // Its PDB was asked of the downloader once.
  };

  // A request back from the downloader, into the queue by its id. Throws only when the queue cannot
  // grow: the request is then destroyed uncalled.
  void Requeue(Request request) {
    {
      const std::scoped_lock lock(mutex_);
      // In id order, so AnswerAll, which stops at the first newer request, still answers it.
      const auto later = std::ranges::find_if(
          requests_, [id = request.id](const Request& queued) { return queued.id > id; });
      requests_.insert(later, std::move(request));
      if (std::exchange(active_, true)) {
        return;
      }
    }
    try {
      SubmitNext();
    } catch (...) {
      Recover(std::nullopt);
    }
  }

  // Submits the task for the first request. Called with active_ set by this caller, which calls
  // Recover when it throws.
  void SubmitNext() {
    static_cast<void>(workers_->Submit(workers::Pool::kIo, L"symbol lookup",
                                       [this](const std::stop_token& /*stop*/) { RunOne(); }));
  }

  // After a failed SubmitNext: takes out request `failed`, when given, and submits again for the
  // others. When that fails too, they are answered here with the failure, since no task would.
  void Recover(std::optional<std::uint64_t> failed) noexcept {
    Request own;  // Destroyed without the lock: `done` can own anything.
    {
      const std::scoped_lock lock(mutex_);
      const auto found =
          failed ? std::ranges::find(requests_, *failed, &Request::id) : requests_.end();
      if (found != requests_.end()) {
        own = std::move(*found);
        requests_.erase(found);
      }
      active_ = !requests_.empty();
      if (!active_) {
        return;
      }
    }
    try {
      SubmitNext();
      return;
    } catch (...) {
      AnswerAll();
    }
  }

  // Answers the requests waiting when it starts with a failure, one at a time: taking them all
  // would allocate. A request a `done` makes meanwhile stays queued for the next Find, so a `done`
  // that asks again on each failure cannot keep this loop going.
  void AnswerAll() noexcept {
    std::uint64_t end = 0;
    {
      const std::scoped_lock lock(mutex_);
      end = next_id_;
    }
    for (;;) {
      Request request;
      {
        const std::scoped_lock lock(mutex_);
        if (requests_.empty() || requests_.front().id >= end) {
          active_ = false;
          return;
        }
        request = std::move(requests_.front());
        requests_.pop_front();
      }
      try {
        request.done(std::unexpected(Error::Win32(ERROR_NOT_ENOUGH_MEMORY, L"lookup")));
      } catch (...) {
        continue;  // The caller's own failure: the others still get their answer.
      }
    }
  }

  void RunOne() {
    Request request;
    {
      const std::scoped_lock lock(mutex_);
      request = std::move(requests_.front());
      requests_.pop_front();
    }
    // The next request goes on also when `done` throws.
    const auto next = wil::scope_exit([this]() noexcept {
      {
        const std::scoped_lock lock(mutex_);
        active_ = !requests_.empty();
        if (!active_) {
          return;
        }
      }
      try {
        SubmitNext();
      } catch (...) {
        Recover(std::nullopt);
      }
    });
    std::wstring pdb_folder = request.query.pdb_folder;
    // The cache's checked handles, held until the lookup has read the PDB.
    std::shared_ptr<const void> hold;
    if (pdb_folder.empty() && downloader_ != nullptr &&
        Prepare(request, pdb_folder, hold) == Step::kFetching) {
      return;
    }
    request.done(Look(request.query, pdb_folder));
  }

  enum class Step : std::uint8_t { kLookUp, kFetching };

  // Sets `pdb_folder` to the cache folder of the image's PDB when it is there, and `hold` to its
  // checked handles. When it is not, and
  // a server is set and the request has not asked yet, hands the request to the downloader, which
  // brings it back to the queue when the fetch ends, found or not: kFetching.
  [[nodiscard]] Step Prepare(Request& request, std::wstring& pdb_folder,
                             std::shared_ptr<const void>& hold) {
    // The image's own file only: Find refuses one on a share before any read.
    if (!native::OnLocalDrive(request.query.image)) {
      return Step::kLookUp;
    }
    Result<PdbKey> pdb = ReadPdbKey(request.query.image);
    if (!pdb) {
      return Step::kLookUp;
    }
    if (std::optional<FetchedPdb> cached = downloader_->Cached(*pdb)) {
      pdb_folder = std::move(cached->folder);
      hold = std::move(cached->hold);
      return Step::kLookUp;
    }
    SymbolServerConfig config = downloader_->config();
    if (request.fetched || config.server.empty()) {
      return Step::kLookUp;
    }
    request.fetched = true;
    auto held = std::make_shared<Request>(std::move(request));
    try {
      static_cast<void>(downloader_->Fetch(
          *std::move(pdb), std::move(config),
          [this, held](const Result<FetchedPdb>& /*fetched*/) { Requeue(std::move(*held)); }));
    } catch (...) {
      held->done(std::unexpected(Error::Win32(ERROR_NOT_ENOUGH_MEMORY, L"symbol download")));
    }
    return Step::kFetching;
  }

  // The session's answer; a throw (out of memory) is an answer too, so `done` always gets one.
  [[nodiscard]] Result<native::FoundSymbol> Look(const SymbolQuery& query,
                                                 std::wstring_view pdb_folder) {
    try {
      return session_.Find(query.image, query.rva, pdb_folder);
    } catch (...) {
      return std::unexpected(Error::Win32(ERROR_NOT_ENOUGH_MEMORY, L"lookup"));
    }
  }

  native::SymbolSession session_;  // Used by the one running task only.
  workers::Workers* workers_;
  SymbolDownloader* downloader_;  // Null: the image's folder alone is searched.
  native::SymbolEngineInfo info_;
  std::mutex mutex_;  // Guards the members below.
  std::deque<Request> requests_;
  std::uint64_t next_id_ = 0;
  bool active_ = false;  // A task is queued or running.
};

class UnavailableSymbolEngine final : public SymbolEngine {
 public:
  explicit UnavailableSymbolEngine(Error reason)
      : reason_(std::move(reason)), info_{.unavailable = reason_} {}

  [[nodiscard]] const native::SymbolEngineInfo& info() const noexcept override { return info_; }
  void Find(SymbolQuery /*query*/, SymbolDone done) override { done(std::unexpected(reason_)); }

 private:
  Error reason_;
  native::SymbolEngineInfo info_;
};

[[nodiscard]] std::unique_ptr<SymbolEngine> Unavailable(Error reason, LogSink& log) {
  log.Write(LogLevel::kWarn, kComponent, L"symbols unavailable: " + reason.ToString());
  return std::make_unique<UnavailableSymbolEngine>(std::move(reason));
}

[[nodiscard]] Result<native::SymbolSession> OpenProgramSession(native::KitsFeedback feedback) {
  const Result<std::wstring> folder = native::ExecutableFolder();
  if (!folder) {
    return std::unexpected(folder.error());
  }
  return native::SymbolSession::Open(*folder, feedback);
}

}  // namespace

std::unique_ptr<SymbolEngine> MakeSymbolEngine(Result<native::SymbolSession> session,
                                               workers::Workers& workers, LogSink& log,
                                               SymbolDownloader* downloader) {
  if (!session) {
    return Unavailable(std::move(session.error()), log);
  }
  if (session->feedback_hidden()) {
    log.Write(LogLevel::kInfo, kComponent,
              L"the Windows Kits feedback setting is on: hidden from dbghelp.dll");
  }
  auto engine = std::make_unique<BundledDbgHelp>(*std::move(session), workers, downloader);
  const native::SymbolEngineInfo& info = engine->info();
  log.Write(LogLevel::kInfo, kComponent,
            std::format(L"dbghelp.dll {}, msdia140.dll {} in {}", info.dbghelp_version,
                        info.msdia_version, info.folder));
  return engine;
}

EarlySession OpenEarlySession() {
  if (native::QueryKitsFeedback() == native::KitsFeedback::kOff) {
    return FeedbackOff{};
  }
  return OpenProgramSession(native::KitsFeedback::kOn);
}

Result<native::SymbolSession> OpenLateSession(native::KitsFeedback now) {
  if (now == native::KitsFeedback::kOn) {
    return std::unexpected(Error::Win32(
        ERROR_INVALID_STATE, L"the Windows Kits feedback setting was turned on during the start"));
  }
  return OpenProgramSession(native::KitsFeedback::kOff);
}

std::unique_ptr<SymbolEngine> MakeProgramSymbolEngine(EarlySession early, workers::Workers& workers,
                                                      LogSink& log, SymbolDownloader* downloader) {
  if (auto* session = std::get_if<Result<native::SymbolSession>>(&early)) {
    return MakeSymbolEngine(std::move(*session), workers, log, downloader);
  }
  return MakeSymbolEngine(OpenLateSession(native::QueryKitsFeedback()), workers, log, downloader);
}

}  // namespace qi::enrich
