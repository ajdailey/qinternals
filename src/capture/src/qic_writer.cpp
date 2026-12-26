#include "qi/capture/qic_writer.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "byte_fields.h"
#include "path_name_use.h"
#include "qi/capture/capture_file.h"
#include "qi/capture/event_store.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/native/compression.h"
#include "qi/native/replacing_file.h"
#include "qic_format.h"
#include "qic_records.h"
#include "qic_sections.h"
#include "qic_segment_writer.h"

namespace qi::capture {
namespace {

constexpr std::uint32_t kErrorInvalidData = 13;  // ERROR_INVALID_DATA
constexpr std::uint64_t kRowsPerProgress = 1024;

// Adds a section with what `put` encodes.
[[nodiscard]] Result<void> AddOne(detail::QicSections& sections, detail::SectionKind kind,
                                  const std::function<void(detail::ByteWriter& to)>& put) {
  std::vector<std::byte> content;
  detail::ByteWriter to(content);
  put(to);
  return sections.Add({.kind = kind}, content);
}

}  // namespace

QicWriter::QicWriter(CaptureFacts facts, PathNameSource names, LogSink* log)
    : facts_(std::move(facts)), names_(std::move(names)), log_(log) {}

Result<QicFile> QicWriter::Write(const StoreView& rows, const std::wstring& path,
                                 const std::stop_token& stop, const Progress& progress) const {
  Result<native::ReplacingFile> file = native::ReplacingFile::Create(
      path, {.readers = native::Readers::kUserAndAdministrators, .log = log_});
  if (!file) {
    return std::unexpected(file.error());
  }
  return Write(rows, *std::move(file), stop, progress);
}

Result<QicFile> QicWriter::Write(const StoreView& rows, native::ReplacingFile file,
                                 const std::stop_token& stop, const Progress& progress) const {
  if (!detail::ClockFits(facts_.clock, facts_.offset_minutes)) {
    return std::unexpected(Error::Win32(kErrorInvalidData, L"save of the capture: its clock"));
  }
  Result<native::Compressor> compressor = native::Compressor::Create();
  if (!compressor) {
    return std::unexpected(compressor.error());
  }
  const std::uint64_t first = rows.first();
  const std::uint64_t total = rows.end() - first;
  detail::QicSections sections(file, *std::move(compressor), stop);
  detail::PathNameUse names(names_);
  detail::QicSegmentWriter segments(sections, names);
  Result<void> done =
      AddOne(sections, detail::SectionKind::kHeader, [this](detail::ByteWriter& to) {
        detail::PutHeader(facts_, to);
      }).and_then([&] {
        return AddOne(sections, detail::SectionKind::kCounts, [&](detail::ByteWriter& to) {
          detail::PutCounts({.first = first, .rows = total, .discarded = rows.discarded()}, facts_,
                            to);
        });
      });
  for (std::uint64_t written = 0; done && written < total; ++written) {
    if (written != 0 && written % kRowsPerProgress == 0) {
      progress(written, total);
    }
    const std::optional<EventRow> row = rows.At(first + written);
    if (!row || !detail::TimesFit(facts_.clock, row->event())) {
      return std::unexpected(
          Error::Win32(kErrorInvalidData,
                       std::format(L"save of the capture: the time of row {}", first + written)));
    }
    done = segments.Add(*row);
  }
  done =
      done.and_then([&] { return segments.Finish(); })
          .and_then([&] {
            return AddOne(sections, detail::SectionKind::kNames,
                          [&names](detail::ByteWriter& to) { detail::PutNames(names.used(), to); });
          })
          .and_then([&] { return sections.Finish(); });
  if (!done) {
    return std::unexpected(done.error());
  }
  progress(total, total);
  Result<native::PlacedFile> put = file.CommitOrKeep(stop);
  if (!put) {
    return std::unexpected(put.error());
  }
  return QicFile{.rows = total, .path = std::move(put->path), .held = put->held};
}

}  // namespace qi::capture
