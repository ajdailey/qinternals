#pragma once

#include "qi/cli/capture_output.h"

namespace qi::cli::test {

// Short words with every field, as qi.rc orders them.
[[nodiscard]] inline CaptureTexts MockCaptureTexts() {
  return {.recording = L"recording",
          .recording_for = L"recording {} s",
          .costly_unavailable = L"no costly rows: {}",
          .progress = L"at {0} s: {1} events, {2} lost",
          .counts = L"{1} events in {0} s",
          .discarded = L"{} discarded",
          .losses = L"lost {0}, {1}, {2}, {3} buffers",
          .ended = L"ended: {}",
          .incomplete = L"incomplete: {}",
          .writing = L"writing {}",
          .written = L"{0} rows in {1}",
          .export_failed = L"{0} failed: {1}",
          .not_written = L"{} not written",
          .cancel_hint = L"again to cancel",
          .canceled = L"canceled",
          .failed = L"no start: {}",
          .stop_failed = L"no stop: {}",
          .administrator = L"administrator",
          .folder = L"{} is a folder"};
}

}  // namespace qi::cli::test
