#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/process_key.h"
#include "qi/names/handle_name.h"
#include "qi/query/regex_error.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"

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

// What a handle search lists.
struct HandleQuery {
  // Matched without case against a handle's drive form and its NT form; empty matches every
  // named handle.
  std::wstring pattern;
  bool regex = false;  // `pattern` is a regular expression (query::Regex), not a substring.
  std::wstring type;   // One type, compared without case; empty: every type.
  // Also the handles without a name, with the reason when the name could not be read; `pattern`
  // does not filter them.
  bool unnamed = false;
  std::optional<std::uint32_t> pid;  // One process.
  std::wstring process;              // A process name prefix, compared without case.

  friend bool operator==(const HandleQuery&, const HandleQuery&) = default;
};

// One handle a search found.
struct FoundHandle {
  ProcessKey process;
  std::wstring process_name;  // Empty when the process list read after the table lacks it.
  std::uint64_t handle = 0;
  std::wstring type;  // Empty when the type table lacks the index.
  std::uint32_t access = 0;
  std::uint64_t object = 0;  // 0 where the system withholds kernel addresses.
  std::uint32_t attributes = 0;
  std::wstring name;     // Drive, UNC and HKLM forms where the path map has a prefix.
  std::wstring nt_name;  // As the system names it.
  names::NameReason reason = names::NameReason::kNone;
  std::wstring detail;  // names::HandleName::detail.

  friend bool operator==(const FoundHandle&, const FoundHandle&) = default;
};

// Rows found since the previous batch, and the progress.
struct HandleBatch {
  std::vector<FoundHandle> rows;
  std::size_t done = 0;   // Handles named so far.
  std::size_t total = 0;  // Handles to name: those of the query's processes and type.
};

struct HandleSearchResult {
  std::size_t snapshot = 0;  // Handles in the snapshot.
  std::size_t searched = 0;  // Handles of the query's processes and type, all named.
  std::size_t found = 0;     // Rows the batches carried.
  std::size_t pending_io = 0;
  std::vector<std::wstring> types;  // Every type name, sorted.
  std::chrono::system_clock::time_point taken;
};

inline constexpr std::uint32_t kErrorInvalidParameter = 87;  // ERROR_INVALID_PARAMETER

// A column of the handle lists, for their sort.
enum class HandleColumn : std::uint8_t { kProcess, kPid, kHandle, kType, kName, kAccess, kObject };

struct HandleOrder {
  HandleColumn column = HandleColumn::kProcess;
  bool descending = false;
  bool nt_paths = false;  // kName compares FoundHandle::nt_name.

  friend bool operator==(const HandleOrder&, const HandleOrder&) = default;
};

// The indexes of `rows` in `order`: text without case (CompareIgnoringCase), numbers by value, an
// empty text first; stable, so equal rows keep the order found.
[[nodiscard]] std::vector<std::uint32_t> SortHandles(std::span<const FoundHandle> rows,
                                                     const HandleOrder& order);

// One period of HandleService::RunEvery, on the controller thread.
using Tick = std::move_only_function<void(std::uint64_t generation)>;

// The handle search, for the controllers. Called on the controller thread; every result arrives
// there through the Dispatcher.
class HandleService {
 public:
  HandleService() = default;
  HandleService(const HandleService&) = delete;
  HandleService& operator=(const HandleService&) = delete;
  HandleService(HandleService&&) = delete;
  HandleService& operator=(HandleService&&) = delete;
  virtual ~HandleService() = default;

  // Why `pattern` is refused as a regular expression; nullopt when it compiles, and always for a
  // substring. On the calling thread: compiling is bounded by the pattern limits.
  [[nodiscard]] virtual std::optional<query::RegexError> CheckPattern(std::wstring_view pattern,
                                                                      bool regex) const = 0;
  // A handle snapshot on the I/O pool, then a name for each handle of the query's processes and
  // type, tokens last in background mode. Busy when `busy` raises the busy count (Search, Refresh),
  // continuous when it does not or is empty (Auto-refresh, the lower pane). Matching rows arrive in
  // batches through `batches`, at least every 100 ms with the progress, before `done`. Fails with
  // ERROR_INVALID_PARAMETER for a refused pattern, the snapshot's error, or ERROR_CANCELLED after
  // Cancel; a batch already posted still arrives.
  [[nodiscard]] virtual Ticket Search(HandleQuery query, std::uint64_t generation, BusyGuard busy,
                                      Updates<HandleBatch> batches,
                                      Completion<HandleSearchResult> done) = 0;
  // SortHandles over `rows` on the CPU pool. Busy when `busy` raises the busy count, continuous
  // otherwise, as Search.
  [[nodiscard]] virtual Ticket Sort(std::shared_ptr<const std::vector<FoundHandle>> rows,
                                    HandleOrder order, std::uint64_t generation, BusyGuard busy,
                                    Completion<std::vector<std::uint32_t>> done) = 0;
  // Continuous: drops `rows` on the CPU pool, so the last reference to a large result is not
  // released on the controller thread. A refused task (shutdown) drops them on the caller's thread.
  virtual void Discard(std::shared_ptr<const std::vector<FoundHandle>> rows) = 0;
  // Continuous: runs `tick` through the Dispatcher every `period` until the ticket cancels it. A
  // period is skipped while the previous one's post is still being made (Workers::Every).
  [[nodiscard]] virtual Ticket RunEvery(std::chrono::milliseconds period, std::uint64_t generation,
                                        Tick tick) = 0;
};

// What the handle service uses; each pointer outlives the service.
struct HandleContext {
  workers::Workers* workers = nullptr;
  workers::Dispatcher* dispatcher = nullptr;
  LogSink* log = nullptr;
  // The process list choice appends its note to the report (snapshot::ChooseProcessList).
  native::ProbeReport* report = nullptr;
};

// The HandleService over this system, through the sources the probe report allows. Builds the path
// map and the case table, which blocks: call it from a worker. The service stays until Workers'
// shutdown has joined its threads: a queued task uses it.
[[nodiscard]] std::unique_ptr<HandleService> MakeHandleService(const HandleContext& context);

}  // namespace qi::services
