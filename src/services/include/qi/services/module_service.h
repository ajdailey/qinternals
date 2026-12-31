#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/process_key.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/values.h"
#include "qi/query/regex_error.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/snapshot/module_snapshot.h"
#include "qi/workers/process_reads.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::enrich {
class Enricher;
}  // namespace qi::enrich

namespace qi::native {
struct ProbeReport;
}  // namespace qi::native

namespace qi::workers {
class Dispatcher;
class Workers;
}  // namespace qi::workers

namespace qi::services {

// The signature and the version of each row's file.
struct ModuleCheck {
  // kOnline asks the certificates' servers for revocation data and missing issuer certificates;
  // kCacheOnly makes no network request.
  native::RevocationMode revocation = native::RevocationMode::kOnline;
  // Only rows without a verified signature, one whose revocation status is unknown and a row
  // without a file among them.
  bool unverified_only = false;
  // The user asked for this search: its checks go first, and files on a share are opened. Without
  // it they are lazy (enrich::FileRequest::priority): a file on a share is Verdict::kNotChecked.
  bool asked = true;

  [[nodiscard]] bool asks_servers() const noexcept {
    return revocation == native::RevocationMode::kOnline;
  }

  friend bool operator==(const ModuleCheck&, const ModuleCheck&) = default;
};

// What a module search lists.
struct ModuleQuery {
  // Matched without case against a row's drive-form path and its NT path; empty matches every
  // row.
  std::wstring pattern;
  bool regex = false;                // `pattern` is a regular expression (query::Regex).
  std::optional<std::uint32_t> pid;  // One process.
  std::wstring process;              // A process name prefix, compared without case.
  // Also data views and images mapped as resources; without them, only executable images.
  bool mapped_views = true;
  // Only images moved off a preferred base their file does not allow them to leave
  // (Relocation::kForced); one ASLR moved is left out.
  bool relocated_only = false;
  // Also a row per process whose modules could not be read (FoundModule::failure), while no
  // pattern and no relocated_only filters the rows: such a row has nothing to match.
  bool failed_processes = false;
  // snapshot::ModuleScope::share_headers: qi modules sets it; the GUI's queries, some of which
  // start by themselves, do not.
  bool share_headers = false;
  // snapshot::ModuleScope::views_reuse: the Modules tab's Auto-refresh interval, the lower pane's
  // process list update interval.
  std::chrono::milliseconds views_reuse{0};
  // Reads FoundModule::facts, files on a share included: the search then takes as long as the
  // checks. Not read without it. Such a search holds an I/O worker (workers::Config::io_threads)
  // while it waits, and its answers need another one: as many at once as there are I/O workers wait
  // for each other until canceled.
  std::optional<ModuleCheck> check{};

  friend bool operator==(const ModuleQuery&, const ModuleQuery&) = default;
};

// One module a search found, or one process whose modules could not be read.
struct FoundModule {
  snapshot::ModuleRow row;
  std::wstring process_name;
  // The drive form: the loader path, else the NT path through the path map.
  std::wstring path;
  // The mapped file's display form when `path` names another file, which a process can bring about:
  // it writes its loader list. Empty when both are one file. The facts are those of the mapped one.
  std::wstring mapped_file{};
  // The mapped file as a drive or UNC path, for the shell: the NT path through the path map, since
  // a 32-bit process's loader path can name the 64-bit file beside its own; else the loader path.
  // Empty when neither is such a path.
  std::wstring file{};
  // Why the process's modules could not be read; `row` then holds the process alone.
  std::wstring failure{};
  bool drivers_withheld = false;  // ModuleFailure::drivers_withheld.
  // The signature and version of the file, for a query with a check; null for a row without a
  // file. Rows of one path share one object, and == compares the pointer.
  std::shared_ptr<const enrich::FileFacts> facts{};

  friend bool operator==(const FoundModule&, const FoundModule&) = default;
};

// A process whose region walk failed, or System when its driver list failed.
struct ModuleFailure {
  ProcessKey process;
  std::wstring process_name;
  std::wstring error;
  bool drivers_withheld = false;  // snapshot::ModuleProcess::drivers_withheld.

  friend bool operator==(const ModuleFailure&, const ModuleFailure&) = default;
};

// What a search's rows leave out of System's mapped files.
struct SystemViewsNote {
  snapshot::SystemViewsRead read = snapshot::SystemViewsRead::kRead;
  std::wstring error{};     // Of kFailed.
  std::size_t unnamed = 0;  // Left out for want of a name.

  friend bool operator==(const SystemViewsNote&, const SystemViewsNote&) = default;
};

// A column of the module lists, for their sort.
enum class ModuleColumn : std::uint8_t {
  kProcess,
  kPid,
  kBase,
  kSize,
  kKind,
  kPath,
  kArchitecture,
  kRelocation,
  kLoadCount,
  kLoadReason,
  // The facts a search with a check gave: files without a trusted signature by verdict, then the
  // others by signer.
  kVerified,
};

struct ModuleOrder {
  ModuleColumn column = ModuleColumn::kProcess;
  bool descending = false;
  bool nt_paths = false;  // kPath compares ModuleRow::nt_path where the row has one.

  friend bool operator==(const ModuleOrder&, const ModuleOrder&) = default;
};

// The indexes of `rows` in `order`: text without case (CompareIgnoringCase), numbers by value, a
// missing value first; stable, so equal rows keep their order.
[[nodiscard]] std::vector<std::uint32_t> SortModules(std::span<const FoundModule> rows,
                                                     const ModuleOrder& order);
// The indexes of `rows` by process, then base; rows of one process and base keep their order.
[[nodiscard]] std::vector<std::uint32_t> IndexByBase(std::span<const FoundModule> rows);
// The rows of `process` at `base`, through `by_base`, the IndexByBase of `rows`: their indexes in
// row order.
[[nodiscard]] std::span<const std::uint32_t> RowsAt(std::span<const FoundModule> rows,
                                                    std::span<const std::uint32_t> by_base,
                                                    const ProcessKey& process, std::uint64_t base);

struct ModuleSearchResult {
  std::shared_ptr<const std::vector<FoundModule>> rows;  // By PID, then base.
  std::size_t modules = 0;                               // Rows but those of a failed process.
  std::vector<std::uint32_t> order{};                    // SortModules; empty without an order.
  std::size_t processes = 0;                             // Processes in the scope.
  std::vector<ModuleFailure> failures;
  // Default where System is not in the scope or has a failure, or the query lists no mapped view.
  SystemViewsNote system_views{};
  std::chrono::system_clock::time_point taken;
  // IndexByBase of `rows`, built on the search's worker: the controller finds a row by its process
  // and base without a pass over the rows on the UI thread.
  std::vector<std::uint32_t> by_base{};
};

// How far the checks of a search are.
struct ModuleCheckProgress {
  std::size_t checked = 0;
  std::size_t files = 0;  // Distinct files; 0 before the first is asked for.

  friend bool operator==(const ModuleCheckProgress&, const ModuleCheckProgress&) = default;
};
// How often a search reports it.
inline constexpr std::chrono::milliseconds kCheckProgressInterval{100};

// The module search, for the controllers. Called on the controller thread; every result arrives
// there through the Dispatcher.
class ModuleService {
 public:
  ModuleService() = default;
  ModuleService(const ModuleService&) = delete;
  ModuleService& operator=(const ModuleService&) = delete;
  ModuleService(ModuleService&&) = delete;
  ModuleService& operator=(ModuleService&&) = delete;
  virtual ~ModuleService() = default;

  // Why `pattern` is refused as a regular expression; nullopt when it compiles, and always for a
  // substring.
  [[nodiscard]] virtual std::optional<query::RegexError> CheckPattern(std::wstring_view pattern,
                                                                      bool regex) const = 0;
  // A module snapshot of the query's processes on the I/O pool (snapshot::ModuleSnapshotter),
  // filtered by the query and sorted by `order` when there is one. Busy when `busy` raises the
  // busy count (Search, Refresh), continuous when it does not or is empty (Auto-refresh, the lower
  // pane). With a check, the task waits for the facts of every file (enrich::Enricher), and
  // `progress`, which may be empty, gets a changed count once per kCheckProgressInterval. Fails
  // with ERROR_INVALID_PARAMETER for a refused pattern, the snapshot's error, or ERROR_CANCELLED
  // after Cancel.
  [[nodiscard]] virtual Ticket Search(ModuleQuery query, std::optional<ModuleOrder> order,
                                      std::uint64_t generation, BusyGuard busy,
                                      Updates<ModuleCheckProgress> progress,
                                      Completion<ModuleSearchResult> done) = 0;
  // Busy: SortModules over `rows` on the CPU pool. `busy` must raise the busy count.
  [[nodiscard]] virtual Ticket Sort(std::shared_ptr<const std::vector<FoundModule>> rows,
                                    ModuleOrder order, std::uint64_t generation, BusyGuard busy,
                                    Completion<std::vector<std::uint32_t>> done) = 0;
  // Continuous: drops `rows` on the CPU pool, as HandleService::Discard.
  virtual void Discard(std::shared_ptr<const std::vector<FoundModule>> rows) = 0;
  // Continuous: runs `tick` through the Dispatcher every `period`, as HandleService::RunEvery.
  [[nodiscard]] virtual Ticket RunEvery(std::chrono::milliseconds period, std::uint64_t generation,
                                        Tick tick) = 0;
};

// What the module service uses; each pointer outlives the service.
struct ModuleContext {
  workers::Workers* workers = nullptr;
  workers::Dispatcher* dispatcher = nullptr;
  LogSink* log = nullptr;
  // The process list choice appends its note to the report (snapshot::ChooseProcessList).
  native::ProbeReport* report = nullptr;
  enrich::Enricher* enricher = nullptr;          // The program's one, for a query with a check.
  std::shared_ptr<workers::ProcessReads> reads;  // The loader lists' reads.
};

// The ModuleService over this system, through the sources the probe report allows. Builds the path
// map and the case table, which blocks: call it from a worker. The service stays until Workers'
// shutdown has joined its threads: a queued task uses it.
[[nodiscard]] std::unique_ptr<ModuleService> MakeModuleService(const ModuleContext& context);

}  // namespace qi::services
