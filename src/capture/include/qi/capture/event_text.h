#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "qi/capture/event.h"
#include "qi/capture/event_store.h"

namespace qi::capture {

// What a field no source reports reads.
inline constexpr std::wstring_view kNotCaptured = L"(not captured)";

// The operation's name in the Activity list and in qi: "CreateFile", "TCP Connect". Empty for a
// gap marker.
[[nodiscard]] std::wstring_view OperationName(EventKind kind) noexcept;
// The status by name ("SUCCESS", "NAME NOT FOUND"), or 0x and eight digits; "(no completion)" for
// an operation whose completion did not arrive, and kNotCaptured where the source has no status.
[[nodiscard]] std::wstring ResultText(const StoredEvent& event);
// "<n> events dropped (buffer full)".
[[nodiscard]] std::wstring MarkerText(const StoredEvent& marker);

struct DetailField {
  std::wstring_view name;
  std::wstring value;
};
// The row's fields besides its columns; the ones the operation has and no source reports read
// kNotCaptured. Empty for a gap marker.
[[nodiscard]] std::vector<DetailField> DetailFields(const EventRow& row);

}  // namespace qi::capture
