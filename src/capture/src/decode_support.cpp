#include "decode_support.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "payload_fields.h"
#include "qi/capture/raw_record.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/etw_calls.h"

namespace qi::capture::detail {

void FieldCollector::Keep(const Error& error) {
  if (!failure_) {
    failure_ = error;
  }
}

std::uint64_t FieldCollector::Unsigned(std::wstring_view name) {
  const Result<std::uint64_t> value = fields_->Unsigned(name);
  if (!value) {
    Keep(value.error());
    return 0;
  }
  return *value;
}

std::uint64_t FieldCollector::Optional(std::wstring_view name, std::uint64_t fallback) {
  return IfPresent(name).value_or(fallback);
}

std::optional<std::uint64_t> FieldCollector::IfPresent(std::wstring_view name) {
  const Result<std::optional<std::uint64_t>> value = fields_->OptionalUnsigned(name);
  if (!value) {
    Keep(value.error());
    return std::nullopt;
  }
  return *value;
}

std::span<const std::byte> FieldCollector::Text(std::wstring_view name) {
  const Result<std::span<const std::byte>> text = fields_->Text(name);
  if (!text) {
    Keep(text.error());
    return {};
  }
  return *text;
}

std::span<const std::byte> FieldCollector::OptionalText(std::wstring_view name) {
  const Result<std::optional<std::span<const std::byte>>> text = fields_->OptionalText(name);
  if (!text) {
    Keep(text.error());
    return {};
  }
  return text->value_or(std::span<const std::byte>());
}

Draft StartDraft(const native::EtwEvent& event, Source source, Operation operation) {
  Draft draft;
  draft.record.time = event.timestamp;
  draft.record.pid = event.pid;
  draft.record.tid = event.tid;
  draft.record.source = source;
  draft.record.operation = operation;
  return draft;
}

void SetPart(Draft& draft, Part part, std::span<const std::byte> bytes) {
  draft.parts.at(PartIndex(part)) = bytes;
}

void SetStatus(Draft& draft, std::uint64_t status) {
  draft.record.status = static_cast<std::uint32_t>(status);
  draft.record.flags = static_cast<std::uint8_t>(draft.record.flags | record_flag::kHasStatus);
}

}  // namespace qi::capture::detail
