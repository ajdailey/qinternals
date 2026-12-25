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
#include "reorder_window.h"

namespace qi::capture::detail {

// What became of the read's names, for the log.
struct SettledKeys {
  std::size_t read = 0;
  std::size_t named = 0;
  std::wstring_view none_for;  // Why none is given out; static text.
};

// The start's read of the open keys on its way into the merge's names. A key object had its name at
// OpenKeys::time, so it has it from its last change before that time on: an open or a close. The
// names wait until every record up to that time can have arrived, and each is given out after the
// record of that change. Not thread-safe.
class OpenKeyNames {
 public:
  // `awaited`: the rows wait for Set and Settle.
  OpenKeyNames(bool awaited, CaptureThread reader) noexcept : awaited_(awaited), reader_(reader) {}

  // Every record, as it arrives.
  void Arrived(const RawRecord& record) noexcept;
  // Every record, as it leaves the window: gives out the names due after it. `gap`: the latest gap.
  void Taken(const RawRecord& record, const MergeOrder& order, EventNames& names, std::int64_t gap);

  // After the wait's end the names are dropped.
  void Set(OpenKeys keys);
  [[nodiscard]] bool awaited() const noexcept { return awaited_; }
  // Whether the names are there and `window` has passed since their read.
  [[nodiscard]] bool Due(std::int64_t now, std::int64_t window) const noexcept {
    return awaited_ && keys_ && now - keys_->time >= window;
  }
  // Ends the wait. `missing`, a static text, tells why a record from before the read can be
  // missing: no name is certain then, and none is given out. Empty when none is missing.
  [[nodiscard]] SettledKeys Settle(std::wstring_view missing, const ReorderWindow& held,
                                   EventNames& names, std::int64_t gap);

  // Whether the reader made this registry record, by the end of the read.
  [[nodiscard]] bool OwnRead(const RawRecord& record) const noexcept;
  [[nodiscard]] std::size_t RetainedBytes() const noexcept;

 private:
  // Why no name can be given out, as the records that left the window tell; empty when they do not.
  [[nodiscard]] std::wstring_view NoneFor(std::wstring_view missing) const noexcept;

  // Changes kept from records that left the window before the names were settled.
  static constexpr std::size_t kMostEarly = std::size_t{1} << 20;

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
  std::vector<Early> early_;
  bool early_cut_ = false;
  std::int64_t early_marker_ =
      std::numeric_limits<std::int64_t>::min();  // The last gap among them.
  std::int64_t read_time_ = 0;                   // OpenKeys::time.
  std::vector<Pending> pending_;                 // The next one last.
};

}  // namespace qi::capture::detail
