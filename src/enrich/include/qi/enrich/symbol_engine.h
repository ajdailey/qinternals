#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/enrich/symbol_downloader.h"
#include "qi/native/symbol_helper.h"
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
  //
  // The files are read in a helper process. A file that ends it fails, as does every later request
  // for that file in this run.
  virtual void Find(SymbolQuery query, SymbolDone done) = 0;
};

// Starts a helper process for lookups (native::SymbolHelper::Start, or a test's).
using StartSymbolHelper = std::function<Result<std::unique_ptr<native::SymbolHelper>>()>;

// The engine whose lookups run in helpers from `start`, `dlls` naming what they load; or
// UnavailableSymbolEngine with the reason when there are no DLLs. Logs which at INFO or WARN. After
// a Find, destroy it only once `workers` has shut down: its task can still run after `done`.
// `downloader`, when given, outlives the engine; without one only the image's folder is searched.
[[nodiscard]] std::unique_ptr<SymbolEngine> MakeSymbolEngine(
    const Result<native::SymbolDlls>& dlls, StartSymbolHelper start, workers::Workers& workers,
    LogSink& log, SymbolDownloader* downloader = nullptr);

// The program's engine, over the DLLs in its folder. Blocks on file reads: call it from a worker.
[[nodiscard]] std::unique_ptr<SymbolEngine> MakeProgramSymbolEngine(
    native::HelperProgram program, workers::Workers& workers, LogSink& log,
    SymbolDownloader* downloader = nullptr);

}  // namespace qi::enrich
