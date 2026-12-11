#include "layouts/layout_table.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>

#include "layouts/peb_loader.h"
#include "layouts/process_parameters.h"

namespace qi::native::layouts {
namespace {

struct MockOffsets {
  std::uint32_t field = 0;
};

constexpr std::uint32_t kFirst = 20000;
constexpr std::uint32_t kLast = 20999;
constexpr std::uint32_t kNext = 21000;
constexpr std::uint32_t kNextLast = 21999;

constexpr std::array kMockRows = {
    LayoutRow<MockOffsets>{.builds = {.first = kFirst, .last = kLast},
                           .width = ProcessWidth::k64,
                           .offsets = {.field = 1},
                           .verified_x64 = {},
                           .verified_arm64 = {}},
    LayoutRow<MockOffsets>{.builds = {.first = kNext, .last = kNextLast},
                           .width = ProcessWidth::k64,
                           .offsets = {.field = 2},
                           .verified_x64 = {},
                           .verified_arm64 = {}},
    LayoutRow<MockOffsets>{.builds = {.first = kFirst, .last = kNextLast},
                           .width = ProcessWidth::kWow64,
                           .offsets = {.field = 3},
                           .verified_x64 = {},
                           .verified_arm64 = {}},
};

TEST(LayoutTableTest, FindsTheRowCoveringTheBuildAndWidth) {
  const std::span<const LayoutRow<MockOffsets>> rows = kMockRows;
  EXPECT_EQ(FindRow(rows, kFirst, ProcessWidth::k64), &kMockRows.at(0));
  EXPECT_EQ(FindRow(rows, kLast, ProcessWidth::k64), &kMockRows.at(0));
  EXPECT_EQ(FindRow(rows, kNext, ProcessWidth::k64), &kMockRows.at(1));
  EXPECT_EQ(FindRow(rows, kNext, ProcessWidth::kWow64), &kMockRows.at(2));
}

TEST(LayoutTableTest, NoRowOutsideEveryRange) {
  const std::span<const LayoutRow<MockOffsets>> rows = kMockRows;
  EXPECT_EQ(FindRow(rows, kFirst - 1, ProcessWidth::k64), nullptr);
  EXPECT_EQ(FindRow(rows, kNextLast + 1, ProcessWidth::k64), nullptr);
  EXPECT_EQ(FindRow(rows, 0, ProcessWidth::kWow64), nullptr);
}

// Every row has first <= last and no two rows of one width share a build.
template <typename Offsets>
void ExpectWellFormed(std::span<const LayoutRow<Offsets>> rows) {
  for (auto row = rows.begin(); row != rows.end(); ++row) {
    EXPECT_LE(row->builds.first, row->builds.last) << "row " << (row - rows.begin());
    for (auto other = std::next(row); other != rows.end(); ++other) {
      const bool overlap = row->width == other->width && row->builds.first <= other->builds.last &&
                           other->builds.first <= row->builds.last;
      EXPECT_FALSE(overlap) << "rows " << (row - rows.begin()) << " and " << (other - rows.begin());
    }
  }
}

TEST(LayoutTableTest, TablesAreWellFormed) {
  ExpectWellFormed(PebLoaderRows());
  ExpectWellFormed(ProcessParametersRows());
}

TEST(LayoutTableTest, LoaderEntrySizeHoldsEveryField) {
  for (const LayoutRow<PebLoaderOffsets>& row : PebLoaderRows()) {
    const PebLoaderOffsets& o = row.offsets;
    const std::size_t pointer = PointerSize(row.width);
    // UNICODE_STRING: two 16-bit lengths, then the pointer-aligned Buffer.
    const std::size_t unicode_string = 2 * pointer;
    const std::size_t list_entry = 2 * pointer;
    for (const std::size_t end :
         {o.entry_dll_base + pointer, o.entry_size_of_image + sizeof(std::uint32_t),
          o.entry_full_name + unicode_string, o.entry_base_name + unicode_string,
          o.entry_flags + sizeof(std::uint32_t),
          o.entry_obsolete_load_count + sizeof(std::uint16_t), o.entry_ddag_node + pointer,
          o.entry_node_module_link + list_entry, o.entry_load_time + sizeof(std::uint64_t),
          o.entry_load_reason + sizeof(std::uint32_t)}) {
      EXPECT_LE(end, o.entry_size);
    }
  }
}

}  // namespace
}  // namespace qi::native::layouts
