#include "qic_changes.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "byte_fields.h"
#include "mock_capture.h"
#include "qi/capture/event.h"
#include "qi/capture/event_chunk.h"
#include "qi/capture/string_pool.h"
#include "qic_format.h"
#include "qic_parts.h"

namespace qi::capture::test {
namespace {

using detail::IndexEntry;
using detail::SectionCoding;
using detail::SectionKind;
using Bytes = std::vector<std::byte>;

// Sets a field of the first section of `kind`.
[[nodiscard]] std::function<void(QicParts&, QicFaults&)> Field(SectionKind kind, FieldAt field,
                                                               std::uint64_t value) {
  return [=](QicParts& parts, QicFaults&) { SetBytes(parts.First(kind).content, field, value); };
}
// Changes a field of the trailer.
[[nodiscard]] std::function<void(QicParts&, QicFaults&)> Trailer(FieldAt field,
                                                                 std::uint64_t value) {
  return [=](QicParts&, QicFaults& faults) {
    faults.trailer = [=](std::span<std::byte> trailer) { SetBytes(trailer, field, value); };
  };
}

constexpr std::uint64_t kMinusTwo = ~std::uint64_t{1};
constexpr std::uint64_t kHuge = std::uint64_t{1} << 63U;
constexpr std::uint32_t kNumber = 0xFFFF'FFF0;
constexpr std::uint32_t kPastTheZones = detail::kMostOffsetMinutes + 1;
constexpr std::uint32_t kFarUnits = 1000;       // Fits its limit, and is more than the section has.
constexpr std::uint32_t kPastTheProcesses = 7;  // The processes of MockRows.
constexpr std::uint32_t kKindPastTheLast = 9;

// The field in row 1; row 0 is a gap marker.
[[nodiscard]] constexpr FieldAt InRowOne(FieldAt field) {
  return {.at = detail::kRowBytes + field.at, .width = field.width};
}

// Sets a field of the first section of `kind` to the first string ordinal the table does not have.
[[nodiscard]] std::function<void(QicParts&, QicFaults&)> PastTheStrings(SectionKind kind,
                                                                        FieldAt field) {
  return [=](QicParts& parts, QicFaults&) {
    const std::uint64_t last = parts.First(SectionKind::kStrings).entry.count;
    SetBytes(parts.First(kind).content, field, last + 1);
  };
}

class Changes {
 public:
  void Add(const char* name, std::function<void(QicParts&, QicFaults&)> make,
           std::wstring_view text) {
    all_.push_back({.name = name, .make = std::move(make), .text = text});
  }
  [[nodiscard]] std::vector<Change> all() && { return std::move(all_); }

 private:
  std::vector<Change> all_;
};

}  // namespace

std::function<void(QicParts&, QicFaults&)> ChangeEntry(
    detail::SectionKind kind, const std::function<void(detail::IndexEntry&)>& change) {
  return [=](QicParts& parts, QicFaults& faults) {
    const auto number = static_cast<std::size_t>(&parts.First(kind) - parts.all().data());
    faults.entry = [=](std::size_t i, IndexEntry& entry) {
      if (i == number) {
        change(entry);
      }
    };
  };
}

std::vector<Change> HeaderChanges() {
  Changes to;
  constexpr SectionKind kHeader = SectionKind::kHeader;
  constexpr SectionKind kCounts = SectionKind::kCounts;
  constexpr SectionKind kNames = SectionKind::kNames;
  constexpr std::wstring_view kLimit = L"a value outside its limit";
  to.Add("header size", Field(kHeader, field::header::kSize, detail::kHeaderBytes + 1),
         L"the size of the header");
  to.Add("architecture", Field(kHeader, field::header::kArchitecture, 3), kLimit);
  to.Add("offset", Field(kHeader, field::header::kOffset, kPastTheZones), kLimit);
  to.Add("offset below", Field(kHeader, field::header::kOffset, ~std::uint64_t{kPastTheZones} + 1),
         kLimit);
  to.Add("frequency 0", Field(kHeader, field::header::kFrequency, 0), kLimit);
  to.Add("frequency below 0", Field(kHeader, field::header::kFrequency, kHuge), kLimit);
  to.Add("frequency", Field(kHeader, field::header::kFrequency, detail::kMostFrequency + 1),
         kLimit);
  to.Add("counter", Field(kHeader, field::header::kCounter, detail::kMostCounter + 1), kLimit);
  to.Add("counter below 0", Field(kHeader, field::header::kCounter, kHuge), kLimit);
  to.Add("system time", Field(kHeader, field::header::kSystemTime, detail::kMostSystemTime + 1),
         kLimit);
  to.Add("stacks", Field(kHeader, field::header::kStacks, 2), kLimit);
  to.Add("filter", Field(kHeader, field::header::kFilter, 3), kLimit);
  to.Add("first row", Field(kCounts, field::counts::kFirst, detail::kMostRowNumber + 1), kLimit);
  to.Add("rows", Field(kCounts, field::counts::kRows, 1), L"rows instead of 1");
  to.Add("more discarded than rows before the first", Field(kCounts, field::counts::kDiscarded, 1),
         kLimit);
  to.Add("first loss", Field(kCounts, field::counts::kFirstLoss, detail::kMostLosses + 1), kLimit);
  to.Add("last loss", Field(kCounts, field::counts::kLastLoss, detail::kMostLosses + 1), kLimit);
  to.Add("elapsed", Field(kCounts, field::counts::kElapsed, detail::kMostElapsed + 1), kLimit);
  to.Add("complete", Field(kCounts, field::counts::kComplete, 2), kLimit);
  to.Add("ended", Field(kCounts, field::counts::kEnded, 2), kLimit);
  to.Add("reason past the end", Field(kCounts, field::counts::kReason, kFarUnits), kLimit);
  to.Add(
      "reason too long",
      [](QicParts& parts, QicFaults&) {
        Bytes& content = parts.First(kCounts).content;
        const FieldAt length = field::counts::kReason;
        // The reason and an empty filter_reason.
        content.resize(length.at + length.width + ((detail::kMostReasonUnits + 1) * 2) +
                       length.width);
        SetBytes(content, length, detail::kMostReasonUnits + 1);
      },
      kLimit);
  to.Add(
      "counts too long",
      [](QicParts& parts, QicFaults&) { parts.First(kCounts).content.push_back({}); }, kLimit);
  to.Add(
      "drives",
      [](QicParts& parts, QicFaults&) {
        Bytes& content = parts.First(kNames).content;
        content.clear();
        detail::ByteWriter bytes(content);
        bytes.Put(static_cast<std::uint32_t>(detail::kMostDrives + 1));
        for (std::uint32_t i = 0; i <= detail::kMostDrives; ++i) {
          bytes.Put(static_cast<std::uint16_t>(L'C'));
          bytes.PutText(L"");
        }
        bytes.PutText(L"");
        bytes.PutText(L"");
      },
      kLimit);
  to.Add("more drives than there are", Field(kNames, field::names::kDrives, 2), kLimit);
  to.Add("letter", Field(kNames, field::names::kLetter, L'c'), kLimit);
  to.Add("letter below", Field(kNames, field::names::kLetter, L'@'), kLimit);
  to.Add("device past the end", Field(kNames, field::names::kDevice, kFarUnits), kLimit);
  to.Add(
      "names cut before the SID",
      [](QicParts& parts, QicFaults&) {
        Bytes& content = parts.First(kNames).content;
        content.resize(content.size() - sizeof(std::uint16_t));  // The length of an empty SID.
      },
      kLimit);
  to.Add(
      "names too long",
      [](QicParts& parts, QicFaults&) { parts.First(kNames).content.push_back({}); }, kLimit);
  return std::move(to).all();
}

std::vector<Change> IndexChanges() {
  Changes to;
  constexpr SectionKind kChunk = SectionKind::kChunk;
  constexpr std::wstring_view kOrder = L"out of order";
  constexpr std::wstring_view kSize = L"the size in the index";
  constexpr std::wstring_view kCount = L"the count in the index";
  to.Add("kind 0", ChangeEntry(kChunk, [](IndexEntry& e) { e.kind = SectionKind{0}; }),
         L"unknown kind");
  to.Add("kind 9",
         ChangeEntry(kChunk, [](IndexEntry& e) { e.kind = SectionKind{kKindPastTheLast}; }),
         L"unknown kind");
  to.Add("coding", ChangeEntry(kChunk, [](IndexEntry& e) { e.coding = SectionCoding{2}; }),
         L"unknown kind");
  to.Add(
      "counts in the header's place",
      [](QicParts& parts, QicFaults& faults) {
        parts.all().erase(parts.all().begin() + 1);
        faults.entry = [](std::size_t i, IndexEntry& entry) {
          entry.kind = i == 0 ? SectionKind::kCounts : entry.kind;
        };
      },
      kOrder);
  to.Add(
      "a segment after the names",
      [](QicParts& parts, QicFaults&) {
        QicPart chunk = parts.First(kChunk);
        chunk.entry.segment = 1;
        const QicPart names = parts.all().back();
        parts.all().push_back(chunk);
        parts.all().push_back(names);
      },
      kOrder);
  to.Add("a byte in no section",
         ChangeEntry(SectionKind::kNames,
                     [](IndexEntry& e) {
                       --e.stored;
                       --e.length;
                     }),
         L"do not end at the index");
  to.Add(
      "two headers",
      [](QicParts& parts, QicFaults&) {
        parts.all().insert(parts.all().begin(), parts.all().front());
      },
      kOrder);
  to.Add(
      "two counts",
      [](QicParts& parts, QicFaults&) {
        parts.all().insert(parts.all().begin() + 1, parts.all().at(1));
      },
      kOrder);
  to.Add(
      "names twice",
      [](QicParts& parts, QicFaults&) { parts.all().emplace_back(parts.all().back()); }, kOrder);
  to.Add(
      "no counts", [](QicParts& parts, QicFaults&) { parts.all().erase(parts.all().begin() + 1); },
      kOrder);
  to.Add(
      "names without counts",
      [](QicParts& parts, QicFaults&) {
        parts.all().erase(parts.all().begin() + 1, parts.all().end() - 1);
        parts.all().push_back(parts.all().back());
      },
      kOrder);
  to.Add(
      "header and names alone",
      [](QicParts& parts, QicFaults&) {
        parts.all().erase(parts.all().begin() + 1, parts.all().end() - 1);
      },
      L"the trailer, at");
  to.Add(
      "segment 0 without a chunk",
      [](QicParts& parts, QicFaults&) {
        std::erase_if(parts.all(),
                      [](const QicPart& part) { return part.entry.kind == SectionKind::kChunk; });
      },
      kOrder);
  to.Add(
      "tables before chunks",
      [](QicParts& parts, QicFaults&) {
        std::swap(parts.First(kChunk), parts.First(SectionKind::kFrames));
      },
      kOrder);
  to.Add(
      "strings before processes",
      [](QicParts& parts, QicFaults&) {
        std::swap(parts.First(SectionKind::kProcesses), parts.First(SectionKind::kStrings));
      },
      kOrder);
  to.Add(
      "segment 1 first",
      [](QicParts& parts, QicFaults&) {
        for (QicPart& part : parts.all()) {
          part.entry.segment = part.entry.kind >= kChunk && part.entry.kind < SectionKind::kNames;
        }
      },
      kOrder);
  to.Add(
      "a segment left out",
      [](QicParts& parts, QicFaults&) {
        QicPart chunk = parts.First(kChunk);
        chunk.entry.segment = 2;
        parts.all().insert(parts.all().end() - 1, chunk);
      },
      kOrder);
  to.Add(
      "segment 1 without a chunk",
      [](QicParts& parts, QicFaults&) {
        for (QicPart& part : parts.all()) {
          part.entry.segment = part.entry.kind > kChunk && part.entry.kind < SectionKind::kNames;
        }
      },
      kOrder);
  to.Add("header with a segment",
         ChangeEntry(SectionKind::kHeader, [](IndexEntry& e) { e.segment = 1; }), kOrder);
  to.Add("counts with a segment",
         ChangeEntry(SectionKind::kCounts, [](IndexEntry& e) { e.segment = 1; }), kOrder);
  to.Add("names with a segment",
         ChangeEntry(SectionKind::kNames, [](IndexEntry& e) { e.segment = 1; }), kOrder);
  to.Add(
      "no names", [](QicParts& parts, QicFaults&) { parts.all().pop_back(); },
      L"do not end at the index");
  to.Add("offset above", ChangeEntry(kChunk, [](IndexEntry& e) { ++e.offset; }), L"the offset");
  to.Add("offset of another section", ChangeEntry(kChunk, [](IndexEntry& e) { e.offset = 0; }),
         L"the offset");
  to.Add("offset huge", ChangeEntry(kChunk, [](IndexEntry& e) { e.offset = kMinusTwo; }),
         L"the offset");
  to.Add("length 0",
         ChangeEntry(kChunk,
                     [](IndexEntry& e) {
                       e.length = 0;
                       e.stored = 0;
                     }),
         kSize);
  to.Add("length over a section",
         ChangeEntry(kChunk,
                     [](IndexEntry& e) {
                       e.coding = SectionCoding::kCompressed;
                       e.length = static_cast<std::uint32_t>(detail::kSectionBytes) + 1;
                     }),
         kSize);
  to.Add("stored of another length", ChangeEntry(kChunk, [](IndexEntry& e) { --e.stored; }), kSize);
  to.Add("compressed without a gain",
         ChangeEntry(kChunk, [](IndexEntry& e) { e.coding = SectionCoding::kCompressed; }), kSize);
  to.Add("compressed to nothing",
         ChangeEntry(kChunk,
                     [](IndexEntry& e) {
                       e.coding = SectionCoding::kCompressed;
                       e.stored = 0;
                     }),
         kSize);
  to.Add("compressed header",
         ChangeEntry(SectionKind::kHeader,
                     [](IndexEntry& e) {
                       e.coding = SectionCoding::kCompressed;
                       --e.stored;
                     }),
         kSize);
  to.Add(
      "header longer",
      [](QicParts& parts, QicFaults&) { parts.First(SectionKind::kHeader).content.push_back({}); },
      kCount);
  to.Add("rows past the chunk", ChangeEntry(kChunk, [](IndexEntry& e) { e.count = kNumber; }),
         kCount);
  to.Add(
      "part of a frame number",
      [](QicParts& parts, QicFaults&) { parts.First(kChunk).content.push_back({}); }, kCount);
  to.Add("texts past the section",
         ChangeEntry(SectionKind::kStrings, [](IndexEntry& e) { e.count = kNumber; }), kCount);
  to.Add("hash", ChangeEntry(kChunk, [](IndexEntry& e) { e.digest.front() ^= std::byte{1}; }),
         L"the hash");
  to.Add("trailer: magic", Trailer(field::trailer::kMagic, 0), L"no trailer");
  to.Add("trailer: reserved", Trailer(field::trailer::kReserved, 1), L"the trailer, at");
  to.Add("trailer: no entries", Trailer(field::trailer::kEntries, 0), L"the trailer, at");
  to.Add("trailer: too many entries", Trailer(field::trailer::kEntries, detail::kMostSections + 1),
         L"the trailer, at");
  to.Add("trailer: another count", Trailer(field::trailer::kEntries, 4), L"place of the index");
  to.Add("trailer: offset past the end", Trailer(field::trailer::kOffset, kMinusTwo),
         L"place of the index");
  to.Add("trailer: hash", Trailer(field::trailer::kDigest, 0), L"the hash of the index");
  for (const SectionKind kind :
       {SectionKind::kHeader, SectionKind::kCounts, kChunk, SectionKind::kFrames,
        SectionKind::kModules, SectionKind::kProcesses, SectionKind::kStrings,
        SectionKind::kNames}) {
    to.Add("count 0", ChangeEntry(kind, [](IndexEntry& e) { e.count = 0; }), kCount);
    if (kind != kChunk && kind != SectionKind::kStrings) {
      to.Add("one more", ChangeEntry(kind, [](IndexEntry& e) { ++e.count; }), kCount);
    }
  }
  return std::move(to).all();
}

std::vector<Change> RecordChanges() {
  Changes to;
  constexpr SectionKind kChunk = SectionKind::kChunk;
  to.Add("time below 0", Field(kChunk, InRowOne(field::row::kTime), kHuge), L"the time of row 1");
  to.Add("time", Field(kChunk, InRowOne(field::row::kTime), detail::kMostCounter + 1),
         L"the time of row 1");
  to.Add(
      "time past its limit, near the start",
      [](QicParts& parts, QicFaults&) {
        Bytes& header = parts.First(SectionKind::kHeader).content;
        SetBytes(header, field::header::kFrequency, detail::kMostFrequency);
        SetBytes(header, field::header::kCounter, detail::kMostCounter);
        SetBytes(parts.First(kChunk).content, InRowOne(field::row::kTime),
                 detail::kMostCounter + 1);
      },
      L"the time of row 1");
  to.Add("time far from the start",
         Field(kChunk, InRowOne(field::row::kTime),
               std::uint64_t{kMockFrequency} * detail::kMostSeconds * 2),
         L"the time of row 1");
  to.Add("time before 1601",
         Field(SectionKind::kHeader, field::header::kSystemTime, detail::kLeastRowTicks - 1),
         L"the time of row 0");
  to.Add("duration",
         Field(kChunk, InRowOne(field::row::kDuration),
               std::uint64_t{kMockFrequency} * detail::kMostSeconds * 2),
         L"the time of row 1");
  to.Add("duration below 0", Field(kChunk, InRowOne(field::row::kDuration), kHuge),
         L"the time of row 1");
  to.Add("duration below none", Field(kChunk, InRowOne(field::row::kDuration), kMinusTwo),
         L"the time of row 1");
  to.Add("process", Field(kChunk, InRowOne(field::row::kProcess), kPastTheProcesses),
         L"the process of row 1");
  to.Add("process of a marker", Field(kChunk, field::row::kProcess, 1), L"the process of row 0");
  to.Add("path of a marker", Field(kChunk, field::row::kPath, 1), L"the marker of row 0");
  to.Add("detail of a marker", Field(kChunk, field::row::kDetail, 1), L"the marker of row 0");
  to.Add("duration of a marker", Field(kChunk, field::row::kDuration, 0), L"the marker of row 0");
  to.Add(
      "stack of a marker",
      [](QicParts& parts, QicFaults&) {
        Bytes& content = parts.First(SectionKind::kChunk).content;
        SetBytes(content, field::row::kFrames, 1);
        content.resize(content.size() + detail::kFrameNumberBytes);
      },
      L"the marker of row 0");
  to.Add("path", PastTheStrings(kChunk, InRowOne(field::row::kPath)), L"the text of row 1");
  to.Add("detail", PastTheStrings(kChunk, InRowOne(field::row::kDetail)), L"the text of row 1");
  to.Add(
      "more frames than a stack has",
      [](QicParts& parts, QicFaults&) {
        Bytes& content = parts.First(SectionKind::kChunk).content;
        SetBytes(content, InRowOne(field::row::kFrames), kMaxFrames + 1);
        // Enough frame numbers, all 0, for the limit alone to refuse it.
        content.resize(content.size() + ((kMaxFrames + 1) * detail::kFrameNumberBytes));
      },
      L"the stack of row 1");
  to.Add("kind", Field(kChunk, InRowOne(field::row::kKind), kEventKinds),
         L"the operation of row 1");
  to.Add(
      "frame number",
      [](QicParts& parts, QicFaults&) {
        QicPart& chunk = parts.First(SectionKind::kChunk);
        SetBytes(chunk.content,
                 {.at = chunk.entry.count * detail::kRowBytes, .width = detail::kFrameNumberBytes},
                 parts.First(SectionKind::kFrames).entry.count);
      },
      L"the stack of row 1");
  to.Add(
      "fewer frames than the stacks",
      [](QicParts& parts, QicFaults&) {
        Bytes& content = parts.First(SectionKind::kChunk).content;
        content.resize(content.size() - detail::kFrameNumberBytes);
      },
      L"the stack of row");
  to.Add(
      "more frames than the stacks",
      [](QicParts& parts, QicFaults&) {
        Bytes& content = parts.First(SectionKind::kChunk).content;
        content.resize(content.size() + detail::kFrameNumberBytes);
      },
      L"more frames");
  to.Add("module of a frame", Field(SectionKind::kFrames, field::frame_row::kModule, 1),
         L"record 0");
  to.Add("path of a module", PastTheStrings(SectionKind::kModules, field::module_row::kPath),
         L"record 0");
  to.Add("image", PastTheStrings(SectionKind::kProcesses, field::process_row::kImage), L"record 0");
  to.Add("command line", PastTheStrings(SectionKind::kProcesses, field::process_row::kCommandLine),
         L"record 0");
  to.Add("empty text", Field(SectionKind::kStrings, field::text::kUnits, 0), L"record 0");
  to.Add("text past the end",
         Field(SectionKind::kStrings, field::text::kUnits, StringPool::kMaxChars), L"record");
  to.Add(
      "texts longer than the section says",
      [](QicParts& parts, QicFaults&) { parts.First(SectionKind::kStrings).content.push_back({}); },
      L"more than its records");
  return std::move(to).all();
}

}  // namespace qi::capture::test
