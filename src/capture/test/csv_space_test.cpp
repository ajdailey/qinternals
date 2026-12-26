// The space a CSV file leaves: the estimate from some of the rows, the refusal before the first
// byte and before a part.

#include "csv_space.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>

#include "csv_rows.h"
#include "qi/capture/csv_exporter.h"
#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
#include "qi/common/error.h"
#include "qi/native/replacing_file.h"

namespace qi::capture::detail {
namespace {

constexpr std::uint64_t kMib = std::uint64_t{1} << 20;
constexpr std::uint64_t kGib = std::uint64_t{1} << 30;
constexpr std::uint32_t kErrorFileTooLarge = 223;
constexpr std::int64_t kFrequency = 1'000;

[[nodiscard]] CsvFormat Format() { return {.clock = {.frequency = kFrequency}, .stacks = false}; }

struct Shape {
  std::uint64_t rows;
  std::size_t length;  // Of the path of every second row.
};

[[nodiscard]] StoreView Rows(Shape shape) {
  const ProcessInfo process{.id = 1, .key = {.pid = 4, .create_time = 1}};
  const std::wstring path(shape.length, L'x');
  EventStore store{StoreLimits{}};
  for (std::uint64_t i = 0; i < shape.rows; ++i) {
    EventDraft draft{.fields = {.time = 1, .kind = EventKind::kFileRead}, .process = &process};
    if (i % 2 == 0) {
      draft.path = path;
    }
    store.Append(draft);
  }
  return store.View();
}

[[nodiscard]] std::uint64_t Written(const StoreView& rows) {
  CsvRows lines(Format());
  std::string text;
  for (std::uint64_t number = rows.first(); number < rows.end(); ++number) {
    if (const std::optional<EventRow> row = rows.At(number)) {
      lines.Append(*row, text);
      text += "\r\n";
    }
  }
  return text.size();
}

TEST(CsvSpaceTest, TheEstimateIsNearTheSizeOfAFileOfManyRows) {
  constexpr std::uint64_t kRows = 50'000;
  constexpr std::size_t kLength = 500;
  const StoreView rows = Rows({.rows = kRows, .length = kLength});
  constexpr double kNear = 0.05;
  const auto written = static_cast<double>(Written(rows));
  EXPECT_NEAR(static_cast<double>(EstimatedCsvBytes(rows, Format(), {})), written, written * kNear);
  EXPECT_EQ(EstimatedCsvBytes(Rows({.rows = 0, .length = 0}), Format(), {}), 0U);
}

// Lines of megabytes: the estimate stops reading rows, and a stop ends it.
TEST(CsvSpaceTest, TheEstimateOfHugeRowsReadsFewOfThem) {
  constexpr std::uint64_t kRows = 100'000;
  constexpr std::size_t kShown = std::size_t{4} << 20;
  const StoreView rows = Rows({.rows = kRows, .length = 1});
  int shown = 0;
  CsvFormat format = Format();
  std::stop_source stop;
  format.path_text = [&](std::wstring_view /*path*/) {
    ++shown;
    if (shown == 1) {
      stop.request_stop();
    }
    return std::wstring(kShown, L'y');
  };
  EXPECT_GT(EstimatedCsvBytes(rows, format, {}), kRows * kShown / 4);
  constexpr int kMostShown = 40;  // 64 MiB of them, and those the cache gave up.
  EXPECT_LE(shown, kMostShown);
  shown = 0;
  static_cast<void>(EstimatedCsvBytes(rows, format, stop.get_token()));
  EXPECT_EQ(shown, 0);
}

[[nodiscard]] std::uint32_t CodeOf(const std::optional<Error>& error) {
  return error ? error->code() : 0;
}
[[nodiscard]] std::wstring TextOf(const std::optional<Error>& error) {
  return error ? error->ToString() : std::wstring();
}

// 1 GiB stays free, a 20th of a small volume; a file of up to 256 MiB is never refused.
TEST(CsvSpaceTest, AFileIsRefusedAtTheStartWhenHalfTheEstimateDoesNotFit) {
  constexpr native::VolumeSpace kSpace{.free = 20 * kGib, .total = 500 * kGib};
  const CsvSpaceLimits limits;
  EXPECT_EQ(KeptFree(kSpace.total, limits), kGib);
  constexpr std::uint64_t kSmallVolume = 4000 * kMib;
  EXPECT_EQ(KeptFree(kSmallVolume, limits), 200 * kMib);
  constexpr std::uint64_t kRoom = 19 * kGib;
  EXPECT_EQ(RefusedAtStart(2 * kRoom, kSpace, limits), std::nullopt);
  constexpr std::uint64_t kHuge = 48 * kGib;
  const std::optional<Error> refused = RefusedAtStart(kHuge, kSpace, limits);
  EXPECT_EQ(CodeOf(refused), kErrorFileTooLarge);
  EXPECT_TRUE(TextOf(refused).starts_with(
      L"the CSV file would have about 48.0 GB, 20.0 GB is free on its disk, and 1.0 GB must stay "
      L"free"))
      << TextOf(refused);
  constexpr native::VolumeSpace kFull{.free = 0, .total = 500 * kGib};
  EXPECT_EQ(RefusedAtStart(2 * CsvSpaceLimits::kAlways, kFull, limits), std::nullopt);
}

TEST(CsvSpaceTest, APartIsRefusedWhenTooLittleStaysFree) {
  constexpr std::uint64_t kTotal = 500 * kGib;
  const CsvSpaceLimits limits;
  EXPECT_EQ(RefusedPart(kGib, kMib, {.free = kGib + kMib, .total = kTotal}, limits), std::nullopt);
  const std::optional<Error> refused =
      RefusedPart(kGib, kMib, {.free = kGib + kMib - 1, .total = kTotal}, limits);
  EXPECT_EQ(CodeOf(refused), kErrorFileTooLarge);
  EXPECT_TRUE(TextOf(refused).contains(L"has 1.0 GB so far")) << TextOf(refused);
  EXPECT_EQ(RefusedPart(CsvSpaceLimits::kAlways - kMib, kMib, {.free = 0, .total = kTotal}, limits),
            std::nullopt)
      << "a file this small is left to the disk";
}

}  // namespace
}  // namespace qi::capture::detail
