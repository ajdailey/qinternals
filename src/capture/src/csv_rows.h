#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qi/capture/csv_exporter.h"
#include "qi/capture/event_segment.h"
#include "qi/capture/event_store.h"
#include "qi/capture/hash_index.h"
#include "qi/common/error.h"
#include "text_cache.h"

namespace qi::capture::detail {

// Writes the rows of one StoreView as the CSV lines CsvExporter describes, in UTF-8. The text of a
// frame, a path and a process is built once for a segment and dropped with the first row of
// another; a cache without room starts anew and builds again what it had. Not thread-safe.
class CsvRows {
 public:
  explicit CsvRows(CsvFormat format);

  // Appends the row, without a line end.
  void Append(const EventRow& row, std::string& to);
  // The first text that could not be converted; its field is empty.
  [[nodiscard]] const std::optional<Error>& error() const noexcept { return error_; }

 private:
  void AppendTime(std::int64_t counter, std::string& to);
  void AppendDuration(std::int64_t duration, std::string& to) const;
  // Name and PID.
  void AppendProcess(const EventRow& row, std::string& to);
  void AppendPath(const EventRow& row, std::string& to);
  void AppendDetail(const EventRow& row, std::string& to);
  void AppendStack(const EventRow& row, std::string& to);
  // Appends the text of a frame of `row` to stack_.
  void AppendFrame(const EventRow& row, std::uint32_t frame);
  void AppendField(std::wstring_view text, std::string& to);
  void AppendUtf8(std::wstring_view text, std::string& to);
  [[nodiscard]] std::wstring Shown(std::wstring_view nt_path) const;

  CsvFormat format_;
  std::optional<Error> error_;

  const EventSegment* segment_ = nullptr;  // Of the caches; the view keeps it.
  TextCache processes_;                    // By ProcessRow, fields.
  TextCache paths_;                        // By path_numbers_, fields.
  HashIndex<std::uint64_t> path_numbers_;  // By StringId and kPartialPath.
  TextCache frames_;                       // By FrameRow, parts of a field.

  std::int64_t second_ = 0;  // Since 1970, of second_text_.
  std::string second_text_;  // Empty before the first row.

  // Reused from row to row.
  std::string text_;
  std::string field_;
  std::string stack_;
  std::vector<std::uint32_t> stack_frames_;
};

}  // namespace qi::capture::detail
