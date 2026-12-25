#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <vector>

#include "event_names.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/raw_record.h"
#include "qi/capture/record_channel.h"
#include "reorder_window.h"

namespace qi::capture::detail {

// What became of the read's names, for the log.
struct SettledKeys {
  std::size_t read = 0;
  std::size_t named = 0;
  std::size_t refused = 0;     // OpenKeys::refused.
  std::wstring_view none_for;  // Why none is given out; static text.
};

// The start's read of the open keys on its way into the merge's names. A key object had its name at
// OpenKeys::time, so it has it from its last change before that time on: an open or a close. The
// names wait until every record up to that time can have arrived, and each is given out after the
// record of that change. A differing whole name that an open gave stands until that time: a close
// and an open at the address can be missing from the records. Not thread-safe.
class OpenKeyNames {
 public:
  // `awaited`: the rows wait for Set and Settle.
  OpenKeyNames(bool awaited, CaptureThread reader) noexcept : awaited_(awaited), reader_(reader) {}

  // Every record, as it arrives.
  void Arrived(Channel channel, const RawRecord& record) noexcept;
  // Before the row of a record of `time`: gives out the names due at the read's time.
  void Before(std::int64_t time, EventNames& names);
  // Every record, as it leaves the window: gives out the names due after it.
  void Taken(const RawRecord& record, const MergeOrder& order, EventNames& names);

  // After the wait's end the names are dropped.
  void Set(OpenKeys keys);
  [[nodiscard]] bool awaited() const noexcept { return awaited_; }
  // Whether every record from before the read can be here: `window` has passed since, and the
  // manifest channel, which has the opens and closes, has given a record as new. One a little newer
  // than the read does not do: another processor's buffer can still come, up to `window` late.
  [[nodiscard]] bool Due(std::int64_t now, std::int64_t window) const noexcept {
    return awaited_ && keys_ &&
           (keys_->keys.empty() ||
            (now - keys_->time >= window && newest_manifest_ - keys_->time >= window));
  }
  // Whether the wait for that record ends without it. `stopping`: since when a stop drains, after
  // which no new event comes.
  [[nodiscard]] bool Overdue(std::int64_t now, std::int64_t window,
                             std::optional<std::int64_t> stopping) const noexcept {
    return awaited_ && keys_ &&
           (now - keys_->time >= kMostWindows * window || (stopping && now - *stopping >= window));
  }
  // Ends the wait. `missing`, a static text, tells why a record from before the read can be
  // missing: no name is certain then, and none is given out. Empty when none is missing.
  [[nodiscard]] SettledKeys Settle(std::wstring_view missing, const ReorderWindow& held,
                                   EventNames& names);

  // Whether the reader made this registry record, by the end of the read.
  [[nodiscard]] bool OwnRead(const RawRecord& record) const noexcept;
  [[nodiscard]] std::size_t RetainedBytes() const noexcept;

 private:
  // Gives out `key`'s name, or keeps it for Before.
  void Give(OpenObject key, EventNames& names);
  // Why no name can be given out, as the records that left the window tell; empty when they do not.
  [[nodiscard]] std::wstring_view NoneFor(std::wstring_view missing) const noexcept;

  // Changes kept from records that left the window before the names were settled.
  static constexpr std::size_t kMostEarly = std::size_t{1} << 20;

  // Windows after the read in which the manifest record has to come.
  static constexpr std::int64_t kMostWindows = 3;

  struct Early {
    std::uint64_t object = 0;
    std::int64_t time = 0;
  };
  struct Pending {
    MergeOrder after;  // Given out once this record has left the window.
    OpenObject key;
  };

  bool awaited_;
  CaptureThread reader_;
  std::optional<OpenKeys> keys_;                                 // Until they are settled.
  std::int64_t end_ = std::numeric_limits<std::int64_t>::max();  // OpenKeys::end, once known.
  std::int64_t first_registry_ = std::numeric_limits<std::int64_t>::max();
  std::int64_t newest_manifest_ = 0;
  std::vector<Early> early_;
  bool early_cut_ = false;
  std::int64_t early_marker_ =
      std::numeric_limits<std::int64_t>::min();  // The last gap among them.
  std::int64_t read_time_ = 0;                   // OpenKeys::time.
  std::vector<Pending> pending_;                 // The next one last.
  std::vector<OpenObject> at_read_;              // Given out by Before.
};

}  // namespace qi::capture::detail
