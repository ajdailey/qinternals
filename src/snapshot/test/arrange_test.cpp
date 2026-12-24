// Arrange over mock snapshots: the tree, every column's flat sort, the filter's fields and its
// ancestors, the pseudo rows, a deep chain and a parent cycle.

#include "qi/snapshot/arrange.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/process_key.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/process_activity.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {
namespace {

constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint64_t kBoot = 100;

[[nodiscard]] ProcessRow Row(const ProcessKey& key, std::wstring name,
                             std::optional<ProcessKey> parent = {}) {
  ProcessRow row;
  row.key = key;
  row.kind = key.pid == kIdlePid         ? RowKind::kIdle
             : key.pid == kSystemPid     ? RowKind::kSystem
             : key.pid == kInterruptsPid ? RowKind::kInterrupts
                                         : RowKind::kProcess;
  row.name = std::move(name);
  row.parent = parent;
  return row;
}

[[nodiscard]] Result<UserAccount> Account(std::wstring name) {
  return UserAccount{.sid = L"S-1-5-21-0-0-0-1", .name = Result<std::wstring>(std::move(name))};
}

constexpr ProcessKey kIdle{.pid = kIdlePid, .create_time = 0};
constexpr ProcessKey kSystem{.pid = kSystemPid, .create_time = kBoot};
constexpr ProcessKey kInterrupts{.pid = kInterruptsPid, .create_time = 0};
constexpr ProcessKey kRegistry{.pid = 92, .create_time = 90};
constexpr ProcessKey kServices{.pid = 800, .create_time = 200};
constexpr ProcessKey kLate{.pid = 100, .create_time = 400};   // A lower PID, created later.
constexpr ProcessKey kEarly{.pid = 900, .create_time = 300};  // A child of kServices.
constexpr ProcessKey kGrandchild{.pid = 1000, .create_time = 500};
constexpr ProcessKey kOrphan{.pid = 700, .create_time = 150};
constexpr ProcessKey kUnopened{.pid = 50, .create_time = 0};
constexpr ProcessKey kSecureSystem{.pid = 96, .create_time = 80};
constexpr ProcessKey kCompression{.pid = 2000, .create_time = 600};
constexpr ProcessKey kUnderInterrupts{.pid = 3000, .create_time = 700};
constexpr ProcessKey kUnderIdle{.pid = 4000, .create_time = 800};

// Idle; System with Interrupts and Registry; services.exe with two children, one with its own;
// an orphan whose creator is gone.
[[nodiscard]] std::vector<ProcessRow> MockRows() {
  return {Row(kIdle, L""),
          Row(kSystem, L"System"),
          Row(kInterrupts, L"", kSystem),
          Row(kRegistry, L"Registry", kSystem),
          Row(kServices, L"mockservices.exe"),
          Row(kLate, L"mocklate.exe", kServices),
          Row(kEarly, L"mockearly.exe", kServices),
          Row(kGrandchild, L"MockDeep.exe", kLate),
          Row(kOrphan, L"mockorphan.exe", ProcessKey{.pid = 1, .create_time = 1})};
}

[[nodiscard]] ArrangeRequest Request(std::vector<ProcessRow> rows, std::wstring filter = L"",
                                     ProcessOrder order = {}) {
  std::ranges::sort(rows, {}, &ProcessRow::key);
  auto snapshot = std::make_shared<ProcessSnapshot>();
  snapshot->rows = std::move(rows);
  ArrangeRequest request;
  request.processes = std::move(snapshot);
  request.order = order;
  request.filter = std::move(filter);
  request.names = {.idle = L"System Idle Process", .interrupts = L"Interrupts"};
  return request;
}

[[nodiscard]] ProcessOrder FlatBy(ProcessColumn column,
                                  SortDirection direction = SortDirection::kAscending) {
  return {.layout = ProcessLayout::kFlat, .column = column, .direction = direction};
}

// One row as a test reads it.
struct Shown {
  std::uint32_t pid = 0;
  std::uint32_t depth = 0;
  bool dimmed = false;

  friend bool operator==(const Shown&, const Shown&) = default;
  friend void PrintTo(const Shown& row, std::ostream* out) {
    *out << row.pid << " at " << row.depth << (row.dimmed ? " dimmed" : "");
  }
};

[[nodiscard]] std::vector<Shown> ShownRows(const ArrangedRows& arranged) {
  std::vector<Shown> shown;
  shown.reserve(arranged.rows.size());
  for (const ArrangedRow& row : arranged.rows) {
    shown.push_back(
        {.pid = arranged.Process(row).key.pid, .depth = row.depth, .dimmed = row.dimmed});
  }
  return shown;
}

[[nodiscard]] std::vector<std::uint32_t> Pids(const ArrangedRows& arranged) {
  const std::vector<Shown> shown = ShownRows(arranged);
  std::vector<std::uint32_t> pids(shown.size());
  std::ranges::transform(shown, pids.begin(), &Shown::pid);
  return pids;
}

TEST(ProcessArrangementTest, TheTreeNestsChildrenUnderTheirParents) {
  const ArrangedRows arranged = Arrange(Request(MockRows()));
  // Roots and siblings by create time, System's Interrupts row first.
  EXPECT_EQ(ShownRows(arranged), (std::vector<Shown>{{.pid = kIdle.pid, .depth = 0},
                                                     {.pid = kSystem.pid, .depth = 0},
                                                     {.pid = kInterrupts.pid, .depth = 1},
                                                     {.pid = kRegistry.pid, .depth = 1},
                                                     {.pid = kOrphan.pid, .depth = 0},
                                                     {.pid = kServices.pid, .depth = 0},
                                                     {.pid = kEarly.pid, .depth = 1},
                                                     {.pid = kLate.pid, .depth = 1},
                                                     {.pid = kGrandchild.pid, .depth = 2}}));
  EXPECT_EQ(arranged.matches, arranged.rows.size());

  // A process whose create time is unknown follows its siblings.
  std::vector<ProcessRow> rows = MockRows();
  rows.push_back(Row(kUnopened, L"mockunopened.exe"));
  EXPECT_EQ(Pids(Arrange(Request(std::move(rows)))).back(), kUnopened.pid);
}

TEST(ProcessArrangementTest, WithoutASnapshotThereAreNoRows) {
  EXPECT_TRUE(Arrange(ArrangeRequest{}).rows.empty());
}

// Four processes: two with one value, one with a lower one, one without any.
TEST(ProcessArrangementTest, AFlatSortOrdersByColumnAndDirection) {
  constexpr std::uint32_t kLow = 30;
  constexpr std::uint32_t kFirstHigh = 10;
  constexpr std::uint32_t kSecondHigh = 20;
  constexpr std::uint32_t kUnknown = 5;
  const auto values = [](std::uint32_t pid, std::uint32_t value) {
    ProcessRow row = Row({.pid = pid, .create_time = kBoot}, L"mock" + std::to_wstring(value));
    row.cpu_percent = value;
    row.private_bytes = value;
    row.working_set = value;
    row.io_bytes_per_second = value;
    row.user = Account(L"MOCK\\user" + std::to_wstring(value));
    row.gui_objects = GuiObjectCounts{.gdi = value, .user = value};
    return row;
  };
  ProcessRow unknown = Row({.pid = kUnknown, .create_time = kBoot}, L"mock3");
  unknown.user = std::unexpected(Error::Win32(kErrorAccessDenied, L"OpenProcess"));
  unknown.gui_objects = std::unexpected(Error::Win32(kErrorAccessDenied, L"OpenProcess"));
  const std::vector<ProcessRow> rows{unknown, values(kFirstHigh, 2), values(kSecondHigh, 2),
                                     values(kLow, 1)};
  for (const ProcessColumn column :
       {ProcessColumn::kCpu, ProcessColumn::kPrivateBytes, ProcessColumn::kWorkingSet,
        ProcessColumn::kIo, ProcessColumn::kUser, ProcessColumn::kGdiObjects,
        ProcessColumn::kUserObjects}) {
    EXPECT_EQ(Pids(Arrange(Request(rows, L"", FlatBy(column)))),
              (std::vector<std::uint32_t>{kLow, kFirstHigh, kSecondHigh, kUnknown}))
        << "column " << static_cast<int>(column);
    EXPECT_EQ(Pids(Arrange(Request(rows, L"", FlatBy(column, SortDirection::kDescending)))),
              (std::vector<std::uint32_t>{kFirstHigh, kSecondHigh, kLow, kUnknown}))
        << "column " << static_cast<int>(column) << " descending";
  }
  EXPECT_EQ(Pids(Arrange(Request(rows, L"", FlatBy(ProcessColumn::kName)))),
            (std::vector<std::uint32_t>{kLow, kFirstHigh, kSecondHigh, kUnknown}));
  EXPECT_EQ(
      Pids(Arrange(Request(rows, L"", FlatBy(ProcessColumn::kPid, SortDirection::kDescending)))),
      (std::vector<std::uint32_t>{kLow, kSecondHigh, kFirstHigh, kUnknown}));
}

// Names sort without case and the pseudo rows by their shown names; Interrupts has no PID.
TEST(ProcessArrangementTest, AFlatSortReadsTheShownValues) {
  EXPECT_EQ(Pids(Arrange(Request(MockRows(), L"", FlatBy(ProcessColumn::kName)))),
            (std::vector<std::uint32_t>{kInterrupts.pid, kGrandchild.pid, kEarly.pid, kLate.pid,
                                        kOrphan.pid, kServices.pid, kRegistry.pid, kSystem.pid,
                                        kIdle.pid}));
  const std::vector<std::uint32_t> by_pid = Pids(
      Arrange(Request(MockRows(), L"", FlatBy(ProcessColumn::kPid, SortDirection::kDescending))));
  EXPECT_EQ(by_pid.front(), kGrandchild.pid);
  EXPECT_EQ(by_pid.back(), kInterrupts.pid);
}

TEST(ProcessArrangementTest, ATreeFilterKeepsDimmedAncestors) {
  const ArrangedRows arranged = Arrange(Request(MockRows(), L"deep"));
  EXPECT_EQ(ShownRows(arranged),
            (std::vector<Shown>{{.pid = kServices.pid, .depth = 0, .dimmed = true},
                                {.pid = kLate.pid, .depth = 1, .dimmed = true},
                                {.pid = kGrandchild.pid, .depth = 2, .dimmed = false}}));
  EXPECT_EQ(arranged.matches, 1U) << "ancestors are not counted";
  // An ancestor that matches is not dimmed.
  const ArrangedRows both = Arrange(Request(MockRows(), L"mock"));
  EXPECT_TRUE(std::ranges::none_of(both.rows, &ArrangedRow::dimmed));
  EXPECT_EQ(both.matches, 5U);
}

TEST(ProcessArrangementTest, AFlatFilterShowsMatchesOnly) {
  const ArrangedRows arranged = Arrange(Request(MockRows(), L"deep", FlatBy(ProcessColumn::kName)));
  EXPECT_EQ(ShownRows(arranged), (std::vector<Shown>{{.pid = kGrandchild.pid}}));
  EXPECT_EQ(arranged.matches, 1U);
}

TEST(ProcessArrangementTest, TheFilterMatchesItsFields) {
  std::vector<ProcessRow> rows = MockRows();
  for (ProcessRow& row : rows) {
    if (row.key == kEarly) {
      row.user = Account(L"MOCK\\operator");
      row.image_path = Result<std::wstring>(L"C:\\MockFolder\\other.exe");
    } else if (row.key == kLate) {
      row.user = UserAccount{.sid = L"S-1-5-21-7-7-7-7", .name = std::nullopt};
      row.image_path = std::unexpected(Error::Win32(kErrorAccessDenied, L"mock"));
    }
  }
  const auto matches = [&rows](std::wstring filter) {
    return Pids(Arrange(Request(rows, std::move(filter), FlatBy(ProcessColumn::kPid))));
  };
  using Found = std::vector<std::uint32_t>;
  EXPECT_EQ(matches(L"MOCKEARLY"), Found{kEarly.pid}) << "the name, without case";
  EXPECT_EQ(matches(L"100"), (Found{kLate.pid, kGrandchild.pid})) << "the decimal PID";
  EXPECT_EQ(matches(L"OPERATOR"), Found{kEarly.pid}) << "the user";
  EXPECT_EQ(matches(L"7-7-7-7"), Found{kLate.pid}) << "the SID shown while its name is pending";
  EXPECT_EQ(matches(L"mockfolder\\"), Found{kEarly.pid}) << "the image path";
  EXPECT_EQ(matches(L"idle process"), Found{kIdle.pid}) << "a pseudo row's shown name";
  EXPECT_EQ(matches(L"interrupts"), Found{kInterrupts.pid});
  EXPECT_EQ(matches(std::to_wstring(kInterruptsPid)), Found{}) << "a PID it does not show";
  EXPECT_EQ(matches(L"no such row"), Found{});
}

TEST(ProcessArrangementTest, HidingPseudoRowsRemovesIdleAndInterruptsOnly) {
  std::vector<ProcessRow> rows = MockRows();
  rows.push_back(Row(kSecureSystem, L"Secure System", kSystem));
  rows.push_back(Row(kCompression, L"Memory Compression", kSystem));
  // Children of the rows left out: to the nearest shown ancestor, or a root.
  rows.push_back(Row(kUnderInterrupts, L"mockunderinterrupts.exe", kInterrupts));
  rows.push_back(Row(kUnderIdle, L"mockunderidle.exe", kIdle));
  ArrangeRequest request = Request(std::move(rows));
  request.show_pseudo_rows = false;
  const ArrangedRows arranged = Arrange(request);
  EXPECT_EQ(ShownRows(arranged), (std::vector<Shown>{{.pid = kSystem.pid, .depth = 0},
                                                     {.pid = kSecureSystem.pid, .depth = 1},
                                                     {.pid = kRegistry.pid, .depth = 1},
                                                     {.pid = kCompression.pid, .depth = 1},
                                                     {.pid = kUnderInterrupts.pid, .depth = 1},
                                                     {.pid = kOrphan.pid, .depth = 0},
                                                     {.pid = kServices.pid, .depth = 0},
                                                     {.pid = kEarly.pid, .depth = 1},
                                                     {.pid = kLate.pid, .depth = 1},
                                                     {.pid = kGrandchild.pid, .depth = 2},
                                                     {.pid = kUnderIdle.pid, .depth = 0}}));
  EXPECT_EQ(arranged.matches, arranged.rows.size());
  request.filter = L"idle";
  EXPECT_EQ(Pids(Arrange(request)), std::vector<std::uint32_t>{kUnderIdle.pid})
      << "a row left out matches nothing";
}

// A chain of 10,000 parents, then three processes whose parent links form a cycle, with a child
// on one of them.
TEST(ProcessArrangementTest, ADeepChainAndACycleArrange) {
  constexpr std::uint32_t kChain = 10'000;
  constexpr std::uint32_t kStep = 4;
  std::vector<ProcessRow> rows;
  std::optional<ProcessKey> parent;
  for (std::uint32_t i = 1; i <= kChain; ++i) {
    const ProcessKey key{.pid = i * kStep, .create_time = i};
    rows.push_back(Row(key, L"mockchain.exe", parent));
    rows.back().kind = RowKind::kProcess;
    parent = key;
  }
  const ArrangedRows chain = Arrange(Request(rows));
  ASSERT_EQ(chain.rows.size(), kChain);
  EXPECT_EQ(chain.rows.back().depth, kChain - 1);
  // The last link's match keeps every ancestor.
  rows.back().name = L"mocklast.exe";
  const ArrangedRows filtered = Arrange(Request(rows, L"mocklast"));
  EXPECT_EQ(filtered.rows.size(), kChain);
  EXPECT_EQ(filtered.matches, 1U);

  const ProcessKey a{.pid = 10, .create_time = kBoot};
  const ProcessKey b{.pid = 20, .create_time = kBoot};
  const ProcessKey c{.pid = 30, .create_time = kBoot};
  const ProcessKey child{.pid = 40, .create_time = kBoot + 1};
  const ArrangedRows cycle = Arrange(
      Request({Row(a, L"a", c), Row(b, L"b", a), Row(c, L"c", b), Row(child, L"child", b)}));
  EXPECT_EQ(ShownRows(cycle), (std::vector<Shown>{{.pid = a.pid, .depth = 0},
                                                  {.pid = b.pid, .depth = 0},
                                                  {.pid = child.pid, .depth = 1},
                                                  {.pid = c.pid, .depth = 0}}));
}

// A process that left keeps its row for one arrangement, exiting and in place, with the child it
// left behind still under it; then it is gone. One that joined is new for as long.
TEST(ProcessArrangementTest, AnExitedRowStaysMarkedForItsDuration) {
  const auto first = Request(MockRows()).processes;
  std::vector<ProcessRow> after = MockRows();
  std::erase_if(after, [](const ProcessRow& row) {
    return row.key == kLate || row.kind == RowKind::kInterrupts;
  });
  std::ranges::find(after, kGrandchild, &ProcessRow::key)->parent.reset();
  after.push_back(Row(kCompression, L"mocknew.exe", kServices));
  ArrangeRequest request = Request(after);
  request.previous = first;
  const ArrangedRows arranged = Arrange(request);
  const auto row_of = [&arranged](const ProcessKey& key) -> ArrangedRow {
    const auto found = std::ranges::find_if(
        arranged.rows, [&](const ArrangedRow& row) { return arranged.Process(row).key == key; });
    if (found == arranged.rows.end()) {
      ADD_FAILURE() << "no row " << key.pid;
      return {};
    }
    return *found;
  };
  EXPECT_EQ(ShownRows(arranged), (std::vector<Shown>{{.pid = 0},
                                                     {.pid = 4},
                                                     {.pid = 92, .depth = 1},
                                                     {.pid = 700},
                                                     {.pid = 800},
                                                     {.pid = 900, .depth = 1},
                                                     {.pid = 100, .depth = 1},
                                                     {.pid = 1000, .depth = 2},
                                                     {.pid = 2000, .depth = 1}}))
      << "the Interrupts row, synthetic, does not exit";
  EXPECT_TRUE(row_of(kLate).exiting);
  EXPECT_EQ(row_of(kLate).highlight, HighlightCategory::kExiting);
  EXPECT_EQ(row_of(kCompression).highlight, HighlightCategory::kNew);
  EXPECT_EQ(row_of(kServices).highlight, HighlightCategory::kNone);
  EXPECT_EQ(arranged.matches, 8U) << "an exiting row is not counted";

  // In a flat list it keeps its place among the values.
  request.order = FlatBy(ProcessColumn::kPid);
  const ArrangedRows flat = Arrange(request);
  ASSERT_EQ(flat.rows.size(), 9U);
  EXPECT_EQ(flat.Process(flat.rows.at(3)).key, kLate);

  request.highlights.Switch(HighlightCategory::kExiting, false);
  EXPECT_EQ(Arrange(request).rows.size(), 8U) << "not kept with its category off";

  ArrangeRequest next = Request(after);
  next.previous = next.processes;
  const ArrangedRows settled = Arrange(next);
  EXPECT_EQ(settled.rows.size(), 8U);
  EXPECT_TRUE(std::ranges::all_of(settled.rows, [](const ArrangedRow& row) {
    return !row.exiting && row.highlight == HighlightCategory::kNone;
  }));
  EXPECT_TRUE(std::ranges::all_of(Arrange(Request(after)).rows, [](const ArrangedRow& row) {
    return row.highlight == HighlightCategory::kNone;
  })) << "nothing is new in the first snapshot";
}

// The request's .NET results mark their rows and go with the arranged rows; a process without one
// has none.
TEST(ProcessArrangementTest, DotNetResultsMarkTheirRows) {
  ArrangeRequest request = Request(MockRows());
  auto results = std::make_shared<DotNetResults>();
  results->emplace(kServices, true);
  results->emplace(kLate, false);
  request.dot_net = results;
  const ArrangedRows arranged = Arrange(request);
  for (const ArrangedRow& row : arranged.rows) {
    const ProcessKey& key = arranged.Process(row).key;
    EXPECT_EQ(row.highlight == HighlightCategory::kDotNet, key == kServices) << key.pid;
  }
  const Result<bool>* late = arranged.DotNetOf(kLate);
  ASSERT_NE(late, nullptr);
  EXPECT_EQ(*late, Result<bool>(false));
  EXPECT_EQ(arranged.DotNetOf(kCompression), nullptr);
}

// A row whose every column has a value: `value` itself where the column is a number.
[[nodiscard]] ProcessRow FullRow(const ProcessKey& key, std::uint32_t value) {
  const std::wstring text = L"mock" + std::to_wstring(value);
  ProcessRow row = Row(key, text);
  row.parent_pid = value;
  row.thread_count = value;
  row.session_id = value;
  row.handle_count = value;
  row.base_priority = static_cast<std::int32_t>(value);
  row.kernel_time = value;
  row.user_time = value;
  row.page_faults = value;
  row.working_set = value;
  row.peak_working_set = value;
  row.private_working_set = value;
  row.private_bytes = value;
  row.virtual_size = value;
  row.io = native::IoCounters{.read_operations = value,
                              .write_operations = value,
                              .other_operations = value,
                              .read_bytes = value,
                              .write_bytes = value,
                              .other_bytes = value};
  row.cpu_percent = value;
  row.io_bytes_per_second = value;
  row.user = Account(text);
  row.image_path = text;
  row.gui_objects = GuiObjectCounts{.gdi = value, .user = value};
  row.in_job = value > 1;
  row.package = text;
  row.protection = static_cast<native::ProtectionLevel>(value);
  row.services = std::vector<std::wstring>{text};
  row.suspended = value > 1;
  return row;
}

// The facts of a file whose every text is `text`.
[[nodiscard]] std::shared_ptr<const enrich::FileFacts> FactsOf(const std::wstring& text) {
  return std::make_shared<const enrich::FileFacts>(enrich::FileFacts{
      .signature = enrich::Signature{.verdict = enrich::Verdict::kVerified, .signer = text},
      .version = enrich::VersionFacts{
          .company = text, .description = text, .product = text, .file_version = text}});
}

// The traffic of `rates`, PID and send plus receive rate, half each way.
[[nodiscard]] std::shared_ptr<const ProcessTraffic> TrafficOf(
    const std::vector<std::pair<std::uint32_t, std::uint64_t>>& rates) {
  auto traffic = std::make_shared<ProcessTraffic>();
  for (const auto& [pid, rate] : rates) {
    traffic->by_pid[pid] = {.send_rate = rate / 2, .receive_rate = rate - (rate / 2)};
  }
  return traffic;
}

// Every column a user can show: the smaller value first, then last. The Interrupts row, its name
// aside, has none and is last both times; by Network and Disk it sorts as a rate of 0, before the
// counted rows ascending and last descending.
TEST(ProcessArrangementTest, EveryColumnSortsByItsValue) {
  const std::vector<ProcessRow> rows{FullRow(kServices, 2), FullRow(kOrphan, 1),
                                     Row(kInterrupts, L"")};
  const auto files = std::make_shared<const FileFactsMap>(FileFactsMap{
      {{.process = kServices}, FactsOf(L"mock b")}, {{.process = kOrphan}, FactsOf(L"mock a")}});
  const auto traffic = TrafficOf({{kServices.pid, 2}, {kOrphan.pid, 1}});
  auto disk = std::make_shared<ProcessDisk>();
  disk->by_pid = {{kServices.pid, {.read_rate = 2}}, {kOrphan.pid, {.write_rate = 1}}};
  for (std::size_t i = 0; i < kProcessColumnCount; ++i) {
    const auto column = static_cast<ProcessColumn>(i);
    const auto first = [&rows, &files, &traffic, &disk, column](SortDirection direction) {
      ArrangeRequest request = Request(rows, L"", FlatBy(column, direction));
      request.sort_files = files;
      request.traffic = traffic;
      request.disk = disk;
      const ArrangedRows arranged = Arrange(request);
      std::vector<std::uint32_t> pids;
      pids.reserve(arranged.rows.size());
      for (const ArrangedRow& row : arranged.rows) {
        pids.push_back(arranged.Process(row).key.pid);
      }
      std::erase(pids, kInterruptsPid);
      return std::pair(pids.front(), arranged.Process(arranged.rows.back()).key.pid);
    };
    EXPECT_EQ(first(SortDirection::kAscending).first, kOrphan.pid) << "column " << i;
    EXPECT_EQ(first(SortDirection::kDescending).first, kServices.pid) << "column " << i;
    if (column != ProcessColumn::kName) {
      const bool rate = column == ProcessColumn::kNetwork || column == ProcessColumn::kDisk;
      EXPECT_EQ(first(SortDirection::kAscending).second, rate ? kServices.pid : kInterruptsPid)
          << "column " << i;
      EXPECT_EQ(first(SortDirection::kDescending).second, kInterruptsPid) << "column " << i;
    }
  }
}

TEST(HeatmapTest, FractionsFollowTheScale) {
  constexpr double kHalf = 50;
  constexpr std::uint64_t kMemory = 1000;
  constexpr std::uint64_t kMost = 40;
  ProcessRow busy = Row(kServices, L"mockbusy.exe");
  busy.cpu_percent = kHalf;
  busy.private_bytes = kMemory / 4;
  busy.working_set = 2 * kMemory;
  busy.io_bytes_per_second = kMost / 4;
  ProcessRow most = Row(kLate, L"mockmost.exe");
  most.io_bytes_per_second = kMost;
  ProcessRow idle = Row(kIdle, L"");
  idle.cpu_percent = kHalf;
  ArrangeRequest request = Request({busy, most, idle, Row(kOrphan, L"mockunknown.exe")}, L"",
                                   FlatBy(ProcessColumn::kPid));
  const auto heat = [&request](std::size_t row) { return Arrange(request).rows.at(row).heat; };
  EXPECT_EQ(heat(3), HeatFractions{}) << "off";
  request.heatmap = true;
  request.physical_bytes = kMemory;
  EXPECT_EQ(heat(3),
            (HeatFractions{.cpu = 0.5F, .private_bytes = 0.25F, .working_set = 1, .io = 0.25F}))
      << "past the top reads as the top";
  EXPECT_EQ(heat(1).io, 1.0F) << "the largest shown";
  EXPECT_EQ(heat(0), HeatFractions{}) << "idle time is not load";
  EXPECT_EQ(heat(2), HeatFractions{}) << "unknown values";
  request.filter = L"mockbusy";
  EXPECT_EQ(heat(0).io, 1.0F) << "the largest of the rows shown";
  request.physical_bytes = 0;
  EXPECT_EQ(heat(0).private_bytes, 0.0F) << "no physical size";
}

}  // namespace
}  // namespace qi::snapshot
