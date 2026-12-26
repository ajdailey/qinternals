#pragma once

#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "payload_fields.h"
#include "qi/capture/raw_record.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/schema_cache.h"
#include "qi/native/etw_calls.h"

namespace qi::capture::detail {

// Reads fields into a draft and keeps the first failure, so a decoder reads every field and
// checks once.
class FieldCollector {
 public:
  explicit FieldCollector(const PayloadFields& fields) noexcept : fields_(&fields) {}

  // A required integer; 0 after a failure.
  [[nodiscard]] std::uint64_t Unsigned(std::wstring_view name);
  // An integer the layout may lack; `fallback` then.
  [[nodiscard]] std::uint64_t Optional(std::wstring_view name, std::uint64_t fallback = 0);
  // Whether the layout has the field, and it reads.
  [[nodiscard]] std::optional<std::uint64_t> IfPresent(std::wstring_view name);
  // A required string or binary field; empty after a failure.
  [[nodiscard]] std::span<const std::byte> Text(std::wstring_view name);
  // A string the layout may lack; empty then.
  [[nodiscard]] std::span<const std::byte> OptionalText(std::wstring_view name);

  [[nodiscard]] const std::optional<Error>& failure() const noexcept { return failure_; }

 private:
  void Keep(const Error& error);

  const PayloadFields* fields_;
  std::optional<Error> failure_;
};

// A draft with the event's time, PID and thread.
[[nodiscard]] Draft StartDraft(const native::EtwEvent& event, Source source, Operation operation);

void SetPart(Draft& draft, Part part, std::span<const std::byte> bytes);
void SetStatus(Draft& draft, std::uint64_t status);

// Decodes `draft` through `layout`: `fill(FieldCollector&, Draft&)` reads the fields; the first
// field that fails fails the event. `what` names it.
template <typename Fill>
[[nodiscard]] Result<std::optional<Draft>> WithLayout(const native::EtwEvent& event,
                                                      const native::EtwLayout& layout,
                                                      EventName what, Draft draft,
                                                      const Fill& fill) {
  const PayloadFields fields(layout, event.payload, event.pointer_size, what);
  FieldCollector read(fields);
  fill(read, draft);
  if (read.failure()) {
    return std::unexpected(*read.failure());
  }
  return draft;
}

// The same through the layout of an event whose id the decoder reads (SchemaCache::Find); one the
// cache cannot find fails the event.
template <typename Fill>
[[nodiscard]] Result<std::optional<Draft>> WithLayout(const native::EtwEvent& event,
                                                      etw::SchemaCache& schemas, EventName what,
                                                      Draft draft, const Fill& fill) {
  const Result<std::shared_ptr<const native::EtwLayout>> layout = schemas.Find(event);
  if (!layout) {
    return std::unexpected(Error::Win32(
        layout.error().code(), std::format(L"{}: {}", what.Text(), layout.error().operation())));
  }
  return WithLayout(event, **layout, what, std::move(draft), fill);
}

}  // namespace qi::capture::detail
