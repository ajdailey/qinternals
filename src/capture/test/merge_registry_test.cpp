// The Merger's registry joins.

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "merge_rig.h"
#include "qi/capture/event.h"
#include "qi/capture/raw_record.h"

namespace qi::capture {
namespace {

using test::BothOrders;
using test::kNotFound;
using test::kT;
using test::Make;
using test::MergeRig;
using test::Rec;
using test::RegistryOp;
using test::Row;

constexpr std::uint64_t kKeyObject = 0xFFFF'B000'0000'1000;
constexpr std::uint64_t kBase = 0xFFFF'B000'0000'2000;
constexpr const wchar_t* kMachine = L"\\REGISTRY\\MACHINE\\MOCK";

// An open of `relative` under kBase.
[[nodiscard]] Rec OpenKey(std::int64_t time, std::wstring relative,
                          const test::OpenedKey& key = {.object = kKeyObject}) {
  Rec made = RegistryOp(Operation::kRegOpenKey, time, key);
  made.record.key = kBase;
  made.name = std::move(relative);
  return made;
}

// The provider's record of a key object's name.
[[nodiscard]] Rec KeyName(std::int64_t time, const test::OpenedKey& key, std::wstring name) {
  Rec made = Make(Operation::kRegKeyName, Source::kRegistry, time);
  made.record.object = key.object;
  made.name = std::move(name);
  return made;
}

[[nodiscard]] Rec SetValue(std::int64_t time, std::uint64_t object, std::wstring value) {
  Rec made = RegistryOp(Operation::kRegSetValue, time, {.object = object});
  made.detail = std::move(value);
  return made;
}

TEST(MergeRegistryTest, ARelativeOpenJoinsItsBaseAndNamesItsKeyObject) {
  const std::vector<Row> rows =
      BothOrders({KeyName(990, {.object = kBase}, kMachine), OpenKey(1000, L"Sub"),
                  SetValue(1001, kKeyObject, L"Value")});
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(0).path, std::wstring(kMachine) + L"\\Sub");
  EXPECT_EQ(rows.at(1).path, std::wstring(kMachine) + L"\\Sub\\Value");
  EXPECT_EQ(rows.at(1).event.kind, EventKind::kRegSetValue);
}

TEST(MergeRegistryTest, AWholeNameIgnoresTheBase) {
  const std::vector<Row> rows = BothOrders(
      {KeyName(990, {.object = kBase}, kMachine), OpenKey(1000, L"\\Registry\\User\\Mock")});
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows.at(0).path, L"\\Registry\\User\\Mock");
}

TEST(MergeRegistryTest, AReusedKeyObjectOrBaseNeverKeepsItsOldName) {
  const std::vector<Row> rows = BothOrders(
      {KeyName(990, {.object = kBase}, kMachine), OpenKey(1000, L"Sub"),
       RegistryOp(Operation::kRegCloseKey, 1002, {.object = kKeyObject}),
       SetValue(1003, kKeyObject, L"V"),
       RegistryOp(Operation::kRegCloseKey, 1004, {.object = kBase}), OpenKey(1005, L"Other")});
  ASSERT_EQ(rows.size(), 5U);
  EXPECT_EQ(rows.at(1).path, std::wstring(kMachine) + L"\\Sub") << "the close itself";
  EXPECT_FALSE(rows.at(1).Has(event_flag::kPartialPath));
  EXPECT_EQ(rows.at(2).path, L"V") << "the key object after its close";
  EXPECT_TRUE(rows.at(2).Has(event_flag::kPartialPath));
  EXPECT_EQ(rows.at(4).path, L"Other") << "the base after its close";
  EXPECT_TRUE(rows.at(4).Has(event_flag::kPartialPath));
}

TEST(MergeRegistryTest, AFailedOpenNamesNothing) {
  const std::vector<Row> rows =
      BothOrders({OpenKey(1000, kMachine, {.object = kKeyObject, .status = kNotFound}),
                  SetValue(1001, kKeyObject, L"V")});
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.at(0).event.status, kNotFound);
  EXPECT_EQ(rows.at(1).path, L"V");
  EXPECT_TRUE(rows.at(1).Has(event_flag::kPartialPath));
}

// An open under a key without a name gives the end of a name, and so does every row of the key it
// opened, until a record names the key whole.
TEST(MergeRegistryTest, APartialPathStaysMarkedOnEveryRowOfItsKey) {
  constexpr std::int64_t kWhole = 1004;
  const std::vector<Row> rows =
      BothOrders({OpenKey(1000, L"Software\\Mock"), SetValue(1002, kKeyObject, L"V"),
                  KeyName(kWhole, {.object = kKeyObject}, kMachine),
                  SetValue(1005, kKeyObject, L"V"), OpenKey(1006, L"\\REGISTRYX"),
                  RegistryOp(Operation::kRegQueryKey, 1007, {.object = kBase})});
  ASSERT_EQ(rows.size(), 5U);
  EXPECT_EQ(rows.at(0).path, L"Software\\Mock");
  EXPECT_TRUE(rows.at(0).Has(event_flag::kPartialPath));
  EXPECT_EQ(rows.at(1).path, L"Software\\Mock\\V");
  EXPECT_TRUE(rows.at(1).Has(event_flag::kPartialPath));
  EXPECT_EQ(rows.at(2).path, std::wstring(kMachine) + L"\\V");
  EXPECT_FALSE(rows.at(2).Has(event_flag::kPartialPath));
  EXPECT_TRUE(rows.at(3).Has(event_flag::kPartialPath)) << "not below \\REGISTRY";
  EXPECT_EQ(rows.at(4).path, L"");
  EXPECT_FALSE(rows.at(4).Has(event_flag::kPartialPath)) << "no name at all";
}

// A key object can have the address of a control block freed before it.
TEST(MergeRegistryTest, AControlBlocksNameIsNoKeyObjects) {
  Rec block = Make(Operation::kKcbName, Source::kKernelRegistry, kT);
  block.record.object = kKeyObject;
  block.name = kMachine;
  const std::vector<Row> rows = BothOrders({block, SetValue(kT + 1, kKeyObject, L"V")});
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows.at(0).path, L"V");
  EXPECT_TRUE(rows.at(0).Has(event_flag::kPartialPath));
}

TEST(MergeRegistryTest, AnOpenWithoutANameEndsTheKeyObjectsEarlierName) {
  MergeRig rig;
  rig.AddAll({OpenKey(kT, kMachine), OpenKey(kT + 1, L""), SetValue(kT + 2, kKeyObject, L"V")});
  const Row row = rig.Finish().back();
  EXPECT_EQ(row.path, L"V");
  EXPECT_TRUE(row.Has(event_flag::kPartialPath));
}

}  // namespace
}  // namespace qi::capture
