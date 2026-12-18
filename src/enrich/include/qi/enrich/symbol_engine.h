#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <variant>

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/enrich/symbol_downloader.h"
#include "qi/native/kits_feedback.h"
#include "qi/native/symbols.h"
#include "qi/workers/workers.h"

namespace qi::enrich {

// An address in an image file: its full path and the address relative to the image's base.
struct SymbolQuery {
  std::wstring image;
  std::uint32_t rva = 0;
  // The folder that holds the image's PDB, searched after the image's own; empty: the engine's
  // symbol cache, fetched into first when a server is set. A caller that gives a cache folder keeps
  // its FetchedPdb::hold until `done`.
  std::wstring pdb_folder{};
};

using SymbolDone = std::move_only_function<void(Result<native::FoundSymbol>)>;

// Names addresses. Any thread calls it.
class SymbolEngine {
 public:
  SymbolEngine() = default;
  SymbolEngine(const SymbolEngine&) = delete;
  SymbolEngine& operator=(const SymbolEngine&) = delete;
  SymbolEngine(SymbolEngine&&) = delete;
  SymbolEngine& operator=(SymbolEngine&&) = delete;
  virtual ~SymbolEngine() = default;

  [[nodiscard]] virtual const native::SymbolEngineInfo& info() const noexcept = 0;
  // Returns at once. `done` gets the symbol or the failure on an I/O-pool thread, or the reason
  // before Find returns when there is no engine. A request the shutdown overtakes is destroyed
  // with the engine, `done` uncalled. Throws when no thread can start; `done` is then never called,
  // and other requests waiting go on, or get the failure on the calling thread. A request a `done`
  // makes while the failure is being answered waits for the next Find.
  //
  // The PDB is searched for in the image's folder, then in the symbol cache. With a downloader
  // whose config names a server, a PDB in neither is fetched first, once per request; a failed
  // fetch leaves the lookup to the image's exports.
  virtual void Find(SymbolQuery query, SymbolDone done) = 0;
};

// The engine over `session`: BundledDbgHelp, or UnavailableSymbolEngine with the reason when it did
// not open. Logs which at INFO or WARN. One engine at a time per process. After a Find, destroy it
// only once `workers` has shut down: its task can still run after `done`. `downloader`, when given,
// outlives the engine; without one only the image's folder is searched.
[[nodiscard]] std::unique_ptr<SymbolEngine> MakeSymbolEngine(
    Result<native::SymbolSession> session, workers::Workers& workers, LogSink& log,
    SymbolDownloader* downloader = nullptr);

// The feedback setting was read as off before the program started a thread, and nothing was opened.
struct FeedbackOff {};

// What OpenEarlySession did: the session, or the reason it did not open, or FeedbackOff. It has no
// default value, so a session that was dropped does not compile as "off".
using EarlySession = std::variant<Result<native::SymbolSession>, FeedbackOff>;

// Each entry point that will make an engine calls this before it starts a thread. With the Windows
// Kits feedback setting on (native::QueryKitsFeedback), opens the session over the program's folder
// here, since hiding the setting from dbghelp.dll needs the process without other threads; blocks
// on file reads then.
[[nodiscard]] EarlySession OpenEarlySession();

// A session over the program's folder once threads run, `now` being the setting read again: with
// kOn it fails with ERROR_INVALID_STATE, since the setting cannot be hidden any more.
[[nodiscard]] Result<native::SymbolSession> OpenLateSession(native::KitsFeedback now);

// The program's engine, from `early` or, for FeedbackOff, from OpenLateSession: call it from a
// worker.
[[nodiscard]] std::unique_ptr<SymbolEngine> MakeProgramSymbolEngine(
    EarlySession early, workers::Workers& workers, LogSink& log,
    SymbolDownloader* downloader = nullptr);

}  // namespace qi::enrich
