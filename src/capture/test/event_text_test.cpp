// The operation, result and detail texts of a row.

#include "qi/capture/event_text.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/capture/event.h"
#include "qi/capture/event_store.h"

namespace qi::capture {
namespace {

constexpr std::uint8_t kCutLine = event_flag::kCutDetail;

// "name=value; ..." of the row `fields` makes.
[[nodiscard]] std::wstring Details(const StoredEvent& fields, std::wstring_view detail = {}) {
  EventStore store{StoreLimits{}};
  const ProcessInfo process{.id = 1};
  store.Append({.fields = fields, .process = &process, .detail = detail});
  const StoreView view = store.View();
  const std::optional<EventRow> row = view.At(0);
  std::wstring text;
  if (row) {
    for (const DetailField& field : DetailFields(*row)) {
      text += std::wstring(field.name) + L"=" + field.value + L"; ";
    }
  }
  return text;
}

TEST(EventTextTest, EveryKindButTheMarkerHasItsOwnName) {
  std::set<std::wstring_view> names;
  for (std::size_t kind = 1; kind < kEventKinds; ++kind) {
    const std::wstring_view name = OperationName(static_cast<EventKind>(kind));
    EXPECT_FALSE(name.empty()) << kind;
    EXPECT_TRUE(names.insert(name).second) << kind;
  }
  EXPECT_EQ(OperationName(EventKind::kDropped), L"");
  EXPECT_EQ(OperationName(EventKind::kFileCreate), L"CreateFile");
  EXPECT_EQ(OperationName(EventKind::kFileUnmap), L"UnmapFile");
  EXPECT_EQ(OperationName(EventKind::kInternalDeviceControl), L"InternalDeviceIoControl");
  EXPECT_EQ(OperationName(EventKind::kRegSetSecurity), L"RegSetKeySecurity");
  EXPECT_EQ(OperationName(EventKind::kImageUnload), L"Unload Image");
  EXPECT_EQ(OperationName(EventKind::kUdpReceive), L"UDP Receive");
}

[[nodiscard]] std::wstring PathOf(const StoredEvent& fields, std::wstring_view path) {
  EventStore store{StoreLimits{}};
  const ProcessInfo process{.id = 1};
  store.Append({.fields = fields, .process = &process, .path = path});
  const std::optional<EventRow> row = store.View().At(0);
  return row ? PathText(*row) : std::wstring(L"no row");
}

TEST(EventTextTest, APathWithoutItsBeginningOrMissingSaysSo) {
  EXPECT_EQ(PathOf({.kind = EventKind::kRegOpenKey}, L"\\REGISTRY\\MACHINE"),
            L"\\REGISTRY\\MACHINE");
  EXPECT_EQ(PathOf({.kind = EventKind::kRegQueryValue, .flags = event_flag::kPartialPath},
                   L"ProductName"),
            L"(not captured)\\ProductName");
  EXPECT_EQ(PathOf({.kind = EventKind::kFileRead}, {}), L"(not captured)");
  EXPECT_EQ(PathOf({.kind = EventKind::kRegSetSecurity}, {}), L"(not captured)");
  EXPECT_EQ(PathOf({.kind = EventKind::kThreadCreate}, {}), L"") << "a thread has no path";
  EXPECT_EQ(PathOf({.kind = EventKind::kDropped}, {}), L"") << "a marker has no path";
}

TEST(EventTextTest, AResultIsTheStatusOrWhyThereIsNone) {
  constexpr std::uint32_t kNotFound = 0xC0000034;
  constexpr std::uint32_t kUnnamed = 0xC0ABCDEF;
  StoredEvent event{.kind = EventKind::kFileRead};
  EXPECT_EQ(ResultText(event), L"(not captured)");
  event.flags = event_flag::kUnpaired;
  EXPECT_EQ(ResultText(event), L"(no completion)");
  event.flags = event_flag::kHasStatus;
  EXPECT_EQ(ResultText(event), L"SUCCESS");
  event.status = kNotFound;
  EXPECT_EQ(ResultText(event), L"NAME NOT FOUND");
  event.status = kUnnamed;
  EXPECT_EQ(ResultText(event), L"0xC0ABCDEF");
}

// Values of ntstatus.h.
TEST(EventTextTest, AStatusHasItsOwnName) {
  constexpr std::array<std::pair<std::uint32_t, const wchar_t*>, 13> kNames{
      {{0x00000105, L"MORE ENTRIES"},
       {0x00000216, L"OPLOCK HANDLE CLOSED"},
       {0x00000368, L"REPARSE GLOBAL"},
       {0xC0000024, L"OBJECT TYPE MISMATCH"},
       {0xC000003B, L"PATH SYNTAX BAD"},
       {0xC0000052, L"NO EAS ON FILE"},
       {0xC0000061, L"PRIVILEGE NOT HELD"},
       {0xC000009A, L"INSUFFICIENT RESOURCES"},
       {0xC00000E2, L"OPLOCK NOT GRANTED"},
       {0xC0000128, L"FILE CLOSED"},
       {0xC000014B, L"PIPE BROKEN"},
       {0xC0000275, L"NOT REPARSE POINT"},
       {0xC00002F0, L"OBJECTID NOT FOUND"}}};
  for (const auto& [status, name] : kNames) {
    EXPECT_EQ(
        ResultText(
            {.status = status, .kind = EventKind::kRegOpenKey, .flags = event_flag::kHasStatus}),
        name);
  }
}

TEST(EventTextTest, AFieldNoSourceReportsSaysSo) {
  EXPECT_EQ(Details({.value = 2,
                     .value2 = 3,
                     .info = 0x02000040,
                     .info2 = 0x80,
                     .kind = EventKind::kFileCreate,
                     .flags = event_flag::kHasStatus}),
            L"Access=(not captured); Disposition=Create; Options=0x40; Attributes=0x80; "
            L"Share=Read, Write; Open result=Created; ");
  EXPECT_EQ(Details({.size = 4, .info = 4, .kind = EventKind::kRegSetValue}),
            L"Type=REG_DWORD; Length=4; Data=(not captured); ");
  EXPECT_EQ(Details({.info = 2, .kind = EventKind::kRegQueryValue}),
            L"Class=2; Query result=(not captured); ");
  EXPECT_EQ(Details({.info2 = 1, .kind = EventKind::kProcessExit}),
            L"Exit status=0x1; Counters=(not captured); ");
  EXPECT_EQ(Details({.kind = EventKind::kVolumeQuery}),
            L"Class=(not captured); Query result=(not captured); ");
  EXPECT_EQ(Details({.info2 = 9, .kind = EventKind::kProcessStart}, L"mock.exe -x"),
            L"Parent PID=9; Command line=mock.exe -x; ");
}

TEST(EventTextTest, ACutCommandLineSaysSo) {
  EXPECT_EQ(Details({.info2 = 9, .kind = EventKind::kProcessStart, .flags = kCutLine}, L"mock -x"),
            L"Parent PID=9; Command line=mock -x (cut short); ");
  EXPECT_EQ(Details({.value = 7, .kind = EventKind::kProcessCreate, .flags = kCutLine}, L"mock -x"),
            L"PID=7; Command line=mock -x (cut short); ");
  EXPECT_EQ(Details({.info2 = 9, .kind = EventKind::kProcessStart, .flags = kCutLine}),
            L"Parent PID=9; Command line=(not captured); ");
  EXPECT_EQ(
      Details({.value = 7, .kind = EventKind::kProcessCreate, .flags = event_flag::kCutCommandLine},
              L"mock -x"),
      L"PID=7; Command line=mock -x; ")
      << "the parent's is cut, not the new process's";
}

TEST(EventTextTest, AProcessesCommandLineIsWholeCutOrMissing) {
  const auto text = [](const wchar_t* command_line, std::uint8_t flags) {
    EventStore store{StoreLimits{}};
    const ProcessInfo process{.id = 1, .command_line = command_line};
    store.Append(
        {.fields = {.kind = EventKind::kThreadCreate, .flags = flags}, .process = &process});
    const std::optional<EventRow> row = store.View().At(0);
    return row ? ProcessCommandLine(*row) : std::wstring(L"no row");
  };
  EXPECT_EQ(text(L"mock -x", 0), L"mock -x");
  EXPECT_EQ(text(L"mock -x", event_flag::kCutCommandLine), L"mock -x (cut short)");
  EXPECT_EQ(text(L"mock -x", event_flag::kCutDetail), L"mock -x");
  EXPECT_EQ(text(L"", 0), L"(not captured)");
}

TEST(EventTextTest, AHexadecimalNumberHasEveryDigitAndNoZeroBeforeIt) {
  constexpr std::uint64_t kAll = 0xFEDC'BA98'7654'3210;
  const auto text = [](std::uint64_t base, std::uint64_t size) {
    return Details({.value = size, .value2 = base, .kind = EventKind::kImageLoad});
  };
  EXPECT_EQ(text(0, 0xF), L"Image base=0x0; Image size=0xF; ");
  EXPECT_EQ(text(0x10, kAll), L"Image base=0x10; Image size=0xFEDCBA9876543210; ");
}

TEST(EventTextTest, AMarkerSaysHowManyEventsWereDropped) {
  EXPECT_EQ(MarkerText({.value = 1204}), L"1204 events dropped (buffer full)");
  EXPECT_EQ(MarkerText({.value = 1}), L"1 event dropped (buffer full)");
  EXPECT_EQ(Details({.value = 3, .kind = EventKind::kDropped}), L"");
}

}  // namespace
}  // namespace qi::capture
