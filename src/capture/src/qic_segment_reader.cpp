#include "qic_segment_reader.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "byte_fields.h"
#include "qi/capture/event.h"
#include "qi/capture/event_chunk.h"
#include "qi/capture/event_segment.h"
#include "qi/capture/event_store.h"
#include "qi/capture/string_pool.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/compression.h"
#include "qi/native/sha256.h"
#include "qic_format.h"
#include "qic_index.h"
#include "qic_records.h"

namespace qi::capture::detail {
namespace {

constexpr std::uint32_t kErrorFileTooLarge = 223;  // ERROR_FILE_TOO_LARGE
constexpr std::uint32_t kErrorCancelled = 1223;    // ERROR_CANCELLED

}  // namespace

SectionLoader::SectionLoader(const QicSource& source, native::Decompressor decompressor,
                             const std::stop_token& stop)
    : source_(&source), decompressor_(std::move(decompressor)), stop_(&stop) {}

Result<std::span<const std::byte>> SectionLoader::Load(const IndexEntry& entry) {
  if (stop_->stop_requested()) {
    return std::unexpected(Error::Win32(kErrorCancelled, L"load of the capture canceled"));
  }
  Result<std::vector<std::byte>> stored =
      ReadExactly(*source_, {.offset = entry.offset, .count = entry.stored});
  if (!stored) {
    return std::unexpected(stored.error());
  }
  stored_ = *std::move(stored);
  const Result<native::Sha256Digest> digest = native::DigestOf(stored_);
  if (!digest) {
    return std::unexpected(digest.error());
  }
  if (*digest != entry.digest) {
    return std::unexpected(CorruptSection(entry, L"the hash"));
  }
  if (entry.coding == SectionCoding::kStored) {
    return stored_;
  }
  content_.resize(entry.length);
  if (const Result<void> done = decompressor_.Decompress(stored_, content_); !done) {
    return std::unexpected(CorruptSection(entry, L"not decompressed: " + done.error().ToString()));
  }
  return content_;
}

Result<void> QicSegmentReader::Read(std::span<const IndexEntry> entries, LoadedRows& to) {
  // The tables that others name first: strings, processes, modules, frames.
  for (const SectionKind kind : {SectionKind::kStrings, SectionKind::kProcesses,
                                 SectionKind::kModules, SectionKind::kFrames}) {
    for (const IndexEntry& entry : entries) {
      if (entry.kind != kind) {
        continue;
      }
      if (Result<void> read = ReadTable(entry, to).and_then([&] { return CheckRoom(to); }); !read) {
        return read;
      }
    }
  }
  for (const IndexEntry& entry : entries) {
    if (entry.kind != SectionKind::kChunk) {
      continue;
    }
    if (Result<void> read = ReadChunk(entry, to).and_then([&] { return CheckRoom(to); }); !read) {
      return read;
    }
  }
  to.retained.strings += segment_->strings.RetainedBytes();
  to.retained.processes += segment_->processes.RetainedBytes();
  to.retained.modules += segment_->modules.RetainedBytes();
  to.retained.frames += segment_->frames.RetainedBytes();
  to.retained.segments += sizeof(EventSegment);
  return {};
}

Result<void> QicSegmentReader::ReadTable(const IndexEntry& entry, const LoadedRows& to) {
  const Result<std::span<const std::byte>> content = loader_->Load(entry);
  if (!content) {
    return std::unexpected(content.error());
  }
  if (entry.kind == SectionKind::kStrings) {
    if (Result<void> room = ReserveStrings(entry.count, to); !room) {
      return room;
    }
  }
  ByteReader from(*content);
  std::wstring text;
  // Adds the next row; false when it names what is not there or the table is full.
  const auto add = [&]() -> bool {
    if (entry.kind == SectionKind::kStrings) {
      from.TakeText(StringPool::kMaxChars, text);
      strings_.push_back(segment_->strings.Add(text));
      return strings_.back() != 0;
    }
    if (entry.kind == SectionKind::kProcesses) {
      ProcessRow row = TakeProcess(from);
      if (!IsText(row.image) || !IsText(row.command_line)) {
        return false;
      }
      row.image = strings_.at(row.image);
      row.command_line = strings_.at(row.command_line);
      return segment_->processes.Add(row).has_value();
    }
    if (entry.kind == SectionKind::kModules) {
      ModuleRow row = TakeModule(from);
      if (!IsText(row.path)) {
        return false;
      }
      row.path = strings_.at(row.path);
      return segment_->modules.Add(row).has_value();
    }
    const FrameRow row = TakeFrame(from);
    return (row.module == kNoModule || row.module < segment_->modules.size()) &&
           segment_->frames.Add(row).has_value();
  };
  for (std::uint32_t i = 0; i < entry.count; ++i) {
    if (!add()) {
      return std::unexpected(CorruptSection(entry, L"record " + std::to_wstring(i)));
    }
  }
  return from.AtEnd() ? Result<void>()
                      : std::unexpected(CorruptSection(entry, L"more than its records"));
}

const wchar_t* QicSegmentReader::ProblemOf(const StoredEvent& row) const {
  if (!TimesFit(*clock_, row)) {
    return L"the time";
  }
  if (row.kind == EventKind::kDropped ? row.process != 0
                                      : row.process >= segment_->processes.size()) {
    return L"the process";
  }
  if (!IsText(row.path) || !IsText(row.detail)) {
    return L"the text";
  }
  // As Merger::StoreMarker makes one.
  if (row.kind == EventKind::kDropped &&
      (row.path != 0 || row.detail != 0 || row.frames != 0 || row.duration != kNoDuration)) {
    return L"the marker";
  }
  return row.frames > kMaxFrames ? L"the stack" : nullptr;
}

Result<void> QicSegmentReader::ReadChunk(const IndexEntry& entry, LoadedRows& to) const {
  const Result<std::span<const std::byte>> content = loader_->Load(entry);
  if (!content) {
    return std::unexpected(content.error());
  }
  // The index has checked that the rows fit in the content.
  const std::size_t row_bytes = std::size_t{entry.count} * kRowBytes;
  const std::span<const std::byte> stacks = content->subspan(row_bytes);
  const std::size_t numbers = stacks.size() / kFrameNumberBytes;
  auto chunk = std::make_shared<EventChunk>((std::size_t{entry.count} * sizeof(StoredEvent)) +
                                            (numbers * sizeof(std::uint32_t)));
  ByteReader rows(content->first(row_bytes));
  ByteReader frames(stacks);
  std::vector<std::uint32_t> stack;
  for (std::uint32_t i = 0; i < entry.count; ++i) {
    StoredEvent row;
    const wchar_t* problem = TakeRow(rows, row) ? ProblemOf(row) : L"the operation";
    if (problem == nullptr) {
      stack.resize(row.frames);
      std::ranges::generate(stack, [&frames] { return frames.Take<std::uint32_t>(); });
      const bool known = std::ranges::all_of(
          stack, [this](std::uint32_t frame) { return frame < segment_->frames.size(); });
      problem = known && frames.ok() ? nullptr : L"the stack";
    }
    if (problem != nullptr) {
      return std::unexpected(
          CorruptSection(entry, std::wstring(problem) + L" of row " + std::to_wstring(i)));
    }
    row.path = strings_.at(row.path);
    row.detail = strings_.at(row.detail);
    to.markers += row.kind == EventKind::kDropped ? 1 : 0;
    chunk->Append(row, stack);
  }
  if (!frames.AtEnd()) {
    return std::unexpected(CorruptSection(entry, L"more frames than its stacks"));
  }
  to.retained.chunks += chunk->bytes();
  to.chunks.push_back({.first = to.next, .chunk = std::move(chunk), .segment = segment_});
  to.next += entry.count;
  return {};
}

Result<void> QicSegmentReader::ReserveStrings(std::size_t count, const LoadedRows& to) {
  const std::size_t needed = strings_.size() + count;
  if (needed <= strings_.capacity()) {
    return {};
  }
  const std::size_t grown = std::max(needed, strings_.capacity() * 2);
  // The old buffer stays until the new one has its content.
  return CheckRoom(to, grown * sizeof(StringId)).and_then([&]() -> Result<void> {
    strings_.reserve(grown);
    return {};
  });
}

Result<void> QicSegmentReader::CheckRoom(const LoadedRows& to, std::size_t more) const {
  const std::uint64_t bytes =
      to.retained.Total() + sizeof(EventSegment) + segment_->strings.RetainedBytes() +
      segment_->processes.RetainedBytes() + segment_->modules.RetainedBytes() +
      segment_->frames.RetainedBytes() + (strings_.capacity() * sizeof(StringId)) + more;
  return bytes <= retained_bytes_
             ? Result<void>()
             : std::unexpected(Error::Win32(kErrorFileTooLarge, L"capture file in memory"));
}

}  // namespace qi::capture::detail
