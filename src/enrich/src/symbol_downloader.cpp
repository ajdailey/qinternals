#include "qi/enrich/symbol_downloader.h"

#include <wil/resource.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "image_headers.h"
#include "qi/common/error.h"
#include "qi/common/version.h"
#include "qi/native/files.h"
#include "qi/native/folders.h"
#include "qi/native/https_get.h"
#include "qi/native/private_folder.h"
#include "qi/native/run_user.h"
#include "qi/native/system_info.h"
#include "qi/native/text.h"
#include "qi/pe/debug_info.h"
#include "qi/pe/pe_image.h"
#include "symbol_cache.h"

namespace qi::enrich {
namespace {

constexpr std::wstring_view kComponent = L"symbols";
constexpr std::uint32_t kErrorFileNotFound = 2;       // ERROR_FILE_NOT_FOUND
constexpr std::uint32_t kErrorNotEnoughMemory = 8;    // ERROR_NOT_ENOUGH_MEMORY
constexpr std::uint32_t kErrorInvalidName = 123;      // ERROR_INVALID_NAME
constexpr std::uint32_t kErrorCancelled = 1223;       // ERROR_CANCELLED
constexpr std::uint32_t kErrorSharingViolation = 32;  // ERROR_SHARING_VIOLATION

class HttpsTransport final : public SymbolTransport {
 public:
  [[nodiscard]] Result<native::HttpsStatus> Get(const std::wstring& url,
                                                const std::stop_token& stop,
                                                const native::HttpsBodySink& sink) override {
    return native::HttpsGet(
        {.url = url, .user_agent = std::format(L"QInternals/{}", kVersion), .limits = {}}, stop,
        sink);
  }
};

// A rename refused because the target is open: STATUS_ACCESS_DENIED or STATUS_SHARING_VIOLATION.
[[nodiscard]] bool IsInUse(const Error& error) noexcept {
  constexpr std::uint32_t kAccessDenied = 0xC0000022;
  constexpr std::uint32_t kSharingViolation = 0xC0000043;
  return error.kind() == ErrorKind::kNtStatus &&
         (error.code() == kAccessDenied || error.code() == kSharingViolation);
}

[[nodiscard]] Error Cancelled() {
  return Error::Win32(kErrorCancelled, L"symbol download canceled");
}

// Answers `done`; a throw from it is the caller's own failure, which ends nothing else.
void Answer(FetchDone& done, Result<FetchedPdb> result) noexcept {
  try {
    done(std::move(result));
  } catch (...) {
    return;
  }
}

}  // namespace

std::unique_ptr<SymbolTransport> MakeHttpsTransport() { return std::make_unique<HttpsTransport>(); }

Result<PdbKey> KeyOf(const pe::PdbReference& reference) {
  Result<std::wstring> name = native::Utf8ToUtf16(reference.name);
  if (!name || !IsPlainFileName(*name)) {
    return std::unexpected(Error::Win32(
        kErrorInvalidName, L"the PDB name the image records is not a plain file name"));
  }
  return PdbKey{.name = *std::move(name), .key = KeyText(reference), .reference = reference};
}

Result<PdbKey> ReadPdbKey(const std::wstring& image) {
  const Result<native::FileStamp> stamp = native::QueryFileStamp(image);
  if (!stamp) {
    return std::unexpected(stamp.error());
  }
  const pe::ReadRange read = [&image](pe::FileRange range) {
    return native::ReadFileRange(image, {.offset = range.offset, .count = range.size});
  };
  const Result<std::optional<pe::ImageHeaders>> headers =
      detail::ReadImageHeaders(stamp->size, read);
  if (!headers) {
    return std::unexpected(headers.error());
  }
  if (!*headers) {
    return std::unexpected(
        Error::Win32(pe::kErrorBadExeFormat, std::format(L"{}: not a PE image", image)));
  }
  const Result<pe::PdbReference> reference = pe::ReadPdbReference(**headers, stamp->size, read);
  if (!reference) {
    return std::unexpected(reference.error());
  }
  return KeyOf(*reference);
}

Result<std::wstring> PrepareSymbolCache(const std::wstring& cache, bool chosen) {
  return detail::OpenCache(cache, native::PrivateFolder::Create::kIfMissing, chosen)
      .transform([](const native::PrivateFolder& folder) { return folder.path(); });
}

Result<CacheCleared> ClearSymbolCache(const std::wstring& cache, bool chosen,
                                      const std::stop_token& stop) {
  const Result<native::PrivateFolder> folder =
      detail::OpenCache(cache, native::PrivateFolder::Create::kNo, chosen);
  if (!folder) {
    // A cache folder that does not exist holds nothing to clear.
    return folder.error().code() == kErrorFileNotFound
               ? Result<CacheCleared>(CacheCleared{})
               : Result<CacheCleared>(std::unexpected(folder.error()));
  }
  return detail::ClearCache(*folder, stop);
}

SymbolDownloader::SymbolDownloader(workers::Workers& workers, LogSink& log,
                                   std::unique_ptr<SymbolTransport> transport,
                                   SymbolServerConfig config,
                                   std::shared_ptr<const native::RunUser> user)
    : workers_(&workers),
      log_(&log),
      transport_(std::move(transport)),
      user_(user ? std::move(user) : std::make_shared<const native::ProcessRunUser>()),
      config_(std::move(config)) {}

SymbolDownloader::~SymbolDownloader() = default;

void SymbolDownloader::Configure(SymbolServerConfig config) {
  const std::scoped_lock lock(mutex_);
  config_ = std::move(config);
}

SymbolServerConfig SymbolDownloader::config() const {
  const std::scoped_lock lock(mutex_);
  return config_;
}

std::optional<FetchedPdb> SymbolDownloader::Cached(const PdbKey& pdb) const {
  const SymbolServerConfig current = config();
  Result<native::PrivateFolder> cache =
      detail::OpenCache(current.cache, native::PrivateFolder::Create::kNo, current.chosen, *user_);
  if (!cache) {
    return std::nullopt;
  }
  Result<std::optional<FetchedPdb>> found =
      detail::FindCached(std::make_shared<const native::PrivateFolder>(*std::move(cache)), pdb);
  if (!found) {
    return std::nullopt;
  }
  return *std::move(found);
}

std::uint64_t SymbolDownloader::Fetch(PdbKey pdb, SymbolServerConfig config, FetchDone done) {
  std::uint64_t id = 0;
  {
    const std::scoped_lock lock(mutex_);
    id = next_id_++;
    const auto same = std::ranges::find_if(jobs_, [&](const std::shared_ptr<Job>& job) {
      return job->pdb == pdb && job->config == config && !job->stop.stop_requested();
    });
    if (same != jobs_.end()) {
      (*same)->waiters.push_back({.id = id, .done = std::move(done)});
      return id;
    }
    auto job = std::make_shared<Job>();
    job->pdb = std::move(pdb);
    job->config = std::move(config);
    job->waiters.push_back({.id = id, .done = std::move(done)});
    jobs_.push_back(std::move(job));
    if (std::exchange(active_, true)) {
      return id;
    }
  }
  try {
    SubmitNext();
  } catch (...) {
    // The caller sees the failure, so its request is taken out unanswered.
    FetchDone own;
    {
      const std::scoped_lock lock(mutex_);
      for (const std::shared_ptr<Job>& job : jobs_) {
        const auto found = std::ranges::find(job->waiters, id, &Waiter::id);
        if (found != job->waiters.end()) {
          own = std::move(found->done);
          job->waiters.erase(found);
          break;
        }
      }
      std::erase_if(jobs_, [](const std::shared_ptr<Job>& job) { return job->waiters.empty(); });
    }
    AnswerAllWithFailure();
    throw;
  }
  return id;
}

void SymbolDownloader::Cancel(std::uint64_t id) {
  FetchDone done;
  {
    const std::scoped_lock lock(mutex_);
    for (auto job = jobs_.begin(); job != jobs_.end(); ++job) {
      const auto found = std::ranges::find((*job)->waiters, id, &Waiter::id);
      if (found == (*job)->waiters.end()) {
        continue;
      }
      done = std::move(found->done);
      (*job)->waiters.erase(found);
      if ((*job)->waiters.empty()) {
        if ((*job)->running) {
          (*job)->stop.request_stop();  // Its task deletes the partial file and ends.
        } else {
          jobs_.erase(job);
        }
      }
      break;
    }
  }
  if (done) {
    Answer(done, std::unexpected(Cancelled()));
  }
}

void SymbolDownloader::RemoveLeftovers(const SymbolServerConfig& config) {
  // A cache folder that does not exist yet is not made here.
  const Result<native::PrivateFolder> folder =
      detail::OpenCache(config.cache, native::PrivateFolder::Create::kNo, config.chosen, *user_);
  if (!folder) {
    return;
  }
  if (const std::size_t removed = detail::RemoveLeftovers(*folder); removed > 0) {
    log_->Write(LogLevel::kInfo, kComponent,
                std::format(L"{} partial downloads deleted from the symbol cache", removed));
  }
}

void SymbolDownloader::SubmitNext() {
  static_cast<void>(workers_->Submit(workers::Pool::kIo, L"symbol download",
                                     [this](const std::stop_token& stop) { RunOne(stop); }));
}

// Answers the requests present now with a failure: no task can start for them. A request made from
// one of their `done` waits for the next Fetch.
void SymbolDownloader::AnswerAllWithFailure() {
  std::deque<std::shared_ptr<Job>> jobs;
  {
    const std::scoped_lock lock(mutex_);
    jobs.swap(jobs_);
    active_ = false;
  }
  for (const std::shared_ptr<Job>& job : jobs) {
    for (Waiter& waiter : job->waiters) {
      try {
        Answer(waiter.done,
               std::unexpected(Error::Win32(kErrorNotEnoughMemory, L"symbol download")));
      } catch (...) {
        return;  // Out of memory for the error: the rest are destroyed uncalled.
      }
    }
  }
}

void SymbolDownloader::RunOne(const std::stop_token& stop) {
  std::shared_ptr<Job> job;
  {
    const std::scoped_lock lock(mutex_);
    if (jobs_.empty()) {
      active_ = false;
      return;
    }
    job = jobs_.front();
    job->running = true;
  }
  // The next request goes on whatever this one does.
  const auto next = wil::scope_exit([this]() noexcept {
    {
      const std::scoped_lock lock(mutex_);
      active_ = !jobs_.empty();
      if (!active_) {
        return;
      }
    }
    try {
      SubmitNext();
    } catch (...) {
      try {
        AnswerAllWithFailure();
      } catch (...) {
        return;  // The lock failed: the requests wait for the next Fetch.
      }
    }
  });
  Result<FetchedPdb> result = std::unexpected(Cancelled());
  {
    // The shutdown and Cancel both stop the job's own source.
    const std::stop_callback forward(stop, [&job]() noexcept { job->stop.request_stop(); });
    try {
      result = Work(*job, job->stop.get_token());
    } catch (...) {
      result = std::unexpected(Error::Win32(kErrorNotEnoughMemory, L"symbol download"));
    }
  }
  std::deque<Waiter> waiters;
  {
    const std::scoped_lock lock(mutex_);
    std::erase(jobs_, job);
    waiters = std::exchange(job->waiters, {});
  }
  for (Waiter& waiter : waiters) {
    Answer(waiter.done, result);
  }
}

Result<FetchedPdb> SymbolDownloader::Work(const Job& job, const std::stop_token& stop) {
  if (stop.stop_requested()) {
    return std::unexpected(Cancelled());
  }
  Result<native::PrivateFolder> opened = detail::OpenCache(
      job.config.cache, native::PrivateFolder::Create::kIfMissing, job.config.chosen, *user_);
  if (!opened) {
    return std::unexpected(opened.error());
  }
  const auto cache = std::make_shared<const native::PrivateFolder>(*std::move(opened));
  Result<std::optional<FetchedPdb>> found = detail::FindCached(cache, job.pdb);
  if (!found) {
    return std::unexpected(found.error());
  }
  if (*found) {
    return **std::move(found);
  }
  if (job.config.server.empty()) {
    return std::unexpected(
        Error::Win32(kErrorFileNotFound,
                     std::format(L"{} {}: not in the symbol cache, and no symbol server is set",
                                 job.pdb.name, job.pdb.key)));
  }
  return Download(job, cache, stop);
}

Result<FetchedPdb> SymbolDownloader::Download(
    const Job& job, const std::shared_ptr<const native::PrivateFolder>& cache,
    const std::stop_token& stop) {
  const auto started = std::chrono::steady_clock::now();
  std::uint64_t number = 0;
  {
    const std::scoped_lock lock(mutex_);
    number = downloads_++;
  }
  // Created new under a name only QInternals writes; a leftover of a process whose PID repeats
  // fails the create instead of being appended to.
  Result<native::PrivateFile> created =
      cache->NewFile(detail::PartialName(native::CurrentProcessId(), number));
  if (!created) {
    return std::unexpected(created.error());
  }
  std::optional<native::PrivateFile> file(*std::move(created));
  // Deleted when the handle closes, unless it was moved into place and closed.
  const auto remove = wil::scope_exit([&file]() noexcept {
    if (file) {
      [[maybe_unused]] const Result<void> deleted = file->Delete();
    }
  });
  std::uint64_t size = 0;
  const Result<native::HttpsStatus> status =
      transport_->Get(PdbUrl(job.config.server, job.pdb), stop,
                      [&file, &size](std::span<const std::byte> part) -> Result<void> {
                        size += part.size();
                        return file->Write(part);
                      });
  if (!status) {
    return std::unexpected(stop.stop_requested() ? Cancelled() : status.error());
  }
  if (*status == native::HttpsStatus::kNotFound) {
    return std::unexpected(
        Error::Win32(kErrorFileNotFound,
                     std::format(L"{} {}: not on the symbol server", job.pdb.name, job.pdb.key)));
  }
  if (const Result<void> checked = detail::CheckPdb(*file, job.pdb); !checked) {
    log_->Write(LogLevel::kWarn, kComponent,
                L"downloaded PDB not kept: " + checked.error().ToString());
    return std::unexpected(checked.error());
  }
  const Result<native::PrivateFolder> key =
      cache->Child(job.pdb.name, native::PrivateFolder::Create::kIfMissing)
          .and_then([&job](const native::PrivateFolder& name) {
            return name.Child(job.pdb.key, native::PrivateFolder::Create::kIfMissing);
          });
  if (!key) {
    return std::unexpected(key.error());
  }
  if (const Result<void> moved = file->MoveInto(*key, job.pdb.name); !moved) {
    if (!IsInUse(moved.error())) {
      return std::unexpected(moved.error());
    }
    // The PDB in place is held open by another reader, such as DbgHelp in another QInternals: it
    // stays as it is, and is used when it is the one asked for.
    Result<std::optional<FetchedPdb>> there = detail::FindCached(cache, job.pdb);
    if (there && *there) {
      return **std::move(there);
    }
    return std::unexpected(Error::Win32(
        kErrorSharingViolation, std::format(L"{} {}: in use, not replaced ({})", job.pdb.name,
                                            job.pdb.key, moved.error().ToString())));
  }
  // Closed before the reopen below, which shares no write or delete with this handle.
  file.reset();
  const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - started);
  log_->Write(LogLevel::kInfo, kComponent,
              std::format(L"{} {} downloaded: {} bytes in {} ms", job.pdb.name, job.pdb.key, size,
                          took.count()));
  // Opened again by handle, checked and held for the lookup.
  Result<std::optional<FetchedPdb>> held = detail::FindCached(cache, job.pdb);
  if (!held) {
    return std::unexpected(held.error());
  }
  if (!*held) {
    return std::unexpected(Error::Win32(
        kErrorFileNotFound,
        std::format(L"{} {}: gone from the cache after the download", job.pdb.name, job.pdb.key)));
  }
  FetchedPdb fetched = **std::move(held);
  fetched.downloaded = true;
  return fetched;
}

}  // namespace qi::enrich
