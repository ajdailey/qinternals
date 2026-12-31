#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/enrich/symbol_engine.h"
#include "qi/native/performance_clock.h"
#include "qi/native/symbol_helper.h"
#include "qi/workers/workers.h"

namespace qi::enrich {

inline constexpr std::chrono::seconds kLookupBound{60};
inline constexpr std::chrono::seconds kHelperIdle{60};
inline constexpr std::chrono::seconds kIdleLook{5};
inline constexpr std::size_t kMostHelperFailures = 16;

struct HelperBounds {
  std::chrono::milliseconds lookup = kLookupBound;  // One lookup, both tries.
  std::chrono::milliseconds idle = kHelperIdle;     // From a lookup to the helper's end.
  std::chrono::milliseconds look = kIdleLook;       // Between two looks at `idle`.
  // Unexpected ends of a helper and failed starts, in one run; after the last, no lookup is made.
  std::size_t failures = kMostHelperFailures;
};

// The clock of HelperBounds::lookup and idle.
using HelperClock = std::function<native::AwakeTime()>;

// Symbol lookups through two helper processes (native::SymbolHelper), one for each
// native::ImageOrigin, so that a file which takes its helper over cannot choose the names shown for
// files of the other origin. Each is started by the first lookup that needs it and ended once it
// has been idle.
//
// A helper that crashes, does not answer in time, sends a broken reply or runs out of memory is
// ended, and an earlier file of the same helper can be the cause:
//
// - A file alone in its helper that had the request is to blame, for a timeout only when it had
//   nearly the whole bound: it is refused, known by its identity, for the rest of the run.
// - Any other lookup is made once more in a new helper, with the time that is left. A timeout is
//   not: it fails, and the file's next lookup has a new helper to itself.
//
// Every end but the planned ones (idle, shutdown, a helper made way for such a file) counts toward
// HelperBounds::failures, for both helpers together, whether a file is blamed or not. A
// helper whose start left no time is not asked and serves the next lookup.
//
// Owned by shared_ptr: the timer and the shutdown step hold it. After Stop nothing starts.
class HelperLookups : public std::enable_shared_from_this<HelperLookups> {
 public:
  // Stop runs at step 2 of the shutdown.
  [[nodiscard]] static std::shared_ptr<HelperLookups> Make(StartSymbolHelper start,
                                                           workers::Workers& workers, LogSink& log,
                                                           const HelperBounds& bounds = {},
                                                           HelperClock now = native::AwakeNow);

  // Names the address on a worker thread, one call at a time. `query.pdb_folder` is not read:
  // `pdb_folder` is the one searched, held by the caller until the return.
  [[nodiscard]] Result<native::FoundSymbol> Find(const SymbolQuery& query,
                                                 std::wstring_view pdb_folder);
  // Ends the helpers and a Find that waits for one. Any thread.
  void Stop() noexcept;

 private:
  using Helper = std::shared_ptr<native::SymbolHelper>;

  HelperLookups(StartSymbolHelper start, workers::Workers& workers, LogSink& log,
                const HelperBounds& bounds, HelperClock now)
      : start_(std::move(start)),
        workers_(&workers),
        log_(&log),
        bounds_(bounds),
        now_(std::move(now)) {}

  // The helper of one origin. Its members are guarded by mutex_.
  struct Slot {
    Helper helper;
    bool in_use = false;
    native::AwakeTime last_use{};
    std::optional<native::FileKey> first_file;  // The first one this helper was asked about.
    bool several_files = false;
  };
  struct Taken {
    Helper helper;
    bool only_this_file = false;  // The helper was asked about no other file.
  };
  struct Tried {
    Result<native::FoundSymbol> result;
    bool failed = false;  // The helper failed and has been dropped, or was not ready in time.
    bool asked = false;   // It had the request and a session.
    bool blame = false;   // No other file and no short time can be the cause.
    bool retry = false;
  };

  [[nodiscard]] Slot& SlotOf(native::ImageOrigin origin) noexcept {
    return origin == native::ImageOrigin::kSystem ? system_ : other_;
  }
  // One try in the image's helper, until `deadline`.
  [[nodiscard]] Tried Try(const native::SymbolLookup& lookup, native::AwakeTime deadline);
  // The slot's running helper, or a new one; marks it in use.
  [[nodiscard]] Result<Taken> Take(const native::SymbolImage& image);
  // The helper's idle time runs from `now`. `answered` is the file it replied about; null for none.
  void Release(Slot& slot, native::AwakeTime now, const native::FileKey* answered) noexcept;
  // Ends the slot's helper, which failed, and counts the end.
  void Drop(Slot& slot) noexcept;
  // Logs the failed lookup and notes what follows for `file`.
  [[nodiscard]] Error Fail(const Tried& tried, const native::FileKey& file);
  // Ends each helper that has been idle.
  void EndIdle();
  // Counts an unexpected end or a failed start; the last one is logged.
  void CountEnd() noexcept;
  // Whether lookups go on: neither the shutdown nor the last failure has come.
  [[nodiscard]] bool GoesOn();

  const StartSymbolHelper start_;
  workers::Workers* const workers_;
  LogSink* const log_;
  const HelperBounds bounds_;
  const HelperClock now_;

  std::mutex mutex_;  // Guards the members below; not held while a helper starts or is asked.
  Slot system_;
  Slot other_;
  bool stopped_ = false;
  std::optional<workers::TimerHandle> timer_;  // While a helper runs.
  std::set<native::FileKey> refused_;
  std::set<native::FileKey> alone_next_;  // Their next lookup gets a helper no other file used.
  std::size_t failures_ = 0;
};

}  // namespace qi::enrich
