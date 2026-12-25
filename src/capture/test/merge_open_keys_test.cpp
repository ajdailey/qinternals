// The names read from the open keys once the providers run: which rows take them, and which records
// win over them.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "merge_rig.h"
#include "qi/capture/event.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/raw_record.h"

namespace qi::capture {
namespace {

using test::kStep;
using test::kT;
using test::kWindow;
using test::Make;
using test::MergeRig;
using test::Rec;
using test::RegistryOp;
using test::Row;

constexpr std::uint64_t kKeyObject = 0xFFFF'B000'0000'1000;
constexpr std::uint64_t kOther = 0xFFFF'B000'0000'2000;
constexpr const wchar_t* kMachine = L"\\REGISTRY\\MACHINE\\MOCK";
constexpr const wchar_t* kUser = L"\\REGISTRY\\USER\\MOCK";
constexpr std::int64_t kRead = 1500;     // When the keys had their names,
constexpr std::int64_t kReadEnd = 1600;  // and when the read ended.
constexpr CaptureThread kReader{.pid = 77, .tid = 78};

[[nodiscard]] Rec Query(std::int64_t time, std::uint64_t object = kKeyObject) {
  return RegistryOp(Operation::kRegQueryKey, time, {.object = object});
}
[[nodiscard]] Rec Close(std::int64_t time, std::uint64_t object = kKeyObject) {
  return RegistryOp(Operation::kRegCloseKey, time, {.object = object});
}
[[nodiscard]] Rec Open(std::int64_t time, std::wstring name) {
  Rec made = RegistryOp(Operation::kRegOpenKey, time, {.object = kKeyObject});
  made.name = std::move(name);
  return made;
}
[[nodiscard]] Rec ByReader(Rec made) {
  made.record.pid = kReader.pid;
  made.record.tid = kReader.tid;
  return made;
}

[[nodiscard]] OpenKeys Keys() {
  return {.time = kRead, .end = kReadEnd, .keys = {{.object = kKeyObject, .name = kMachine}}};
}

// A rig whose rows wait for the open keys.
class OpenKeysRig : public MergeRig {
 public:
  OpenKeysRig() : MergeRig(Options()) {}

  // The rows once `keys` came and every record from before their read can have.
  [[nodiscard]] std::vector<Row> FinishWith(OpenKeys keys = Keys(), bool complete = true) {
    merger().SetOpenKeys(std::move(keys));
    merger().SettleOpenKeys(complete ? L"" : L"mock loss");
    settled_ = merger().TakeSettledKeys().value_or(detail::SettledKeys{});
    EXPECT_FALSE(merger().TakeSettledKeys().has_value());
    return Finish();
  }
  // What FinishWith's settling gave.
  [[nodiscard]] const detail::SettledKeys& settled() const { return settled_; }

 private:
  [[nodiscard]] static detail::MergeOptions Options() {
    detail::MergeOptions options = test::MillisecondOptions();
    options.await_open_keys = true;
    options.capture_thread = kReader;
    return options;
  }

  detail::SettledKeys settled_;
};

[[nodiscard]] bool Partial(const Row& row) { return row.Has(event_flag::kPartialPath); }

// A row that shows no name but its own end, marked where it has one.
void ExpectNoKeyName(const Row& row) {
  EXPECT_FALSE(row.path.starts_with(L"\\REGISTRY")) << row.path;
}

TEST(MergeOpenKeysTest, AKeyOpenBeforeTheStartIsNamedInEveryRow) {
  OpenKeysRig rig;
  Rec value = RegistryOp(Operation::kRegSetValue, kT, {.object = kKeyObject});
  value.detail = L"V";
  rig.AddAll({value, Query(kRead + kStep)});
  const std::vector<Row> rows = rig.FinishWith();
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(0).path, std::wstring(kMachine) + L"\\V") << "a row from before the read";
  EXPECT_EQ(rows.at(1).path, kMachine);
  EXPECT_FALSE(Partial(rows.at(0)) || Partial(rows.at(1)));
  EXPECT_EQ(rig.settled().named, 1U);
  EXPECT_EQ(rig.settled().none_for, L"");
}

TEST(MergeOpenKeysTest, NothingIsStoredUntilTheNamesAreSettled) {
  OpenKeysRig rig;
  rig.Add(Query(kT));
  rig.merger().Advance(kRead + (2 * kWindow));
  EXPECT_TRUE(rig.Rows().empty());
  EXPECT_FALSE(rig.merger().OpenKeysDue(kRead + kWindow)) << "none read yet";
  rig.merger().SetOpenKeys(Keys());
  EXPECT_FALSE(rig.merger().OpenKeysDue(kRead + kWindow)) << "nothing as new came";
  rig.Add(Query(kRead + kWindow, kOther));
  EXPECT_FALSE(rig.merger().OpenKeysDue(kRead + kWindow - 1));
  EXPECT_TRUE(rig.merger().OpenKeysDue(kRead + kWindow));
  rig.merger().SettleOpenKeys({});
  rig.merger().Advance(kRead + kWindow);
  ASSERT_EQ(rig.Rows().size(), 1U);
  EXPECT_EQ(rig.Rows().at(0).path, kMachine);
}

// The kernel session has no opens and closes, and another processor's buffer can come after a
// record that is only a little newer.
TEST(MergeOpenKeysTest, OnlyAManifestRecordAWindowNewerThanTheReadMakesTheNamesDue) {
  constexpr std::int64_t kLater = kRead + (2 * kWindow);
  OpenKeysRig rig;
  rig.merger().SetOpenKeys(Keys());
  rig.Add(Make(Operation::kThreadStart, Source::kKernelFile, kLater));
  EXPECT_FALSE(rig.merger().OpenKeysDue(kLater));
  rig.Add(Query(kRead + kWindow - 1));
  EXPECT_FALSE(rig.merger().OpenKeysDue(kLater));
  EXPECT_FALSE(rig.merger().OpenKeysOverdue(kLater, std::nullopt));
  EXPECT_TRUE(rig.merger().OpenKeysOverdue(kLater, kRead + kWindow)) << "a stop drains";
  EXPECT_FALSE(rig.merger().OpenKeysOverdue(kLater, kRead + kWindow + 1));
  EXPECT_TRUE(rig.merger().OpenKeysOverdue(kLater + kWindow, std::nullopt));
  rig.Add(Query(kRead + kWindow));
  EXPECT_TRUE(rig.merger().OpenKeysDue(kLater));
}

// The key was closed, and its address used again before the read: the earlier rows are another
// key's.
TEST(MergeOpenKeysTest, AKeyClosedBeforeTheReadDoesNotTakeTheNextOnesName) {
  OpenKeysRig rig;
  Rec value = RegistryOp(Operation::kRegSetValue, kT, {.object = kKeyObject});
  value.detail = L"V";
  rig.AddAll({value, Close(kT + 1), Query(kRead + kStep)});
  const std::vector<Row> rows = rig.FinishWith();
  ASSERT_EQ(rows.size(), 3U);
  EXPECT_EQ(rows.at(0).path, L"V");
  EXPECT_TRUE(Partial(rows.at(0)));
  ExpectNoKeyName(rows.at(1));
  EXPECT_EQ(rows.at(2).path, kMachine);
}

TEST(MergeOpenKeysTest, AKeyOpenedBeforeTheReadIsNamedFromItsOpenOn) {
  OpenKeysRig rig;
  rig.AddAll({Query(kT), Open(kT + 1, L"MOCK"), Query(kT + 2)});
  const std::vector<Row> rows = rig.FinishWith();
  ASSERT_EQ(rows.size(), 3U);
  ExpectNoKeyName(rows.at(0));
  EXPECT_TRUE(Partial(rows.at(1))) << "its base is not known";
  EXPECT_EQ(rows.at(2).path, kMachine) << "the key itself told the whole name";
}

// A close can have had no record, and a key opened through a link has another name: from the read's
// time on its name is certain, before it the open's can be right.
TEST(MergeOpenKeysTest, TheReadsNameReplacesAnEarlierOpensWholeOneFromItsTimeOn) {
  OpenKeysRig rig;
  rig.AddAll({Open(kT, kUser), Query(kRead), Query(kRead + 1)});
  const std::vector<Row> rows = rig.FinishWith();
  ASSERT_EQ(rows.size(), 3U);
  EXPECT_EQ(rows.at(0).path, kUser) << "the name asked for";
  EXPECT_EQ(rows.at(1).path, kUser);
  EXPECT_EQ(rows.at(2).path, kMachine);
}

// The open's record had left the window before the names came.
TEST(MergeOpenKeysTest, AStoredOpensWholeNameStandsUntilTheReadToo) {
  OpenKeysRig rig;
  rig.Add(Open(kT, kUser));
  while (rig.merger().Flush(1)) {
  }
  rig.AddAll({Query(kRead), Query(kRead + 1)});
  const std::vector<Row> rows = rig.FinishWith();
  EXPECT_EQ(rows.at(1).path, kUser);
  EXPECT_EQ(rows.at(2).path, kMachine);
}

TEST(MergeOpenKeysTest, AnOpenOrACloseAfterTheReadWins) {
  OpenKeysRig rig;
  rig.AddAll(
      {Query(kT), Close(kRead + 1), Query(kRead + 2), Open(kRead + 3, kUser), Query(kRead + 4)});
  const std::vector<Row> rows = rig.FinishWith();
  ASSERT_EQ(rows.size(), 5U);
  EXPECT_EQ(rows.at(0).path, kMachine);
  EXPECT_EQ(rows.at(1).path, kMachine) << "the close itself";
  ExpectNoKeyName(rows.at(2));
  EXPECT_EQ(rows.at(4).path, kUser);
}

// With a full window records leave before the names come.
TEST(MergeOpenKeysTest, AChangeThatWasStoredBeforeTheNamesCameStillCounts) {
  OpenKeysRig rig;
  rig.AddAll({Query(kT), Close(kRead + 1), Query(kT + 1, kOther)});
  while (rig.merger().Flush(1)) {
  }
  rig.Add(Query(kRead + 2));
  OpenKeys keys = Keys();
  keys.keys.push_back({.object = kOther, .name = kUser});
  rig.Add(Query(kRead + 3, kOther));
  const std::vector<Row> rows = rig.FinishWith(std::move(keys));
  ASSERT_EQ(rows.size(), 5U);
  for (std::size_t early = 0; early < 4; ++early) {
    ExpectNoKeyName(rows.at(early));
  }
  EXPECT_EQ(rows.at(4).path, kUser) << "no change of this one";
  EXPECT_EQ(rig.settled().read, 2U);
  EXPECT_EQ(rig.settled().named, 1U);
}

// A close can be among the lost records.
TEST(MergeOpenKeysTest, NoNameIsGivenBeforeAGapEnds) {
  constexpr std::uint32_t kLost = 3;
  OpenKeysRig rig;
  rig.Add(Query(kT));
  rig.Add(Query(kT + 1), kLost);
  rig.Add(Query(kT + 2));
  std::vector<Row> rows = rig.FinishWith();
  std::erase_if(rows, [](const Row& row) { return row.event.kind != EventKind::kRegQueryKey; });
  ASSERT_EQ(rows.size(), 3U);
  ExpectNoKeyName(rows.at(0));
  EXPECT_EQ(rows.at(2).path, kMachine);
}

TEST(MergeOpenKeysTest, WithAGapAfterTheReadNoNameIsTaken) {
  for (const bool stored_before : {false, true}) {
    OpenKeysRig rig;
    rig.Add(Query(kT));
    rig.Add(Query(kRead + 1, kOther), 1);
    if (stored_before) {
      static_cast<void>(rig.Finish());
    }
    rig.Add(Query(kRead + 2));
    const std::vector<Row> rows = rig.FinishWith();
    ExpectNoKeyName(rows.front());
    ExpectNoKeyName(rows.back());
    EXPECT_EQ(rig.settled().none_for, L"events were dropped after the read");
  }
}

TEST(MergeOpenKeysTest, WithRecordsMissingNoNameIsTaken) {
  OpenKeysRig rig;
  rig.Add(Query(kT));
  ExpectNoKeyName(rig.FinishWith(Keys(), false).at(0));
  EXPECT_EQ(rig.settled().none_for, L"mock loss");
}

// The provider can start after the call that enables it returns.
TEST(MergeOpenKeysTest, NoNameIsTakenFromAReadBeforeTheProviderRan) {
  OpenKeysRig rig;
  rig.Add(Query(kRead + 1));
  ExpectNoKeyName(rig.FinishWith().at(0));
  EXPECT_EQ(rig.settled().none_for, L"no registry event is as old as the read");
}

TEST(MergeOpenKeysTest, AFailedReadNamesNothingAndEndsTheWait) {
  OpenKeysRig rig;
  rig.Add(Query(kT));
  rig.merger().SetOpenKeys({.keys = {}, .incomplete = L"mock failure"});
  EXPECT_TRUE(rig.merger().OpenKeysDue(kT + kWindow));
  ExpectNoKeyName(rig.FinishWith({.keys = {}, .incomplete = L"mock failure"}).at(0));
  EXPECT_EQ(rig.settled().none_for, L"the read gave none");
}

TEST(MergeOpenKeysTest, AReadWithoutKeysIsTheReasonWhateverElseIsMissing) {
  OpenKeysRig rig;
  EXPECT_TRUE(rig.FinishWith({}, false).empty());
  EXPECT_EQ(rig.settled().none_for, L"the read gave none");
}

// A record that arrives after newer ones were stored can be of the key before.
TEST(MergeOpenKeysTest, ALateRecordFromBeforeTheReadTakesNoName) {
  OpenKeysRig rig;
  rig.Add(Query(kT + kStep));
  rig.merger().SetOpenKeys(Keys());
  rig.merger().SettleOpenKeys({});
  while (rig.merger().Flush(1)) {
  }
  rig.AddAll({Query(kT), Query(kRead + kStep)});
  const std::vector<Row> rows = rig.Finish();
  ASSERT_EQ(rows.size(), 3U);
  EXPECT_EQ(rows.at(0).path, kMachine);
  ExpectNoKeyName(rows.at(1));
  EXPECT_EQ(rows.at(2).path, kMachine);
}

TEST(MergeOpenKeysTest, TheReadsOwnRegistryRecordsHaveNoRow) {
  OpenKeysRig rig;
  Rec file = test::FileOp(Operation::kFileClose, kT + 2);
  rig.AddAll({ByReader(Query(kT)), ByReader(Query(kReadEnd)), ByReader(Query(kReadEnd + 1)),
              ByReader(std::move(file))});
  const std::vector<Row> rows = rig.FinishWith();
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(0).event.kind, EventKind::kFileClose);
  EXPECT_EQ(rows.at(1).event.time, kReadEnd + 1);
}

TEST(MergeOpenKeysTest, TheNamesWaitingAreCountedAndFreed) {
  OpenKeysRig rig;
  const std::size_t before = rig.merger().RetainedBytes().names;
  rig.Add(Close(kT));
  rig.merger().SetOpenKeys(Keys());
  const std::size_t waiting = rig.merger().RetainedBytes().names;
  EXPECT_GE(waiting, before + (std::wstring(kMachine).size() * sizeof(wchar_t)));
  rig.merger().SettleOpenKeys({});
  EXPECT_GT(rig.merger().RetainedBytes().names, before) << "after the close";
  static_cast<void>(rig.Finish());
}

}  // namespace
}  // namespace qi::capture
