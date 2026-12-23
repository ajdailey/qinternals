// CsvRows against CsvReference, byte for byte: every operation, name and stack that needs care,
// across segments and past the caches' bound.

#include "csv_rows.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "csv_reference.h"
#include "mock_modules.h"
#include "qi/capture/csv_exporter.h"
#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
#include "qi/capture/hash_index.h"
#include "qi/common/expected.h"
#include "qi/native/text.h"
#include "text_cache.h"

namespace qi::capture {
namespace {

constexpr std::int64_t kFrequency = 3'000'000;
constexpr std::int64_t kStartCounter = 5'000'000;
constexpr std::uint64_t kStartTime = 134'424'072'000'000'000;  // 2026-12-22 10:00:00 UTC.

constexpr std::int32_t kOneHour = 60;

[[nodiscard]] CsvFormat Format() {
  return {.clock = {.frequency = kFrequency, .counter = kStartCounter, .system_time = kStartTime},
          .offset_minutes = kOneHour};
}

// Compares every row of `store` and returns how many segments they were in.
std::size_t Compare(const CsvFormat& format, const EventStore& store) {
  const StoreView view = store.View();
  detail::CsvRows rows(format);
  const test::CsvReference reference(format);
  std::size_t segments = 0;
  const EventSegment* last = nullptr;
  std::string line;
  for (std::uint64_t number = view.first(); number < view.end(); ++number) {
    const std::optional<EventRow> row = view.At(number);
    if (!row) {
      ADD_FAILURE() << number;
      return 0;
    }
    segments += &row->segment() != last ? 1 : 0;
    last = &row->segment();
    line.clear();
    rows.Append(*row, line);
    const Result<std::string> expected =
        native::Utf16ToUtf8(reference.Row(*row), native::InvalidText::kReplace);
    if (!expected || line != *expected) {
      ADD_FAILURE() << number << ": " << line << "\n" << expected.value_or("no text");
      return 0;
    }
  }
  EXPECT_FALSE(rows.error().has_value());
  return segments;
}

constexpr std::array<std::wstring_view, 12> kTexts{L"",
                                                   L"\\Device\\Mock\\plain.txt",
                                                   L"\\Device\\Mock\\a,b.txt",
                                                   L"\\Device\\Mock\\say \"hi\"",
                                                   L"=mock|x",
                                                   L"\\Device\\Mock\\-x",
                                                   L"@x\ny",
                                                   L"\\Device\\Mock\\\u00e9 \u4e2d.dll",
                                                   L"\\Device\\Mock\\",
                                                   L"+\"",
                                                   L"\tx",
                                                   L"\rx"};
constexpr std::array<std::int64_t, 6> kDurations{kNoDuration, 0, 1, 3'000'001, 40'000'000'007, -9};
constexpr std::array<std::uint32_t, 5> kStatuses{0, 0xC0000022, 0xC0ABCDEF, 0x103, 0x1};
constexpr std::array<std::uint64_t, 6> kNumbers{0, 1, 5, 0x9ABC'DEF0, 0xFFFF'F800'0000'0010, ~0ULL};

// Numbers and list entries that a row's number gives.
class Mix {
 public:
  explicit Mix(std::uint64_t seed) noexcept : state_(seed) {}

  [[nodiscard]] std::uint64_t Next() noexcept { return state_ = MixBits(state_ + 1); }
  [[nodiscard]] std::uint64_t Below(std::uint64_t end) noexcept { return Next() % end; }
  template <typename T, std::size_t N>
  [[nodiscard]] T Of(const std::array<T, N>& list) {
    return list.at(static_cast<std::size_t>(Below(N)));
  }

 private:
  std::uint64_t state_;
};

[[nodiscard]] ProcessInfo MixedProcess(std::uint32_t id) {
  Mix mix(id);
  return {.id = id,
          .key = {.pid = 4 * id, .create_time = 1},
          .parent_pid = id / 2,
          .image = std::wstring(mix.Of(kTexts)),
          .command_line = std::wstring(mix.Of(kTexts))};
}

void AppendMixed(EventStore& store, std::uint32_t number) {
  constexpr std::uint32_t kProcesses = 24;
  constexpr std::uint64_t kSmall = 14;  // Past the last name of a disposition or value type.
  constexpr std::uint64_t kOneFlagOf = 0x100;
  constexpr std::int64_t kBetween = 1'234'567;
  constexpr std::int64_t kBefore = 20'000'000;  // Some rows are older than the clock's reading.
  constexpr std::uint64_t kBase = 0x1000;
  Mix mix(number);
  const ProcessInfo process = MixedProcess(1 + static_cast<std::uint32_t>(mix.Below(kProcesses)));
  const std::uint64_t image = mix.Below(kTexts.size());
  const ModuleInfo module{.id = 1 + image,
                          .base = kBase,
                          .size = kBase,
                          .path = std::wstring(kTexts.at(static_cast<std::size_t>(image)))};
  const test::OneModule modules(module);
  const std::array stack{kBase + mix.Below(kBase), kBase, mix.Of(kNumbers),
                         kBase + mix.Below(kBase)};
  StoredEvent fields;
  fields.time = kStartCounter + (kBetween * number) - kBefore;
  fields.duration = mix.Of(kDurations);
  fields.value = mix.Of(kNumbers);
  fields.value2 = mix.Of(kNumbers);
  fields.tid = number;
  fields.status = mix.Of(kStatuses);
  fields.size = static_cast<std::uint32_t>(mix.Next());
  fields.info = static_cast<std::uint32_t>(mix.Below(2) == 0 ? mix.Next() : mix.Below(kSmall));
  fields.info2 = static_cast<std::uint32_t>(mix.Next());
  fields.kind = static_cast<EventKind>(mix.Below(kEventKinds));
  fields.flags = static_cast<std::uint8_t>(mix.Below(kOneFlagOf));
  store.Append({.fields = fields,
                .process = fields.kind == EventKind::kDropped ? nullptr : &process,
                .path = mix.Of(kTexts),
                .detail = mix.Of(kTexts),
                .stack = {.addresses = std::span(stack).first(mix.Below(stack.size() + 1)),
                          .modules = &modules}});
}

TEST(CsvRowsTest, EveryRowHasTheReferencesBytes) {
  constexpr std::uint32_t kRows = 50'000;
  constexpr std::size_t kSmallChunk = std::size_t{64} << 10;
  constexpr std::size_t kLimit = std::size_t{64} << 20;
  constexpr std::int32_t kMinus930 = -570;
  EventStore store{{.bytes = kLimit, .chunk_bytes = kSmallChunk, .segment_chunks = 4}};
  for (std::uint32_t number = 0; number < kRows; ++number) {
    AppendMixed(store, number);
  }
  CsvFormat format = Format();
  constexpr std::size_t kSegments = 10;
  EXPECT_GT(Compare(format, store), kSegments);
  format.stacks = false;
  format.offset_minutes = kMinus930;
  format.path_text = [](std::wstring_view path) { return std::format(L"C:{},", path); };
  EXPECT_GT(Compare(format, store), kSegments);
}

// A row whose path, detail and image have `character` between ASCII ones, in the reference's bytes.
[[nodiscard]] std::string RowWith(wchar_t character) {
  const std::wstring text = std::format(L"\\a{}b", character);
  const ProcessInfo process{.id = 1, .key = {.pid = 4}, .image = text};
  EventStore store{StoreLimits{}};
  store.Append({.fields = {.kind = EventKind::kRegSetValue},
                .process = &process,
                .path = text,
                .detail = text});
  EXPECT_EQ(Compare(Format(), store), 1U);
  std::string line;
  const StoreView view = store.View();
  if (const std::optional<EventRow> row = view.At(0)) {
    detail::CsvRows(Format()).Append(*row, line);
  }
  return line;
}

TEST(CsvRowsTest, ALoneSurrogateIsTheReplacementCharacter) {
  EXPECT_NE(RowWith(wchar_t{0xD800})
                .find("\\a\xEF\xBF\xBD"
                      "b,"),
            std::string::npos);
}

TEST(CsvRowsTest, AnEmbeddedNulIsKept) {
  EXPECT_NE(RowWith(L'\0').find(std::string("\\a") + '\0' + "b,"), std::string::npos);
}

// A path is asked for once in a segment, whatever rows name it.
TEST(CsvRowsTest, APathIsShownOncePerSegment) {
  const ProcessInfo process{.id = 1, .key = {.pid = 4}, .image = L"mock.exe"};
  EventStore store{StoreLimits{}};
  constexpr int kRows = 100;
  for (int i = 0; i < kRows; ++i) {
    store.Append({.fields = {.kind = EventKind::kFileRead}, .process = &process, .path = L"\\a"});
    store.Append({.fields = {.kind = EventKind::kRegOpenKey, .flags = event_flag::kPartialPath},
                  .process = &process,
                  .path = L"\\a"});
  }
  int calls = 0;
  CsvFormat format = Format();
  format.path_text = [&calls](std::wstring_view path) {
    ++calls;
    return std::wstring(path);
  };
  detail::CsvRows rows(format);
  const StoreView view = store.View();
  std::string text;
  for (std::uint64_t number = 0; number < view.end(); ++number) {
    if (const std::optional<EventRow> row = view.At(number)) {
      rows.Append(*row, text);
    }
  }
  EXPECT_EQ(calls, 2) << "the path, and its partial form";
}

// More paths than a cache holds, each of them twice.
TEST(CsvRowsTest, PathsPastTheCachesBoundAreBuiltAgain) {
  constexpr std::uint32_t kPaths = 14'000;
  constexpr std::size_t kLongTail = 900;
  const std::wstring tail(kLongTail, L'\u4e2d');  // Three bytes each.
  static_assert(kPaths * kLongTail * 3 >
                detail::TextCache::kMostBlocks * detail::TextCache::kBlockBytes);
  const ProcessInfo process{.id = 1, .key = {.pid = 4}, .image = L"mock.exe"};
  constexpr std::size_t kLimit = std::size_t{1024} << 20;
  EventStore store{{.bytes = kLimit}};
  for (std::uint32_t number = 0; number < 2 * kPaths; ++number) {
    const std::wstring path = std::format(L"\\{}{}", number % kPaths, tail);
    store.Append({.fields = {.kind = EventKind::kFileRead}, .process = &process, .path = path});
  }
  EXPECT_EQ(Compare(Format(), store), 1U);
}

}  // namespace
}  // namespace qi::capture
