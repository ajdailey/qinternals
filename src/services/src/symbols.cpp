#include "symbols.h"

#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "delivering_task.h"
#include "delivery.h"
#include "launch_calls.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/enrich/symbol_downloader.h"
#include "qi/enrich/symbol_engine.h"
#include "qi/enrich/symbol_server.h"
#include "qi/log/log.h"
#include "qi/native/private_folder.h"
#include "qi/native/symbols.h"
#include "qi/settings/location.h"
#include "qi/settings/settings.h"
#include "qi/workers/workers.h"

namespace qi::services {

static_assert(kMicrosoftSymbolServer == enrich::kMicrosoftSymbolServer);

namespace {

using detail::DeliveringTask;
using detail::TicketOf;

constexpr std::wstring_view kComponent = L"services";
constexpr std::uint32_t kErrorCancelled = 1223;   // ERROR_CANCELLED
constexpr std::uint32_t kErrorNotSupported = 50;  // ERROR_NOT_SUPPORTED
constexpr std::wstring_view kSymbolsFolder = L"Symbols";

// One answer a worker waits for, given by another thread through Done.
template <typename T>
class Awaited {
 public:
  [[nodiscard]] std::move_only_function<void(Result<T>)> Done() {
    return [state = state_](Result<T> result) {
      {
        const std::scoped_lock lock(state->mutex);
        state->result = std::move(result);
      }
      state->arrived.notify_all();
    };
  }

  // The answer; ERROR_CANCELLED when `stop` is requested first.
  [[nodiscard]] Result<T> Wait(const std::stop_token& stop) {
    std::unique_lock lock(state_->mutex);
    if (!state_->arrived.wait(lock, stop, [this] { return state_->result.has_value(); })) {
      return std::unexpected(Error::Win32(kErrorCancelled, L"symbol test canceled"));
    }
    return *std::move(state_->result);
  }

 private:
  struct State {
    std::mutex mutex;
    std::condition_variable_any arrived;
    std::optional<Result<T>> result;
  };
  std::shared_ptr<State> state_ = std::make_shared<State>();
};

// `error` with `host` before its operation, for the dialog.
[[nodiscard]] Error Named(const Error& error, const std::wstring& host) {
  std::wstring operation = std::format(L"{}: {}", host, error.operation());
  switch (error.kind()) {
    case ErrorKind::kNtStatus:
      return Error::NtStatus(std::bit_cast<std::int32_t>(error.code()), std::move(operation));
    case ErrorKind::kHResult:
      return Error::HResult(std::bit_cast<std::int32_t>(error.code()), std::move(operation));
    case ErrorKind::kWin32:
      break;
  }
  return Error::Win32(error.code(), std::move(operation));
}

static_assert(kErrorCacheNotCreated == native::PrivateFolder::kCannotMake);

// Worker: the PDB of ntdll.dll fetched with `choice`, and NtClose named from it.
[[nodiscard]] Result<SymbolTestResult> RunTest(enrich::SymbolDownloader& downloader,
                                               enrich::SymbolEngine& engine,
                                               const SymbolChoice& choice, bool chosen_cache,
                                               const std::stop_token& stop) {
  const auto started = std::chrono::steady_clock::now();
  const Result<native::ImageAddress> ntclose = native::ExportAddress(L"ntdll.dll", "NtClose");
  if (!ntclose) {
    return std::unexpected(ntclose.error());
  }
  Result<enrich::PdbKey> pdb = enrich::ReadPdbKey(ntclose->image);
  if (!pdb) {
    return std::unexpected(pdb.error());
  }
  const std::wstring pdb_name = pdb->name;
  Awaited<enrich::FetchedPdb> fetch;
  const std::uint64_t id = downloader.Fetch(
      *std::move(pdb), {.server = choice.server, .cache = choice.cache, .chosen = chosen_cache},
      fetch.Done());
  Result<enrich::FetchedPdb> fetched = std::unexpected(Error::Win32(kErrorCancelled, L""));
  {
    const std::stop_callback cancel(stop, [&downloader, id] { downloader.Cancel(id); });
    fetched = fetch.Wait(stop);
  }
  if (!fetched) {
    return std::unexpected(fetched.error());
  }
  Awaited<native::FoundSymbol> lookup;
  // The hold goes with the request, so a Test stopped while the lookup waits still keeps the PDB
  // held until DbgHelp has read it.
  engine.Find({.image = ntclose->image, .rva = ntclose->rva, .pdb_folder = fetched->folder},
              [done = lookup.Done(), hold = fetched->hold](
                  Result<native::FoundSymbol> result) mutable { done(std::move(result)); });
  const Result<native::FoundSymbol> found = lookup.Wait(stop);
  if (!found) {
    return std::unexpected(found.error());
  }
  std::wstring symbol = found->name;
  if (found->offset != 0) {
    symbol += std::format(L"+0x{:X}", found->offset);
  }
  return SymbolTestResult{.symbol = std::move(symbol),
                          .pdb = pdb_name,
                          .size = fetched->size,
                          .downloaded = fetched->downloaded,
                          .took = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - started)};
}

// `current` with the symbols. keys of `choice`: none for no server, none for the default cache.
[[nodiscard]] settings::Settings WithSymbolChoice(const settings::Settings& current,
                                                  const SymbolChoice& choice,
                                                  const std::wstring& fallback) {
  const settings::Settings server =
      choice.server.empty() ? current.WithoutValue(settings::kSymbolServerKey)
                            : current.WithValue(settings::kSymbolServerKey, choice.server);
  return choice.cache == fallback ? server.WithoutValue(settings::kSymbolCacheKey)
                                  : server.WithValue(settings::kSymbolCacheKey, choice.cache);
}

class ShellSymbolService final : public SymbolService {
 public:
  ShellSymbolService(ShellContext context, std::shared_ptr<detail::SharedSettings> shared,
                     detail::LaunchCalls launch)
      : context_(std::move(context)),
        launch_(std::move(launch)),
        shared_(std::move(shared)),
        default_cache_(DefaultSymbolCache(context_.location)),
        choice_(SymbolChoiceOf(shared_->current(), context_.location)) {}

  [[nodiscard]] SymbolChoice choice() const override { return choice_; }
  [[nodiscard]] std::wstring default_cache() const override { return default_cache_; }

  void Apply(const SymbolChoice& choice) override {
    if (CheckSymbolChoice(choice)) {
      return;
    }
    choice_ = choice;
    if (context_.downloader != nullptr) {
      context_.downloader->Configure({.server = choice.server,
                                      .cache = choice.cache,
                                      .chosen = choice.cache != default_cache_});
    }
    shared_->Change(
        [chosen = choice, fallback = default_cache_](const settings::Settings& current) {
          return WithSymbolChoice(current, chosen, fallback);
        });
  }

  // Each task states its site's busy kind in the Delivery it builds (BusyCoverageTest).
  Ticket Test(SymbolChoice choice, std::uint64_t generation, BusyGuard busy,
              Completion<SymbolTestResult> done) override {
    const bool chosen_folder = choice.cache != default_cache_;
    return TicketOf(context_.workers->Submit(
        workers::Pool::kIo, L"symbol test",
        DeliveringTask(
            std::make_unique<detail::Delivery<SymbolTestResult>>(
                *context_.dispatcher, workers::TaskName(L"symbol test result"), generation,
                std::move(busy), Busy::kBusy, std::move(done)),
            [context = context_, chosen_cache = chosen_folder,
             chosen = std::move(choice)](const std::stop_token& stop) -> Result<SymbolTestResult> {
              if (context.downloader == nullptr || context.engine == nullptr) {
                return std::unexpected(
                    Error::Win32(kErrorNotSupported, L"symbol test: no symbol engine"));
              }
              Result<SymbolTestResult> result =
                  RunTest(*context.downloader, *context.engine, chosen, chosen_cache, stop);
              if (!result && result.error().code() != kErrorCancelled) {
                // The log names no server; the dialog shows the host to the user.
                context.log->Write(LogLevel::kWarn, kComponent,
                                   L"symbol test failed: " + result.error().ToString());
                if (!chosen.server.empty()) {
                  return std::unexpected(Named(result.error(), enrich::HostOf(chosen.server)));
                }
              }
              return result;
            })));
  }

  Ticket ClearCache(std::wstring cache, std::uint64_t generation, BusyGuard busy,
                    Completion<SymbolCacheCleared> done) override {
    const bool chosen_folder = cache != default_cache_;
    return TicketOf(context_.workers->Submit(
        workers::Pool::kIo, L"clear symbol cache",
        DeliveringTask(
            std::make_unique<detail::Delivery<SymbolCacheCleared>>(
                *context_.dispatcher, workers::TaskName(L"clear symbol cache result"), generation,
                std::move(busy), Busy::kBusy, std::move(done)),
            [log = context_.log, chosen = chosen_folder,
             folder = std::move(cache)](const std::stop_token& stop) -> Result<SymbolCacheCleared> {
              const Result<enrich::CacheCleared> cleared =
                  enrich::ClearSymbolCache(folder, chosen, stop);
              if (!cleared) {
                return std::unexpected(cleared.error());
              }
              log->Write(LogLevel::kInfo, kComponent,
                         std::format(L"symbol cache cleared: {} files deleted, {} in use",
                                     cleared->removed, cleared->kept));
              return SymbolCacheCleared{.removed = cleared->removed, .kept = cleared->kept};
            })));
  }

  Ticket OpenCache(std::wstring cache, std::uint64_t generation, BusyGuard busy,
                   Completion<void> done) override {
    const bool chosen_folder = cache != default_cache_;
    return TicketOf(context_.workers->Dedicated(
        L"open-symbol-cache",
        DeliveringTask(std::make_unique<detail::Delivery<void>>(
                           *context_.dispatcher, workers::TaskName(L"open symbol cache result"),
                           generation, std::move(busy), Busy::kBusy, std::move(done)),
                       [log = context_.log, launch = launch_, chosen = chosen_folder,
                        folder = std::move(cache)](const std::stop_token& stop) -> Result<void> {
                         Result<void> opened = enrich::PrepareSymbolCache(folder, chosen)
                                                   .and_then([&](const std::wstring& path) {
                                                     return launch.Open(path, stop);
                                                   });
                         if (!opened && !stop.stop_requested()) {
                           log->Write(LogLevel::kWarn, kComponent,
                                      L"symbol cache not opened: " + opened.error().ToString());
                         }
                         return opened;
                       })));
  }

 private:
  ShellContext context_;
  detail::LaunchCalls launch_;
  std::shared_ptr<detail::SharedSettings> shared_;
  std::wstring default_cache_;
  SymbolChoice choice_;  // Controller thread only.
};

}  // namespace

std::optional<SymbolChoiceProblem> CheckSymbolChoice(const SymbolChoice& choice) {
  if (const std::optional<enrich::ServerUrlProblem> url = enrich::CheckServerUrl(choice.server)) {
    switch (*url) {
      case enrich::ServerUrlProblem::kNotHttps:
        return SymbolChoiceProblem::kNotHttps;
      case enrich::ServerUrlProblem::kNoHost:
        return SymbolChoiceProblem::kNoHost;
      case enrich::ServerUrlProblem::kCredentials:
        return SymbolChoiceProblem::kCredentials;
      case enrich::ServerUrlProblem::kQuery:
        return SymbolChoiceProblem::kQuery;
      case enrich::ServerUrlProblem::kFragment:
        return SymbolChoiceProblem::kFragment;
      case enrich::ServerUrlProblem::kCharacter:
        return SymbolChoiceProblem::kUrlCharacter;
    }
  }
  if (const std::optional<enrich::CacheFolderProblem> cache =
          enrich::CheckCacheFolder(choice.cache)) {
    return *cache == enrich::CacheFolderProblem::kCharacter ? SymbolChoiceProblem::kCacheCharacter
                                                            : SymbolChoiceProblem::kCacheNotLocal;
  }
  return std::nullopt;
}

std::wstring DefaultSymbolCache(const settings::SettingsLocation* location) {
  if (location == nullptr) {
    return {};
  }
  const std::wstring& folder = location->folder();
  return folder.ends_with(L'\\') ? folder + std::wstring(kSymbolsFolder)
                                 : std::format(L"{}\\{}", folder, kSymbolsFolder);
}

SymbolChoice SymbolChoiceOf(const settings::Settings& settings,
                            const settings::SettingsLocation* location) {
  SymbolChoice choice{.server = settings.Value(settings::kSymbolServerKey).value_or(L""),
                      .cache = settings.Value(settings::kSymbolCacheKey).value_or(L"")};
  // A value edited into the file that Options > Symbols would refuse reads as its default.
  if (enrich::CheckServerUrl(choice.server)) {
    choice.server.clear();
  }
  if (choice.cache.empty() || enrich::CheckCacheFolder(choice.cache)) {
    choice.cache = DefaultSymbolCache(location);
  }
  return choice;
}

namespace detail {

std::unique_ptr<SymbolService> MakeSymbolService(const ShellContext& context,
                                                 std::shared_ptr<SharedSettings> shared,
                                                 LaunchCalls launch) {
  return std::make_unique<ShellSymbolService>(context, std::move(shared), std::move(launch));
}

}  // namespace detail
}  // namespace qi::services
