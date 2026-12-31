// The rundown's collector: it names each MapFileDCStart view that has an end event, by the image
// event of any such view with its file key, else by the key's name event, leaves a key with two
// image names unnamed, and counts what it read, refused and saw reported lost.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

#include "qi/etw/classic_events.h"
#include "qi/etw/map_file_rundown.h"
#include "qi/native/etw_calls.h"
#include "qi/test_support/rundown_report.h"
#include "rundown_events.h"

namespace qi::etw {
namespace {

using test::FileIo;
using test::Image;
using test::ImagePayload;
using test::kHighBase;
using test::kLowBase;
using test::kNamedKey;
using test::kNamelessKey;
using test::kOtherBase;
using test::kViewSize;
using test::MapPayload;
using test::NamePayload;

TEST(RundownCollectorTest, ViewsAreNamedByTheirFileKeysNameEvent) {
  RundownCollector collector;
  const std::vector<std::byte> named = MapPayload({.base = kLowBase, .key = kNamedKey});
  const std::vector<std::byte> nameless = MapPayload({.base = kHighBase, .key = kNamelessKey});
  const std::vector<std::byte> later_map = MapPayload({.base = kOtherBase, .key = kNamedKey});
  const std::vector<std::byte> name = NamePayload(kNamedKey, L"\\Device\\HarddiskVolume9\\v.dll");
  const std::vector<std::byte> cut(sizeof(std::uint64_t) - 1);  // Neither event reads.
  collector.Add(FileIo(file_io::kMapFileRundownStart, named));
  collector.Add(FileIo(file_io::kMapFileRundownStart, nameless));
  collector.Add(FileIo(file_io::kMapFile, later_map));            // Not the rundown's.
  collector.Add(FileIo(file_io::kMapFileRundownEnd, later_map));  // Not a view.
  collector.Add(FileIo(file_io::kMapFileRundownEnd, named));
  collector.Add(FileIo(file_io::kFileRundown, name));
  collector.Add(FileIo(file_io::kMapFileRundownStart, cut));
  collector.Add(FileIo(file_io::kName, cut));
  native::EtwEvent other = FileIo(file_io::kMapFileRundownStart, named);
  other.provider = kProcessClass;
  collector.Add(other);

  const std::vector<MappedView> views = collector.Views();
  ASSERT_EQ(views.size(), 2U);
  EXPECT_EQ(views.at(0), (MappedView{.pid = 4,
                                     .base = kLowBase,
                                     .size = kViewSize,
                                     .file_key = kNamedKey,
                                     .name_event = true,
                                     .image_name = false,
                                     .nt_path = L"\\Device\\HarddiskVolume9\\v.dll"}));
  EXPECT_TRUE(views.at(1).nt_path.empty());
  EXPECT_EQ(views.at(1).file_key, kNamelessKey);
  EXPECT_FALSE(views.at(1).name_event);
  const RundownCounts counts = collector.Counts();
  EXPECT_EQ(counts.FileIoEvents(file_io::kMapFileRundownStart), 3U);
  EXPECT_EQ(counts.FileIoEvents(file_io::kMapFile), 1U);
  EXPECT_EQ(counts.FileIoEvents(file_io::kName), 1U);
  EXPECT_EQ(counts.FileIoEvents(file_io::kFileCreate), 0U);
  EXPECT_EQ(counts.FileIoEvents(file_io::kFileRundown), 1U);
  EXPECT_EQ(counts.name_sizes.smallest, cut.size());
  EXPECT_EQ(counts.file_rundown_sizes.smallest, name.size());
  EXPECT_EQ(counts.file_rundown_sizes.largest, name.size());
  ASSERT_EQ(counts.others.size(), 1U);
  EXPECT_EQ(counts.others.front().provider, kProcessClass);
  EXPECT_EQ(counts.others.front().events, 1U);
  EXPECT_EQ(counts.image_starts, 0U);
  EXPECT_EQ(counts.views_named_by_event, 1U);
  EXPECT_EQ(counts.views_named_by_image, 0U);
  EXPECT_EQ(counts.view_keys, 2U);
  EXPECT_EQ(counts.keys_without_name, 1U);
  EXPECT_EQ(counts.decode_failures, 2U);
  const std::wstring first =
      counts.first_failure ? counts.first_failure->ToString() : std::wstring();
  EXPECT_NE(first.find(L"map event"), std::wstring::npos) << first;
  EXPECT_EQ(counts.lost_notices, 0U);
}

// The image of another process names System's view of the file, whose views alone are asked for.
TEST(RundownCollectorTest, TheViewsOfOneProcessAreNamedByAll) {
  constexpr std::uint32_t kOther = 700;
  const test::View system{.base = kLowBase, .key = kNamedKey};
  const test::View other{.base = kHighBase, .key = kNamedKey, .pid = kOther};
  RundownCollector collector;
  for (const test::View& view : {system, other}) {
    const std::vector<std::byte> map = MapPayload(view);
    collector.Add(FileIo(file_io::kMapFileRundownStart, map));
    collector.Add(FileIo(file_io::kMapFileRundownEnd, map));
  }
  const std::vector<std::byte> image =
      ImagePayload({.base = kHighBase, .pid = kOther}, L"\\Device\\Mock\\a.dll");
  collector.Add(Image(image));
  const std::vector<MappedView> views = collector.Views(4);
  ASSERT_EQ(views.size(), 1U);
  EXPECT_EQ(views.at(0).base, kLowBase);
  EXPECT_EQ(views.at(0).nt_path, L"\\Device\\Mock\\a.dll");
  EXPECT_EQ(collector.Views().size(), 2U);
}

// Names of the largest size, each another: those past the limit leave their files unnamed, and the
// rundown is not complete. The same name again takes nothing.
TEST(RundownCollectorTest, NamesAreLimitedTogether) {
  constexpr std::size_t kLength = 32'000;
  constexpr std::size_t kFit = RundownCollector::kMostNameBytes / (kLength * sizeof(wchar_t));
  RundownCollector collector;
  std::wstring name(kLength, L'x');
  for (std::size_t i = 0; i < kFit + 2; ++i) {
    const std::uint64_t key = kNamedKey + i;
    const std::wstring number = std::format(L"{:08}", std::min(i, kFit));
    name.replace(0, number.size(), number);
    const std::vector<std::byte> payload = NamePayload(key, name);
    collector.Add(FileIo(file_io::kFileCreate, payload));
    collector.Add(FileIo(file_io::kFileCreate, payload));
  }
  const RundownCounts counts = collector.Counts();
  EXPECT_EQ(counts.decode_failures, 4U) << "the last two names, twice each";
  EXPECT_FALSE(counts.Complete());
}

constexpr std::uint32_t kOtherPid = 700;
constexpr std::uint32_t kThirdPid = 800;
constexpr const wchar_t* kImagePath = L"\\Device\\HarddiskVolume9\\mock\\a.dll";
constexpr const wchar_t* kOtherPath = L"\\Device\\HarddiskVolume9\\mock\\b.dll";

// Adds `maps`, then the name event of kNamedKey when `name` is set, then `images`.
void Feed(RundownCollector& collector, const std::vector<test::View>& maps,
          const std::vector<std::vector<std::byte>>& images, const wchar_t* name = nullptr) {
  for (const test::View& map : maps) {
    const std::vector<std::byte> payload = MapPayload(map);
    collector.Add(FileIo(file_io::kMapFileRundownStart, payload));
  }
  if (name != nullptr) {
    const std::vector<std::byte> payload = NamePayload(kNamedKey, name);
    collector.Add(FileIo(file_io::kFileRundown, payload));
  }
  for (const std::vector<std::byte>& payload : images) {
    collector.Add(Image(payload));
  }
}

void AddEnd(RundownCollector& collector, const test::View& view) {
  const std::vector<std::byte> payload = MapPayload(view);
  collector.Add(FileIo(file_io::kMapFileRundownEnd, payload));
}

void AddEnds(RundownCollector& collector, const std::vector<test::View>& views) {
  for (const test::View& view : views) {
    AddEnd(collector, view);
  }
}

// System has no image event: another process's view of the same file key names System's.
TEST(RundownCollectorTest, AnImageEventNamesEveryViewOfItsFileKey) {
  RundownCollector collector;
  const std::vector<test::View> maps{{.base = kLowBase, .key = kNamedKey},
                                     {.base = kHighBase, .key = kNamedKey, .pid = kOtherPid},
                                     {.base = kOtherBase, .key = kNamelessKey}};
  Feed(collector, maps, {ImagePayload({.base = kHighBase, .pid = kOtherPid}, kImagePath)});
  AddEnds(collector, maps);
  const std::vector<MappedView> views = collector.Views();
  ASSERT_EQ(views.size(), 3U);
  EXPECT_EQ(views.at(0), (MappedView{.pid = 4,
                                     .base = kLowBase,
                                     .size = kViewSize,
                                     .file_key = kNamedKey,
                                     .name_event = false,
                                     .image_name = true,
                                     .nt_path = kImagePath}));
  EXPECT_EQ(views.at(1).nt_path, kImagePath);
  EXPECT_TRUE(views.at(2).nt_path.empty());
  EXPECT_FALSE(views.at(2).image_name);
  const RundownCounts counts = collector.Counts();
  EXPECT_EQ(counts.image_starts, 1U);
  EXPECT_EQ(counts.views_named_by_event, 0U);
  EXPECT_EQ(counts.views_named_by_image, 2U);
  EXPECT_EQ(counts.keys_with_two_images, 0U);
  EXPECT_EQ(counts.view_keys, 2U);
  EXPECT_EQ(counts.keys_without_name, 1U);
}

// A file with two hard links has two names: the image of a view still mapped at the stop is the
// key's file.
TEST(RundownCollectorTest, AnImagesNameStandsOverANameEventThatDiffers) {
  RundownCollector collector;
  const std::vector<test::View> maps{{.base = kLowBase, .key = kNamedKey, .pid = kOtherPid},
                                     {.base = kHighBase, .key = kNamedKey}};
  Feed(collector, maps, {ImagePayload({.base = kLowBase, .pid = kOtherPid}, kImagePath)},
       kOtherPath);
  AddEnds(collector, maps);
  ASSERT_EQ(collector.Views().size(), 2U);
  for (const MappedView& view : collector.Views()) {
    EXPECT_EQ(view.nt_path, kImagePath);
    EXPECT_TRUE(view.image_name);
    EXPECT_TRUE(view.name_event);
  }
  const RundownCounts counts = collector.Counts();
  EXPECT_EQ(counts.keys_image_not_event, 1U);
  EXPECT_EQ(counts.keys_with_two_images, 0U);
  EXPECT_EQ(counts.views_named_by_event, 0U);
  EXPECT_EQ(counts.views_named_by_image, 2U);
  EXPECT_EQ(counts.views_without_end, 0U);
  EXPECT_EQ(counts.keys_without_name, 0U);
}

// The report lists the first of them, without the names of users.
TEST(RundownCollectorTest, TheKeysNamedApartAreListedUpToABound) {
  constexpr std::uint64_t kKeys = kMostNameConflicts + 2;
  RundownCollector collector;
  for (std::uint64_t i = 1; i <= kKeys; ++i) {
    const test::View view{.base = i * kLowBase, .key = i, .pid = kOtherPid};
    const std::vector<std::byte> map = MapPayload(view);
    const std::vector<std::byte> name =
        NamePayload(i, L"\\Device\\HarddiskVolume9\\Users\\mockuser\\b.dll");
    const std::vector<std::byte> image =
        ImagePayload({.base = view.base, .pid = kOtherPid}, kImagePath);
    collector.Add(FileIo(file_io::kMapFileRundownStart, map));
    collector.Add(FileIo(file_io::kFileRundown, name));
    collector.Add(Image(image));
    collector.Add(FileIo(file_io::kMapFileRundownEnd, map));
  }
  const RundownCounts counts = collector.Counts();
  EXPECT_EQ(counts.keys_image_not_event, kKeys);
  ASSERT_EQ(counts.name_conflicts.size(), kMostNameConflicts);
  EXPECT_EQ(counts.name_conflicts.front(),
            (NameConflict{.image = kImagePath,
                          .event = L"\\Device\\HarddiskVolume9\\Users\\mockuser\\b.dll"}));
  const std::wstring lines = test_support::NameConflictLines(counts);
  EXPECT_TRUE(
      lines.starts_with(L"\n  image \\Device\\HarddiskVolume9\\mock\\a.dll, name event "
                        L"\\Device\\HarddiskVolume9\\Users\\(user)\\b.dll\n"))
      << lines;
  EXPECT_FALSE(lines.contains(L"mockuser"));
}

TEST(RundownCollectorTest, AReportNamesNoUser) {
  EXPECT_EQ(test_support::WithoutUserNames(L"\\Device\\V\\USERS\\mock name\\x\\users\\other"),
            L"\\Device\\V\\USERS\\(user)\\x\\users\\(user)");
  EXPECT_EQ(test_support::WithoutUserNames(L"\\Device\\V\\Windows\\a.dll"),
            L"\\Device\\V\\Windows\\a.dll");
}

// An image names nothing once its own view is gone, and a view without an end event has no name:
// the key or the base can be another file's.
TEST(RundownCollectorTest, AnImageWhoseViewHasNoEndEventNamesNothing) {
  const std::vector<test::View> maps{{.base = kLowBase, .key = kNamedKey, .pid = kOtherPid},
                                     {.base = kHighBase, .key = kNamedKey}};
  const std::vector<std::vector<std::byte>> image{
      ImagePayload({.base = kLowBase, .pid = kOtherPid}, kImagePath)};
  RundownCollector unloaded;
  Feed(unloaded, maps, image);
  AddEnd(unloaded, maps.back());
  for (const MappedView& view : unloaded.Views()) {
    EXPECT_TRUE(view.nt_path.empty()) << view.base;
  }
  EXPECT_EQ(unloaded.Counts().keys_without_name, 1U);

  RundownCollector event_left;
  Feed(event_left, maps, image, kOtherPath);
  AddEnd(event_left, maps.back());
  EXPECT_TRUE(event_left.Views().front().nt_path.empty());
  EXPECT_EQ(event_left.Views().back().nt_path, kOtherPath) << "the image of a gone view is no name";
  EXPECT_EQ(event_left.Counts().keys_image_not_event, 0U);

  RundownCollector other_gone;
  Feed(other_gone, maps, image);
  AddEnd(other_gone, maps.front());
  EXPECT_EQ(other_gone.Views().front().nt_path, kImagePath);
  EXPECT_TRUE(other_gone.Views().back().nt_path.empty());
  EXPECT_EQ(other_gone.Counts().views_without_end, 1U);
}

// Names that differ in case only are the same name.
TEST(RundownCollectorTest, ANameEventThatAgreesWithTheImageNamesEveryViewOfTheKey) {
  std::wstring upper = kImagePath;
  std::ranges::transform(upper, upper.begin(),
                         [](wchar_t c) { return c >= L'a' && c <= L'z' ? c - L'a' + L'A' : c; });
  RundownCollector collector;
  const std::vector<test::View> maps{{.base = kLowBase, .key = kNamedKey, .pid = kOtherPid},
                                     {.base = kHighBase, .key = kNamedKey}};
  Feed(collector, maps, {ImagePayload({.base = kLowBase, .pid = kOtherPid}, kImagePath)},
       upper.c_str());
  AddEnds(collector, maps);
  ASSERT_EQ(collector.Views().size(), 2U);
  for (const MappedView& view : collector.Views()) {
    EXPECT_EQ(view.nt_path, upper);
    EXPECT_FALSE(view.image_name);
  }
  EXPECT_EQ(collector.Counts().views_named_by_event, 2U);
  EXPECT_EQ(collector.Counts().keys_image_not_event, 0U);
}

// Without an image, a name event names only a view with an end event of its process, base and key.
TEST(RundownCollectorTest, ANameEventWithoutAnImageNamesOnlyAViewStillMappedAtTheStop) {
  RundownCollector collector;
  Feed(collector,
       {{.base = kLowBase, .key = kNamedKey},
        {.base = kHighBase, .key = kNamedKey},
        {.base = kOtherBase, .key = kNamedKey}},
       {}, kOtherPath);
  AddEnd(collector, {.base = kLowBase, .key = kNamedKey});
  AddEnd(collector, {.base = kHighBase, .key = kNamedKey, .pid = kOtherPid});
  AddEnd(collector, {.base = kOtherBase, .key = kNamelessKey});
  const std::vector<MappedView> views = collector.Views();
  ASSERT_EQ(views.size(), 3U);
  EXPECT_EQ(views.at(0).nt_path, kOtherPath);
  EXPECT_TRUE(views.at(1).nt_path.empty()) << "the end event is another process's";
  EXPECT_TRUE(views.at(2).nt_path.empty()) << "the end event has another key";
  const RundownCounts counts = collector.Counts();
  EXPECT_EQ(counts.views_named_by_event, 1U);
  EXPECT_EQ(counts.views_without_end, 2U);
  EXPECT_EQ(counts.keys_without_name, 0U);
}

// Unrelated views share key 0, so neither an image nor a name event names it.
TEST(RundownCollectorTest, FileKeyZeroIsNeverNamed) {
  RundownCollector images;
  Feed(images, {{.base = kLowBase}}, {ImagePayload({.base = kLowBase}, kImagePath)});
  AddEnd(images, {.base = kLowBase});
  EXPECT_TRUE(images.Views().front().nt_path.empty());
  RundownCollector events;
  Feed(events, {{.base = kLowBase}}, {});
  AddEnd(events, {.base = kLowBase});
  for (const std::uint8_t opcode : {file_io::kName, file_io::kFileCreate, file_io::kFileRundown}) {
    const std::vector<std::byte> name = NamePayload(0, kOtherPath);
    events.Add(FileIo(opcode, name));
  }
  EXPECT_TRUE(events.Views().front().nt_path.empty());
  EXPECT_FALSE(events.Views().front().name_event);
  EXPECT_EQ(events.Counts().keys_without_name, 1U);
}

// A FileRundown name whose key no view has yet is counted and not kept; a Name or FileCreate one
// is kept, since it can precede its view.
TEST(RundownCollectorTest, OnlyAFileRundownNameNeedsItsViewFirst) {
  for (const std::uint8_t opcode : {file_io::kName, file_io::kFileCreate, file_io::kFileRundown}) {
    RundownCollector collector;
    const std::vector<std::byte> name = NamePayload(kNamedKey, kOtherPath);
    collector.Add(FileIo(opcode, name));
    Feed(collector, {{.base = kLowBase, .key = kNamedKey}}, {});
    AddEnd(collector, {.base = kLowBase, .key = kNamedKey});
    const bool kept = opcode != file_io::kFileRundown;
    EXPECT_EQ(collector.Views().front().nt_path, kept ? kOtherPath : L"") << int{opcode};
    EXPECT_EQ(collector.Views().front().name_event, kept) << int{opcode};
    EXPECT_EQ(collector.Counts().FileIoEvents(opcode), 1U);
  }
  RundownCollector collector;
  const std::vector<std::byte> cut(sizeof(std::uint64_t));
  collector.Add(FileIo(file_io::kFileRundown, cut));
  EXPECT_EQ(collector.Counts().decode_failures, 1U) << "refused before its key is looked up";
}

// A rename logs the old name's delete, then the new name's create.
TEST(RundownCollectorTest, ADeletedNameNamesNothing) {
  const std::vector<std::byte> old = NamePayload(kNamedKey, kOtherPath);
  const std::vector<std::byte> renamed = NamePayload(kNamedKey, kImagePath);
  const auto name_after = [&](const std::vector<native::EtwEvent>& names) {
    RundownCollector collector;
    for (const native::EtwEvent& event : names) {
      collector.Add(event);
    }
    const std::vector<std::byte> view =
        MapPayload({.base = kLowBase, .key = kNamedKey, .pid = kOtherPid});
    collector.Add(FileIo(file_io::kMapFileRundownStart, view));
    collector.Add(FileIo(file_io::kMapFileRundownEnd, view));
    return collector.Views().front().nt_path;
  };
  const native::EtwEvent created = FileIo(file_io::kFileCreate, old);
  const native::EtwEvent deleted = FileIo(file_io::kFileDelete, old);
  const native::EtwEvent replaced = FileIo(file_io::kFileCreate, renamed);
  EXPECT_EQ(name_after({created, deleted}), L"");
  EXPECT_EQ(name_after({created, deleted, replaced}), kImagePath);
  EXPECT_EQ(name_after({created, replaced, deleted}), kImagePath) << "a later create replaced it";
  RundownCollector collector;
  const std::vector<std::byte> cut(sizeof(std::uint64_t));
  collector.Add(FileIo(file_io::kFileDelete, cut));
  EXPECT_EQ(collector.Counts().decode_failures, 1U);
}

// The name is copied whole: longer than any block searched at a time, and past ASCII.
TEST(RundownCollectorTest, ALongNameIsKeptWhole) {
  constexpr std::size_t kLong = 1000;
  std::wstring path = L"\\Device\\HarddiskVolume9\\\u00E9\u4E2D\\";
  path.append(kLong, L'v');
  RundownCollector collector;
  Feed(collector, {{.base = kLowBase, .key = kNamedKey}}, {}, path.c_str());
  AddEnd(collector, {.base = kLowBase, .key = kNamedKey});
  EXPECT_EQ(collector.Views().front().nt_path, path);
}

TEST(RundownCollectorTest, AnEndEventThatDoesNotDecodeIsCounted) {
  RundownCollector collector;
  const std::vector<std::byte> cut(sizeof(std::uint64_t));
  collector.Add(FileIo(file_io::kMapFileRundownEnd, cut));
  EXPECT_EQ(collector.Counts().decode_failures, 1U);
}

// A name event without text names nothing, so the image event does.
TEST(RundownCollectorTest, AnEmptyNameEventLeavesTheNameToTheImageEvent) {
  RundownCollector collector;
  Feed(collector, {{.base = kLowBase, .key = kNamedKey, .pid = kOtherPid}},
       {ImagePayload({.base = kLowBase, .pid = kOtherPid}, kImagePath)}, L"");
  AddEnd(collector, {.base = kLowBase, .key = kNamedKey, .pid = kOtherPid});
  ASSERT_EQ(collector.Views().size(), 1U);
  EXPECT_EQ(collector.Views().front().nt_path, kImagePath);
  EXPECT_TRUE(collector.Views().front().name_event);
}

// Neither an image at a base no view has, nor one of another process or another size at a view's
// base, names it.
TEST(RundownCollectorTest, AnImageWithoutItsOwnViewNamesNothing) {
  RundownCollector collector;
  Feed(collector, {{.base = kLowBase, .key = kNamedKey}},
       {ImagePayload({.base = kHighBase}, kImagePath),
        ImagePayload({.base = kLowBase, .pid = kOtherPid}, kImagePath)});
  AddEnd(collector, {.base = kLowBase, .key = kNamedKey});
  ASSERT_EQ(collector.Views().size(), 1U);
  EXPECT_TRUE(collector.Views().front().nt_path.empty());
  EXPECT_EQ(collector.Counts().image_starts, 2U);
  EXPECT_EQ(collector.Counts().views_named_by_image, 0U);
  RundownCollector resized;
  Feed(resized, {{.base = kLowBase, .key = kNamedKey}},
       {ImagePayload({.base = kLowBase, .size = kViewSize + 1}, kImagePath)});
  AddEnd(resized, {.base = kLowBase, .key = kNamedKey});
  EXPECT_TRUE(resized.Views().front().nt_path.empty()) << "another image took the base";
  EXPECT_EQ(resized.Counts().keys_without_name, 1U);
}

TEST(RundownCollectorTest, TwoImagesWithDifferentNamesLeaveTheirKeyUnnamed) {
  RundownCollector collector;
  const std::vector<test::View> maps{{.base = kLowBase, .key = kNamedKey, .pid = kOtherPid},
                                     {.base = kHighBase, .key = kNamedKey, .pid = kThirdPid}};
  Feed(collector, maps,
       {ImagePayload({.base = kHighBase, .pid = kThirdPid}, kOtherPath),
        ImagePayload({.base = kLowBase, .pid = kOtherPid}, kImagePath)});
  AddEnds(collector, maps);
  for (const MappedView& view : collector.Views()) {
    EXPECT_TRUE(view.nt_path.empty());
    EXPECT_FALSE(view.image_name);
  }
  EXPECT_EQ(collector.Counts().views_named_by_image, 0U);
  EXPECT_EQ(collector.Counts().keys_with_two_images, 1U);
  EXPECT_EQ(collector.Counts().keys_without_name, 1U);
}

// Only the start rundown's events are read, and one that does not decode is counted.
TEST(RundownCollectorTest, OtherImageEventsAreLeftOutAndACutOneIsADecodeFailure) {
  constexpr std::uint8_t kLoad = 10;
  RundownCollector collector;
  Feed(collector, {{.base = kLowBase, .key = kNamedKey}}, {});
  const std::vector<std::byte> image = ImagePayload({.base = kLowBase}, kImagePath);
  collector.Add(Image(image, kLoad));
  EXPECT_EQ(collector.Counts().image_starts, 0U);
  EXPECT_TRUE(collector.Views().front().nt_path.empty());
  const std::vector<std::byte> cut(sizeof(std::uint64_t));
  collector.Add(Image(cut));
  EXPECT_EQ(collector.Counts().image_starts, 1U);
  EXPECT_EQ(collector.Counts().decode_failures, 1U);
}

TEST(RundownCollectorTest, EachLostEventNoticeIsCounted) {
  constexpr std::uint8_t kLostBuffer = 33;
  RundownCollector collector;
  native::EtwEvent event;
  event.provider = kLostEventClass;
  for (const std::uint8_t opcode : {lost_event::kEvent, kLostBuffer, lost_event::kFile}) {
    event.opcode = opcode;
    collector.Add(event);
  }
  event.opcode = 0;  // Not a loss.
  collector.Add(event);
  EXPECT_EQ(collector.Counts().lost_notices, 3U);
}

}  // namespace
}  // namespace qi::etw
