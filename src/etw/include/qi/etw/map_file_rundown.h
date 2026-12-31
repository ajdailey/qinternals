#pragma once

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/native/etw_calls.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::etw {

// A file view mapped in a process when the rundown ran.
struct MappedView {
  std::uint32_t pid = 0;
  std::uint64_t base = 0;
  std::uint64_t size = 0;
  std::uint64_t file_key = 0;
  bool name_event = false;  // A name event had the file key, with a name or an empty one.
  bool image_name = false;  // `nt_path` is an image event's, not the name event's.
  // The NT path; empty when the events name no file. A file key freed and reused around a name
  // event can still give another file's: compare the file's identity before acting on it.
  std::wstring nt_path{};

  friend bool operator==(const MappedView&, const MappedView&) = default;
};

inline constexpr std::size_t kOpcodes = 256;

// The smallest and largest payload, in bytes, of the events of one kind; 0 without one.
struct PayloadSizes {
  std::size_t smallest = 0;
  std::size_t largest = 0;
};

struct ProviderEvents {
  native::Guid provider{};
  std::uint64_t events = 0;
};

// The two names of one file key: its image's, which stands, and its name event's.
struct NameConflict {
  std::wstring image{};
  std::wstring event{};

  friend bool operator==(const NameConflict&, const NameConflict&) = default;
};
inline constexpr std::size_t kMostNameConflicts = 8;

// What one rundown delivered and lost.
struct RundownCounts {
  // FileIo events by opcode: 39 (MapFileDCStart) one per view, 40 (MapFileDCEnd) one per view still
  // mapped at the stop, 0, 32 and 36 the file names, 35 a name's delete.
  std::array<std::uint64_t, kOpcodes> file_io{};
  PayloadSizes name_sizes{};             // Payloads of Name (0),
  PayloadSizes file_create_sizes{};      // FileCreate (32),
  PayloadSizes file_rundown_sizes{};     // and FileRundown (36) events.
  std::vector<ProviderEvents> others{};  // Every other event class, Image included.
  std::uint64_t image_starts = 0;        // Image start-rundown events (opcode 3).
  std::uint64_t views_named_by_event = 0;
  std::uint64_t views_named_by_image = 0;
  // Views left unnamed for want of an end event: their file key has a name.
  std::uint64_t views_without_end = 0;
  std::uint64_t keys_with_two_images = 0;  // File keys left unnamed: two images name them apart.
  std::uint64_t keys_image_not_event = 0;  // Keys whose image name stands over the name event's.
  // The first kMostNameConflicts of those, by key. Not in ToText: they are paths of the user's
  // files.
  std::vector<NameConflict> name_conflicts{};
  std::uint64_t view_keys = 0;           // Distinct file keys of the views,
  std::uint64_t keys_without_name = 0;   // and those with no named view.
  std::uint64_t decode_failures = 0;     // Map, name and image events that did not decode,
  std::optional<Error> first_failure{};  // and the first one's error.
  std::uint64_t lost_notices = 0;        // RT_LostEvent events.
  // The stop call's counters; nullopt when the stop did not return them.
  std::optional<native::EtwLosses> losses{};
  std::chrono::milliseconds start_to_stop{0};
  std::chrono::milliseconds stop_to_drained{0};

  // Nothing was lost or failed to decode, as far as the session reports it, and at least one map
  // event and one image start event arrived. Views without a name and a run with few FileRundown
  // events are normal: they do not count.
  [[nodiscard]] bool Complete() const;
  [[nodiscard]] std::uint64_t FileIoEvents(std::uint8_t opcode) const { return file_io.at(opcode); }
};

// The counts and times on one line, for the log.
[[nodiscard]] std::wstring ToText(const RundownCounts& counts);

// A rundown's views, with what it lost: `views` is short or lacks names when `counts` is not
// Complete.
struct RundownViews {
  std::vector<MappedView> views{};
  RundownCounts counts{};
};

// The rundown session: kind "rundown", system logger, VAMAP for the views, IMAGE_LOAD for the image
// events; FILE_IO, FILE_IO_INIT, DISK_FILE_IO and DISK_IO for the name events (measured on 26300:
// none arrives without FILE_IO and DISK_FILE_IO, and in the capture's kernel session fewer live
// maps had a name without FILE_IO_INIT; DISK_FILE_IO is documented as needing DISK_IO); 256 KiB
// buffers, 64 to 256 of them.
[[nodiscard]] SessionSpec MapFileRundownSession();

// Collects one rundown's events on its consumer thread: MapFileDCStart (FileIo opcode 39) views and
// their MapFileDCEnd (40), the FileIo name events, whose file object is the views' file key, the
// Image start-rundown events and the RT_LostEvent events. Not thread-safe.
class RundownCollector {
 public:
  // What it keeps of all processes, whose views name each other's files. An event past a limit
  // counts as a decode failure: the rundown is not Complete. 1,000 processes with 200 views each
  // have a fifth of the views, and 20,000 files with 200 characters each an eighth of the names.
  static constexpr std::size_t kMostViews = std::size_t{1} << 20;
  static constexpr std::size_t kMostNameBytes = std::size_t{64} << 20;  // Each name once.

  void Add(const native::EtwEvent& event);
  // Every view, or those of the process `pid` alone. One with an end event of its process, base and
  // key has its file key's name; one without has none, since the key of an unmapped view can name
  // another file by the time the name events come. A key's name is:
  // - the image event's of any view with that key and its own end event: the event with that view's
  //   process, base and size. It stands over a name event that differs (case aside), which is
  //   counted: a hard link gives one file two names;
  // - the key's name event's when no image names it.
  // A key whose images' names differ, and key 0, name nothing. A name event alone can give a former
  // path of the file, moved or replaced since (seen on 26300): a caller that acts on the file must
  // compare its identity first.
  [[nodiscard]] std::vector<MappedView> Views(
      std::optional<std::uint32_t> pid = std::nullopt) const;
  // The counts of the events added; the losses and times are the run's to fill.
  [[nodiscard]] RundownCounts Counts() const;

 private:
  struct View {
    std::uint32_t pid;
    std::uint64_t base;
    std::uint64_t size;
    std::uint64_t file_key;
  };

  struct LoadedImage {
    std::uint64_t size;
    const std::wstring* name;  // In texts_.
  };
  // What the events name a file key; the texts view texts_.
  struct KeyName {
    std::wstring_view event{};
    std::wstring_view image{};
    bool two_images = false;       // Two images have different names.
    bool image_not_event = false;  // The image has another name than the name event.

    // The key's name is its image's, not its name event's.
    [[nodiscard]] bool ImageNames() const noexcept { return event.empty() || image_not_event; }
  };

  void AddMap(const native::EtwEvent& event);
  void AddName(const native::EtwEvent& event);
  // A FileDelete: the key loses that name, unless a later event has given it another. A rename logs
  // one for the old name, then a FileCreate for the new.
  void DeleteName(const native::EtwEvent& event);
  void AddImage(const native::EtwEvent& event);
  // `bytes` as text in texts_; null, and a failure counted, past kMostNameBytes.
  [[nodiscard]] const std::wstring* Keep(std::span<const std::byte> bytes);
  void Fail(const Error& error);
  void CountOther(const native::Guid& provider);

  // An end event has `view`'s process, base and file key: it stayed mapped until the stop.
  [[nodiscard]] bool Ended(const View& view) const;
  // The name of the image event of `view`'s process, base and size; empty without one.
  [[nodiscard]] std::wstring_view ImageName(const View& view) const;
  // The names of every view's file key.
  [[nodiscard]] std::map<std::uint64_t, KeyName> KeyNames() const;
  // The name of `view`, whose file key has the names `key`; empty without one.
  [[nodiscard]] std::wstring_view NameOf(const View& view, const KeyName& key) const;

  std::set<std::wstring, std::less<>> texts_;  // The names, one for all with the same.
  std::size_t text_bytes_ = 0;
  std::vector<View> views_;
  std::unordered_set<std::uint64_t> view_keys_;
  // The PID, base and file key of each end event.
  std::set<std::tuple<std::uint32_t, std::uint64_t, std::uint64_t>> ended_;
  // By file key, in texts_; the empty text where only empty names came. No key 0, and no
  // FileRundown name of a key no view has.
  std::map<std::uint64_t, const std::wstring*> names_;
  std::map<std::pair<std::uint32_t, std::uint64_t>, LoadedImage> images_;  // By PID and base.
  RundownCounts counts_;
};

// How long MapFileRundown keeps a result for later callers, at most.
inline constexpr std::chrono::seconds kMaxRundownReuse{60};

// Runs one rundown at a time: a caller that arrives while one runs waits for it and shares its
// result, and a caller that accepts a result `reuse` old gets the last one while it is.
// Thread-safe.
class MapFileRundown {
 public:
  using Run = std::function<Result<RundownViews>(const std::stop_token& stop)>;
  using Clock = std::function<std::chrono::steady_clock::time_point()>;

  // `run` is MakeMapFileRundownRun's outside tests; `now` is steady_clock's when empty.
  explicit MapFileRundown(Run run, Clock now = {});

  // The views of the running rundown, of the last complete one when it ended less than `reuse` ago
  // (capped at kMaxRundownReuse; an older result is discarded), or of one this call starts.
  // ERROR_CANCELLED when `stop` comes first, or when the run this call shares was canceled.
  [[nodiscard]] Result<RundownViews> Views(const std::stop_token& stop,
                                           std::chrono::milliseconds reuse = {});
  // Callers waiting for the running rundown.
  [[nodiscard]] std::size_t waiting();

 private:
  struct Pending {
    std::shared_ptr<const Result<RundownViews>> result;  // Null until the run ends.
  };
  struct Outcome {
    std::shared_ptr<const Result<RundownViews>> result;
    std::chrono::steady_clock::time_point ended;
  };

  // One run without the lock. An exception leaves its text as the error, or the failure `outcome`
  // came with when there is no memory for it.
  void RunInto(Outcome& outcome, const std::stop_token& stop) noexcept;

  Run run_;
  Clock now_;
  std::mutex
      mutex_;  // Guards running_, waiting_, kept_ and each Pending's result; held for no call.
  std::condition_variable_any changed_;
  std::shared_ptr<Pending> running_;
  std::size_t waiting_ = 0;
  std::optional<Outcome> kept_;  // The last complete result.
};

// A map-file rundown on `backend`'s sessions, for MapFileRundown: the session starts
// (MapFileDCStart for each view), its consumer opens on qi-etw-rundown, the first event arrives,
// the session stops (which logs the file names, observed on 26300), and the views are read once the
// consumer has drained it. Each wait is bounded at 10 s. The session calls run under a SessionLock,
// never the waits; shutdown step 4 stops the session (1 s at most, then by name). Fails with
// ERROR_ACCESS_DENIED unelevated, ERROR_CANCELLED on `stop` or when the shutdown closes the trace,
// ERROR_TIMEOUT when a wait does not end, or the consumer's error when it ends other than by the
// session's stop; a failed run returns no views. A run whose counts are not Complete returns what
// arrived and logs one WARN with them. With `pid` it returns the views of that process alone, named
// and counted as among all. The run blocks: call it from a worker.
[[nodiscard]] MapFileRundown::Run MakeMapFileRundownRun(workers::Workers& workers, LogSink& log,
                                                        std::unique_ptr<SessionBackend> backend,
                                                        std::optional<std::uint32_t> pid = {});

}  // namespace qi::etw
