#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "qi/capture/event.h"
#include "qi/capture/event_store.h"

namespace qi::capture {

// The words below are fixed data that the window, qi and CSV files share: they are not localized.

// What a field no source reports reads.
inline constexpr std::wstring_view kNotCaptured = L"(not captured)";
// Follows a command line whose end is missing (event_flag::kCutCommandLine, kCutDetail).
inline constexpr std::wstring_view kCutShort = L" (cut short)";

// The operation's name in the Activity list and in qi: "CreateFile", "TCP Connect". Empty for a
// gap marker.
[[nodiscard]] std::wstring_view OperationName(EventKind kind) noexcept;
// The status by name ("SUCCESS", "NAME NOT FOUND"), or 0x and eight digits; "(no completion)" for
// an operation whose completion did not arrive, and kNotCaptured where the source has no status.
[[nodiscard]] std::wstring ResultText(const StoredEvent& event);
// "<n> events dropped (buffer full)".
[[nodiscard]] std::wstring MarkerText(const StoredEvent& marker);

// The row's path. A registry path whose key is unknown (event_flag::kPartialPath) follows
// kNotCaptured, which stands alone for a file or registry operation without a name. Empty for the
// other operations that have no path.
[[nodiscard]] std::wstring PathText(const EventRow& row);

// The command line of the row's process, with kCutShort after a cut one; kNotCaptured without one.
[[nodiscard]] std::wstring ProcessCommandLine(const EventRow& row);

struct DetailField {
  std::wstring_view name;
  std::wstring value;
  bool nt_path = false;  // The value is an NT path.
};
// The row's fields besides its columns; the ones the operation has and no source reports read
// kNotCaptured. Empty for a gap marker.
[[nodiscard]] std::vector<DetailField> DetailFields(const EventRow& row);

}  // namespace qi::capture
