// The loader walk over a buffer (BufferRemoteMemory): a whole list, and each way a list can end
// early, each reported as a LoaderWalkEnd, never a hang or a failed read.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <span>
#include <vector>

#include "fake_loader.h"
#include "layouts/layout_readers.h"
#include "layouts/layout_table.h"
#include "layouts/peb_loader.h"
#include "remote_memory.h"

namespace qi::native {
namespace {

using layouts::LoaderLimits;
using layouts::LoaderWalkEnd;
using layouts::ProcessWidth;
using testing::FakeLoader;

constexpr std::uint32_t kBuild = 26300;
constexpr std::size_t kEntries = 5;
constexpr std::size_t kMaxLinks = 64;
constexpr std::uint64_t kOutside = 0xDEAD0000;  // Outside the buffer.

[[nodiscard]] const layouts::PebLoaderOffsets& Offsets(ProcessWidth width) {
  return layouts::FindRow(layouts::PebLoaderRows(), kBuild, width)->offsets;
}

[[nodiscard]] Result<layouts::LoaderList> Walk(const FakeLoader& loader, ProcessWidth width,
                                               const LoaderLimits& limits = {.links = kMaxLinks}) {
  const BufferRemoteMemory memory(FakeLoader::kBase, loader.bytes());
  return layouts::ReadLoaderList(memory, FakeLoader::kBase, Offsets(width), width, limits);
}

TEST(LoaderWalkTest, ReadsAWholeList) {
  const FakeLoader loader(Offsets(ProcessWidth::k64), ProcessWidth::k64, kEntries);
  const Result<layouts::LoaderList> list = Walk(loader, ProcessWidth::k64);
  ASSERT_TRUE(list) << list.error().ToString();
  EXPECT_EQ(list->end, LoaderWalkEnd::kComplete);
  ASSERT_EQ(list->entries.size(), kEntries);
  for (std::size_t i = 0; i < kEntries; ++i) {
    EXPECT_EQ(list->entries.at(i).dll_base, FakeLoader::DllBase(i));
    EXPECT_EQ(list->entries.at(i).base_name, L"module.dll");
    EXPECT_EQ(list->entries.at(i).load_count, i + 1);
  }
}

TEST(LoaderWalkTest, ReadsAWow64List) {
  const FakeLoader loader(Offsets(ProcessWidth::kWow64), ProcessWidth::kWow64, kEntries);
  const Result<layouts::LoaderList> list = Walk(loader, ProcessWidth::kWow64);
  ASSERT_TRUE(list) << list.error().ToString();
  EXPECT_EQ(list->end, LoaderWalkEnd::kComplete);
  ASSERT_EQ(list->entries.size(), kEntries);
  EXPECT_EQ(list->entries.back().full_name, L"C:\\mock\\module.dll");
}

TEST(LoaderWalkTest, AnEmptyListIsComplete) {
  const FakeLoader loader(Offsets(ProcessWidth::k64), ProcessWidth::k64, 0);
  const Result<layouts::LoaderList> list = Walk(loader, ProcessWidth::k64);
  ASSERT_TRUE(list) << list.error().ToString();
  EXPECT_EQ(list->end, LoaderWalkEnd::kComplete);
  EXPECT_TRUE(list->entries.empty());
}

TEST(LoaderWalkTest, ALinkBackToAnEntryIsACycle) {
  FakeLoader loader(Offsets(ProcessWidth::k64), ProcessWidth::k64, kEntries);
  // The last entry links back to the second: the walk meets it again.
  loader.WritePointer(FakeLoader::Entry(kEntries - 1), FakeLoader::Entry(1));
  const Result<layouts::LoaderList> list = Walk(loader, ProcessWidth::k64);
  ASSERT_TRUE(list) << list.error().ToString();
  EXPECT_EQ(list->end, LoaderWalkEnd::kCycle);
  EXPECT_EQ(list->entries.size(), kEntries);
}

TEST(LoaderWalkTest, AnEntryLinkingToItselfIsACycle) {
  FakeLoader loader(Offsets(ProcessWidth::k64), ProcessWidth::k64, kEntries);
  loader.WritePointer(FakeLoader::Entry(2), FakeLoader::Entry(2));
  const Result<layouts::LoaderList> list = Walk(loader, ProcessWidth::k64);
  ASSERT_TRUE(list) << list.error().ToString();
  EXPECT_EQ(list->end, LoaderWalkEnd::kCycle);
  EXPECT_EQ(list->entries.size(), 3U);
}

TEST(LoaderWalkTest, ABlinkThatDoesNotNameThePreviousEntryIsAChange) {
  FakeLoader loader(Offsets(ProcessWidth::k64), ProcessWidth::k64, kEntries);
  loader.WritePointer(FakeLoader::Entry(3) + loader.PointerSize(), FakeLoader::Entry(0));
  const Result<layouts::LoaderList> list = Walk(loader, ProcessWidth::k64);
  ASSERT_TRUE(list) << list.error().ToString();
  EXPECT_EQ(list->end, LoaderWalkEnd::kChanged);
  EXPECT_EQ(list->entries.size(), 3U);
}

TEST(LoaderWalkTest, ANullOrUnreadableLinkIsAChange) {
  FakeLoader null_link(Offsets(ProcessWidth::k64), ProcessWidth::k64, kEntries);
  null_link.WritePointer(FakeLoader::Entry(1), 0);
  const Result<layouts::LoaderList> stopped = Walk(null_link, ProcessWidth::k64);
  ASSERT_TRUE(stopped) << stopped.error().ToString();
  EXPECT_EQ(stopped->end, LoaderWalkEnd::kChanged);
  EXPECT_EQ(stopped->entries.size(), 2U);

  FakeLoader outside(Offsets(ProcessWidth::k64), ProcessWidth::k64, kEntries);
  outside.WritePointer(FakeLoader::Entry(1), kOutside);
  const Result<layouts::LoaderList> unreadable = Walk(outside, ProcessWidth::k64);
  ASSERT_TRUE(unreadable) << unreadable.error().ToString();
  EXPECT_EQ(unreadable->end, LoaderWalkEnd::kChanged);
}

TEST(LoaderWalkTest, AHeadBlinkThatMissesTheLastEntryIsAChange) {
  FakeLoader loader(Offsets(ProcessWidth::k64), ProcessWidth::k64, kEntries);
  loader.WritePointer(loader.Head() + loader.PointerSize(), FakeLoader::Entry(0));
  const Result<layouts::LoaderList> list = Walk(loader, ProcessWidth::k64);
  ASSERT_TRUE(list) << list.error().ToString();
  EXPECT_EQ(list->end, LoaderWalkEnd::kChanged);
  EXPECT_EQ(list->entries.size(), kEntries);
}

TEST(LoaderWalkTest, TheLinkCapEndsALongList) {
  const FakeLoader loader(Offsets(ProcessWidth::k64), ProcessWidth::k64, kEntries);
  const Result<layouts::LoaderList> list = Walk(loader, ProcessWidth::k64, {.links = 2});
  ASSERT_TRUE(list) << list.error().ToString();
  EXPECT_EQ(list->end, LoaderWalkEnd::kTooLong);
  EXPECT_EQ(list->entries.size(), 2U);
}

TEST(LoaderWalkTest, NamesPastTheirLimitEndTheList) {
  constexpr std::size_t kNames =
      std::size(L"C:\\mock\\module.dll") - 1 + std::size(L"module.dll") - 1;
  constexpr std::size_t kBytes = kEntries * kNames * sizeof(wchar_t);
  const FakeLoader loader(Offsets(ProcessWidth::k64), ProcessWidth::k64, kEntries);
  const Result<layouts::LoaderList> whole =
      Walk(loader, ProcessWidth::k64, {.links = kMaxLinks, .name_bytes = kBytes});
  ASSERT_TRUE(whole) << whole.error().ToString();
  EXPECT_EQ(whole->end, LoaderWalkEnd::kComplete);
  const Result<layouts::LoaderList> cut =
      Walk(loader, ProcessWidth::k64, {.links = kMaxLinks, .name_bytes = kBytes - 1});
  ASSERT_TRUE(cut) << cut.error().ToString();
  EXPECT_EQ(cut->end, LoaderWalkEnd::kTooLong);
  EXPECT_EQ(cut->entries.size(), kEntries - 1);
}

TEST(LoaderWalkTest, AnUnreadablePebFails) {
  const FakeLoader loader(Offsets(ProcessWidth::k64), ProcessWidth::k64, kEntries);
  const BufferRemoteMemory memory(FakeLoader::kBase, loader.bytes());
  EXPECT_FALSE(layouts::ReadLoaderList(memory, FakeLoader::kBase - FakeLoader::kSlot,
                                       Offsets(ProcessWidth::k64), ProcessWidth::k64,
                                       {.links = kMaxLinks}));
}

TEST(LoaderWalkTest, TheFirstEntriesFailOnABrokenList) {
  FakeLoader loader(Offsets(ProcessWidth::k64), ProcessWidth::k64, kEntries);
  loader.WritePointer(FakeLoader::Entry(kEntries - 1), FakeLoader::Entry(1));
  const BufferRemoteMemory memory(FakeLoader::kBase, loader.bytes());
  EXPECT_FALSE(layouts::ReadFirstLoaderEntries(
      memory, FakeLoader::kBase, Offsets(ProcessWidth::k64), ProcessWidth::k64, kMaxLinks));
  const Result<std::vector<layouts::LoaderEntry>> first = layouts::ReadFirstLoaderEntries(
      memory, FakeLoader::kBase, Offsets(ProcessWidth::k64), ProcessWidth::k64, 2);
  ASSERT_TRUE(first) << first.error().ToString();
  EXPECT_EQ(first->size(), 2U);
}

TEST(LoaderWalkTest, ABufferReadOutsideItsBytesFails) {
  constexpr std::uint64_t kBufferBase = 0x1000;
  constexpr std::size_t kBufferBytes = 16;
  constexpr std::size_t kRead = 8;
  const std::vector<std::byte> bytes(kBufferBytes);
  const BufferRemoteMemory memory(kBufferBase, bytes);
  std::vector<std::byte> out(kRead);
  EXPECT_TRUE(memory.Read(kBufferBase + kBufferBytes - kRead, out));
  EXPECT_FALSE(memory.Read(kBufferBase + kBufferBytes - kRead + 1, out));
  EXPECT_FALSE(memory.Read(kBufferBase - 1, out));
  EXPECT_FALSE(memory.Read(~std::uint64_t{0} - kRead + 1, out));
}

}  // namespace
}  // namespace qi::native
