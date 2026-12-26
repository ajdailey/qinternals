// The capture file reader and one CSV pass over what it loads. Any input ends with a loaded
// capture whose rows name only what their segment has, or with one of the reader's errors, without
// a crash or a read outside the input.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "byte_fields.h"
#include "csv_rows.h"
#include "qi/capture/capture_file.h"
#include "qi/capture/csv_exporter.h"
#include "qi/capture/event.h"
#include "qi/capture/event_segment.h"
#include "qi/capture/event_store.h"
#include "qi/capture/qic_reader.h"
#include "qi/common/expected.h"
#include "qi/native/compression.h"
#include "qi/native/open_file.h"
#include "qi/native/sha256.h"
#include "qi/paths/path_map.h"
#include "qic_format.h"
#include "qic_index.h"
#include "qic_load_input.h"
#include "qic_records.h"
#include "qic_segment_reader.h"

namespace qi::capture::fuzz {
namespace {

constexpr QicLimits kLimits{.content_bytes = std::uint64_t{32} << 20,
                            .retained_bytes = std::uint64_t{64} << 20};
constexpr std::size_t kMostCsvBytes = std::size_t{16} << 20;

// The names in the file, as qi capture --load gives them to a PathMap.
class FileNames final : public paths::DeviceSource {
 public:
  explicit FileNames(const PathNames& names) : names_(&names) {}

  [[nodiscard]] paths::DeviceTable Read() override {
    paths::DeviceTable table{
        .drives = {}, .windows_directory = names_->windows_directory, .user_sid = names_->user_sid};
    for (const DriveName& drive : names_->drives) {
      table.drives.push_back({.letter = drive.letter, .target = drive.device});
    }
    return table;
  }

 private:
  const PathNames* names_;  // Outlives the object.
};

// Whether every number of the row and its stack is in the tables of its segment.
[[nodiscard]] bool NamesWhatThereIs(const EventRow& row) {
  const StoredEvent& event = row.event();
  const EventSegment& segment = row.segment();
  if ((event.path != 0) == row.Path().empty() || (event.detail != 0) == row.Detail().empty()) {
    return false;
  }
  if (event.kind != EventKind::kDropped && event.process >= segment.processes.size()) {
    return false;
  }
  std::vector<std::uint32_t> frames;
  row.FrameNumbers(frames);
  return std::ranges::all_of(frames, [&](std::uint32_t frame) {
    return frame < segment.frames.size() && (row.Frame(frame).module == kNoModule ||
                                             row.Frame(frame).module < segment.modules.size());
  });
}

// Whether `line` starts with a time from 1601 on, as "2026-12-22 10:00:00.0000001".
[[nodiscard]] bool StartsWithATime(std::string_view line) {
  constexpr std::string_view kForm = "0000-00-00 00:00:00.0000000";
  constexpr std::string_view kFirst = "1601-01-01";
  return line.size() >= kForm.size() && line.substr(0, kFirst.size()) >= kFirst &&
         std::ranges::equal(line.substr(0, kForm.size()), kForm, [](char c, char form) {
           return form == '0' ? c >= '0' && c <= '9' : c == form;
         });
}

// Puts the hash of `bytes` at `to`.
void Seal(std::span<const std::byte> bytes, std::span<std::byte> to) {
  if (const Result<native::Sha256Digest> digest = native::DigestOf(bytes)) {
    std::ranges::copy(*digest, to.begin());
  }
}

void LoadOnce(std::span<const std::byte> file) {
  const Result<LoadedCapture> loaded = QicReader(kLimits).Load(file, std::stop_token());
  if (!loaded) {
    return;
  }
  const StoreView& rows = loaded->rows;
  const paths::PathMap map(std::make_unique<FileNames>(loaded->names));
  detail::CsvRows lines(
      {.clock = loaded->facts.clock,
       .offset_minutes = loaded->facts.offset_minutes,
       .stacks = loaded->facts.stacks,
       .path_text = [&map](std::wstring_view nt_path) { return map.ToDisplay(nt_path); }});
  std::string line;
  std::size_t written = 0;
  std::uint64_t events = loaded->rows.discarded();
  for (std::uint64_t number = rows.first(); number < rows.end(); ++number) {
    const std::optional<EventRow> row = rows.At(number);
    if (!row || !NamesWhatThereIs(*row)) {
      std::abort();
    }
    events += row->event().kind == EventKind::kDropped ? 0U : 1U;
    if (written < kMostCsvBytes) {
      line.clear();
      lines.Append(*row, line);
      written += line.size();
      if (!StartsWithATime(line)) {
        std::abort();
      }
    }
  }
  if (events != loaded->events) {
    std::abort();
  }
}

}  // namespace

std::vector<std::byte> Resealed(std::span<const std::byte> file) {
  std::vector<std::byte> bytes(file.begin(), file.end());
  if (bytes.size() < detail::kTrailerBytes) {
    return bytes;
  }
  const std::span<std::byte> all(bytes);
  const std::span<std::byte> trailer = all.last(detail::kTrailerBytes);
  detail::ByteReader from(trailer);
  const auto offset = from.Take<std::uint64_t>();
  const auto entries = from.Take<std::uint32_t>();
  const std::size_t end = bytes.size() - detail::kTrailerBytes;
  if (offset > end || entries > (end - offset) / detail::kIndexEntryBytes) {
    return bytes;
  }
  const std::span<std::byte> index =
      all.subspan(static_cast<std::size_t>(offset), entries * detail::kIndexEntryBytes);
  for (std::size_t i = 0; i < entries; ++i) {
    const std::span<std::byte> slot =
        index.subspan(i * detail::kIndexEntryBytes, detail::kIndexEntryBytes);
    detail::ByteReader fields(slot);
    detail::IndexEntry entry;
    if (detail::TakeIndexEntry(fields, entry) && entry.offset <= offset &&
        entry.stored <= offset - entry.offset) {
      Seal(all.subspan(static_cast<std::size_t>(entry.offset), entry.stored),
           slot.last(native::kSha256Bytes));
    }
  }
  constexpr std::size_t kIndexHashAt = 16;
  Seal(index, trailer.subspan(kIndexHashAt, native::kSha256Bytes));
  return bytes;
}

std::vector<std::byte> WithChangedSection(
    std::span<const std::byte> file, std::size_t pick,
    const std::function<void(std::span<std::byte> content)>& change) {
  const detail::QicSource source{
      .size = file.size(),
      .read = [file](native::ByteRange range) -> Result<std::vector<std::byte>> {
        const auto bytes = file.subspan(static_cast<std::size_t>(range.offset),
                                        static_cast<std::size_t>(range.count));
        return std::vector<std::byte>(bytes.begin(), bytes.end());
      }};
  const Result<std::vector<detail::IndexEntry>> index =
      detail::ReadIndex(source, kLimits.content_bytes);
  Result<native::Decompressor> decompressor = native::Decompressor::Create();
  if (!index || !decompressor) {
    return {};
  }
  const std::stop_token stop;
  detail::SectionLoader loader(source, *std::move(decompressor), stop);
  std::vector<std::byte> made;
  detail::ByteWriter to(made);
  std::vector<std::byte> entries;
  detail::ByteWriter to_entries(entries);
  for (std::size_t i = 0; i < index->size(); ++i) {
    detail::IndexEntry entry = index->at(i);
    const Result<std::span<const std::byte>> content = loader.Load(entry);
    if (!content) {
      return {};
    }
    entry.coding = detail::SectionCoding::kStored;
    entry.offset = made.size();
    entry.stored = entry.length;
    detail::PutIndexEntry(entry, to_entries);
    to.PutBytes(*content);
    if (i == pick % index->size()) {
      change(std::span(made).last(entry.length));
    }
  }
  const std::uint64_t offset = made.size();
  to.PutBytes(entries);
  to.Put(offset);
  to.Put(static_cast<std::uint32_t>(index->size()));
  to.Put(std::uint32_t{0});
  to.PutBytes(native::Sha256Digest{});
  to.PutBytes(std::as_bytes(std::span(detail::kQicEndMagic)));
  return Resealed(made);
}

int QicLoadOneInput(const std::uint8_t* data, std::size_t size) {
  const std::span<const std::byte> file = std::as_bytes(std::span(data, size));
  LoadOnce(file);
  LoadOnce(Resealed(file));
  return 0;
}

}  // namespace qi::capture::fuzz

// The unit test compiles this file with QI_FUZZ_REPLAY and calls QicLoadOneInput.
#ifndef QI_FUZZ_REPLAY
namespace {

[[nodiscard]] std::uint8_t ToUint8(std::byte byte) { return std::to_integer<std::uint8_t>(byte); }

}  // namespace

extern "C" std::size_t LLVMFuzzerMutate(std::uint8_t* data, std::size_t size, std::size_t most);

// Three changes in four are to the content of one section of a good file, at its size, so that they
// reach the checks of the records; the rest are to the file's bytes.
extern "C" std::size_t LLVMFuzzerCustomMutator(std::uint8_t* data, std::size_t size,
                                               std::size_t most, unsigned int seed) {
  constexpr unsigned kKinds = 4;
  if (seed % kKinds != 0 && size <= most) {
    const std::vector<std::byte> made = qi::capture::fuzz::WithChangedSection(
        qi::capture::fuzz::Resealed(std::as_bytes(std::span(data, size))), seed / kKinds,
        [](std::span<std::byte> content) {
          std::vector<std::uint8_t> bytes(content.size());
          std::ranges::transform(content, bytes.begin(), &ToUint8);
          static_cast<void>(LLVMFuzzerMutate(bytes.data(), bytes.size(), bytes.size()));
          std::ranges::copy(std::as_bytes(std::span(bytes)), content.begin());
        });
    if (!made.empty() && made.size() <= most) {
      std::ranges::transform(made, std::span(data, most).begin(), &ToUint8);
      return made.size();
    }
  }
  return LLVMFuzzerMutate(data, size, most);
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  return qi::capture::fuzz::QicLoadOneInput(data, size);
}
#endif
