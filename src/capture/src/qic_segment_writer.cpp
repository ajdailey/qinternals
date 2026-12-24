#include "qic_segment_writer.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "byte_fields.h"
#include "qi/capture/event.h"
#include "qi/capture/event_segment.h"
#include "qi/capture/event_store.h"
#include "qi/capture/string_pool.h"
#include "qi/common/expected.h"
#include "qic_format.h"
#include "qic_records.h"
#include "qic_sections.h"

namespace qi::capture::detail {
namespace {

// Row `number` of a table; an empty row for one it does not have, as EventRow gives it.
template <typename Row, typename Table>
[[nodiscard]] Row RowOf(const Table& table, std::uint32_t number) {
  const Row* row = table.Find(number);
  return row != nullptr ? *row : Row{};
}

}  // namespace

std::uint32_t QicSegmentWriter::Ordinals::Of(std::uint32_t number) {
  if (const std::optional<std::uint32_t> known = index_.Find(number)) {
    return *known;
  }
  const auto ordinal = static_cast<std::uint32_t>(numbers_.size());
  index_.Set(number, ordinal);
  numbers_.push_back(number);
  return ordinal;
}

std::uint32_t QicSegmentWriter::TextOrdinal(StringId id) {
  return segment_->strings.Text(id).empty() ? 0 : tables_.strings.Of(id) + 1;
}

Result<void> QicSegmentWriter::Add(const EventRow& row) {
  if (segment_ != &row.segment()) {
    if (Result<void> finished = Finish(); !finished) {
      return finished;
    }
    segment_ = &row.segment();
  }
  row.FrameNumbers(frames_);
  const std::size_t room =
      rows_.size() + stacks_.size() + kRowBytes + (frames_.size() * kFrameNumberBytes);
  if (room > kSectionBytes) {
    if (Result<void> written = WriteChunk(); !written) {
      return written;
    }
  }
  StoredEvent event = row.event();
  event.process = event.kind == EventKind::kDropped ? 0 : tables_.processes.Of(event.process);
  event.path = TextOrdinal(event.path);
  event.detail = TextOrdinal(event.detail);
  ByteWriter to(rows_);
  PutRow(event, to);
  ByteWriter stacks(stacks_);
  for (const std::uint32_t frame : frames_) {
    stacks.Put(tables_.frames.Of(frame));
  }
  ++count_;
  return {};
}

Result<void> QicSegmentWriter::Finish() {
  if (segment_ == nullptr) {
    return {};
  }
  const EventSegment& from = *segment_;
  // Frames name modules, and modules and processes name strings.
  Result<void> written =
      WriteChunk()
          .and_then([&] {
            return WriteTable(SectionKind::kFrames, tables_.frames,
                              [&](std::uint32_t number, ByteWriter& to) {
                                auto row = RowOf<FrameRow>(from.frames, number);
                                row.module = from.modules.Find(row.module) != nullptr
                                                 ? tables_.modules.Of(row.module)
                                                 : kNoModule;
                                PutFrame(row, to);
                              });
          })
          .and_then([&] {
            return WriteTable(SectionKind::kModules, tables_.modules,
                              [&](std::uint32_t number, ByteWriter& to) {
                                auto row = RowOf<ModuleRow>(from.modules, number);
                                row.path = TextOrdinal(row.path);
                                PutModule(row, to);
                              });
          })
          .and_then([&] {
            return WriteTable(SectionKind::kProcesses, tables_.processes,
                              [&](std::uint32_t number, ByteWriter& to) {
                                auto row = RowOf<ProcessRow>(from.processes, number);
                                row.image = TextOrdinal(row.image);
                                row.command_line = TextOrdinal(row.command_line);
                                PutProcess(row, to);
                              });
          })
          .and_then([&] {
            return WriteTable(SectionKind::kStrings, tables_.strings,
                              [&](std::uint32_t number, ByteWriter& to) {
                                const std::wstring_view text = from.strings.Text(number);
                                names_->See(text);
                                to.PutText(text);
                              });
          });
  tables_ = {};
  segment_ = nullptr;
  ++number_;
  return written;
}

Result<void> QicSegmentWriter::WriteChunk() {
  rows_.insert(rows_.end(), stacks_.begin(), stacks_.end());
  Result<void> written =
      sections_->Add({.kind = SectionKind::kChunk, .segment = number_, .count = count_}, rows_);
  count_ = 0;
  rows_.clear();
  stacks_.clear();
  return written;
}

Result<void> QicSegmentWriter::WriteTable(
    SectionKind kind, const Ordinals& table,
    const std::function<void(std::uint32_t number, ByteWriter& to)>& put) {
  std::vector<std::byte> content;
  std::uint32_t count = 0;
  ByteWriter to(content);
  for (const std::uint32_t number : table.numbers()) {
    const std::size_t before = content.size();
    put(number, to);
    if (content.size() > kSectionBytes) {
      if (Result<void> written = sections_->Add({.kind = kind, .segment = number_, .count = count},
                                                std::span(content).first(before));
          !written) {
        return written;
      }
      content.erase(content.begin(), content.begin() + static_cast<std::ptrdiff_t>(before));
      count = 0;
    }
    ++count;
  }
  return count == 0 ? Result<void>()
                    : sections_->Add({.kind = kind, .segment = number_, .count = count}, content);
}

}  // namespace qi::capture::detail
