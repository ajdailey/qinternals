#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qi/query/regex_error.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/snapshot/module_snapshot.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::native {
struct ProbeReport;
}  // namespace qi::native

namespace qi::workers {
class Dispatcher;
class Workers;
}  // namespace qi::workers

namespace qi::services {

// What a module search lists.
struct ModuleQuery {
  // Matched without case against a row's drive-form path and its NT path; empty matches every
  // row.
  std::wstring pattern;
  bool regex = false;                // `pattern` is a regular expression (query::Regex).
  std::optional<std::uint32_t> pid;  // One process.
  std::wstring process;              // A process name prefix, compared without case.

  friend bool operator==(const ModuleQuery&, const ModuleQuery&) = default;
};

// One module a search found.
struct FoundModule {
  snapshot::ModuleRow row;
  std::wstring process_name;
  // The drive form: the loader path, else the NT path through the path map.
  std::wstring path;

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

struct ModuleSearchResult {
  std::shared_ptr<const std::vector<FoundModule>> rows;  // By PID, then base.
  std::size_t processes = 0;                             // Processes in the scope.
  std::vector<ModuleFailure> failures;
  std::chrono::system_clock::time_point taken;
};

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
  // filtered by the pattern. Busy when `busy` raises the busy count. Fails with
  // ERROR_INVALID_PARAMETER for a refused pattern, the snapshot's error, or ERROR_CANCELLED after
  // Cancel.
  [[nodiscard]] virtual Ticket Search(ModuleQuery query, std::uint64_t generation, BusyGuard busy,
                                      Completion<ModuleSearchResult> done) = 0;
};

// What the module service uses; each pointer outlives the service.
struct ModuleContext {
  workers::Workers* workers = nullptr;
  workers::Dispatcher* dispatcher = nullptr;
  LogSink* log = nullptr;
  // The process list choice appends its note to the report (snapshot::ChooseProcessList).
  native::ProbeReport* report = nullptr;
};

// The ModuleService over this system, through the sources the probe report allows. Builds the path
// map and the case table, which blocks: call it from a worker. The service stays until Workers'
// shutdown has joined its threads: a queued task uses it.
[[nodiscard]] std::unique_ptr<ModuleService> MakeModuleService(const ModuleContext& context);

}  // namespace qi::services
