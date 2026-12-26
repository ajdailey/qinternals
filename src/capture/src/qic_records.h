#pragma once

#include <cstdint>

#include "byte_fields.h"
#include "qi/capture/capture_file.h"
#include "qi/capture/event.h"
#include "qic_format.h"

namespace qi::capture::detail {

// The encoding of each record of docs/qic-format.md. A Take reads what its Put wrote and does not
// check a value, but for ByteReader::ok; an enumeration is returned as its number or checked where
// said.

void PutRow(const StoredEvent& row, ByteWriter& to);
// Without frame_offset. False for a kind outside EventKind.
[[nodiscard]] bool TakeRow(ByteReader& from, StoredEvent& row);

void PutFrame(const FrameRow& row, ByteWriter& to);
[[nodiscard]] FrameRow TakeFrame(ByteReader& from);
void PutModule(const ModuleRow& row, ByteWriter& to);
[[nodiscard]] ModuleRow TakeModule(ByteReader& from);
void PutProcess(const ProcessRow& row, ByteWriter& to);
[[nodiscard]] ProcessRow TakeProcess(ByteReader& from);

void PutHeader(const CaptureFacts& facts, ByteWriter& to);
// The part of `facts` that the header has, from after the preamble. False for a value outside its
// limit.
[[nodiscard]] bool TakeHeader(ByteReader& from, CaptureFacts& facts);

// The counts of the rows.
struct RowCounts {
  std::uint64_t first = 0;
  std::uint64_t rows = 0;
  std::uint64_t discarded = 0;
};
void PutCounts(const RowCounts& rows, const CaptureFacts& facts, ByteWriter& to);
// As TakeHeader.
[[nodiscard]] bool TakeCounts(ByteReader& from, RowCounts& rows, CaptureFacts& facts);

void PutNames(const PathNames& names, ByteWriter& to);
[[nodiscard]] bool TakeNames(ByteReader& from, PathNames& names);

void PutIndexEntry(const IndexEntry& entry, ByteWriter& to);
// False for a kind or a coding this version does not have.
[[nodiscard]] bool TakeIndexEntry(ByteReader& from, IndexEntry& entry);

}  // namespace qi::capture::detail
