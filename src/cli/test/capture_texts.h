#pragma once

#include "qi/cli/capture_output.h"

namespace qi::cli::test {

// Short words with every field, as qi.rc orders them.
[[nodiscard]] inline CaptureTexts MockCaptureTexts() {
  return {.recording = L"recording",
          .recording_for = L"recording {} s",
          .recording_for_one = L"recording a second",
          .costly_unavailable = L"no costly rows: {}",
          .events = L"{} events",
          .event = L"an event",
          .progress = L"at {0} s: {1}, {2} lost",
          .counts = L"{1} in {0} s",
          .discarded = L"{} discarded",
          .discarded_one = L"one discarded",
          .losses = L"lost: {}",
          .dropped = L"{} dropped",
          .unreadable = L"{} unreadable",
          .events_lost = L"{} by Windows",
          .buffers_lost = L"some by Windows",
          .ended = L"ended: {}",
          .incomplete = L"incomplete: {}",
          .writing = L"writing {}",
          .written = L"{0} rows in {1}",
          .written_one = L"a row in {}",
          .kept = L"{0} stays, see {1}",
          .held = L"{0} is still {1}",
          .export_failed = L"{0} failed: {1}",
          .not_written = L"{} not written",
          .cancel_hint = L"again to cancel",
          .canceled = L"canceled",
          .failed = L"no start: {}",
          .stop_failed = L"no stop: {}",
          .administrator = L"administrator",
          .folder = L"{} is a folder",
          .file_refused = L"no start for {0}: {1}",
          .no_folder = L"no folder {}",
          .read_only = L"read-only {}",
          .in_use = L"open {}",
          .access_denied = L"denied {}",
          .disk_full = L"full {}",
          .reading = L"reading {}",
          .load_failed = L"{0} unread: {1}",
          .load_canceled = L"{} not read",
          .not_capture = L"no capture {}",
          .other_version = L"other version {}",
          .damaged = L"damaged {}",
          .too_large = L"large {}",
          .no_memory = L"memory {}",
          .no_file = L"no file {}",
          .load_in_use = L"load open {}",
          .load_denied = L"load denied {}",
          .load_elevated = L"no rights needed",
          .no_space = L"no space: {}"};
}

}  // namespace qi::cli::test
