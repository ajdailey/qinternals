// The Processes tab's header totals as text, without a window: each column's pattern, the title
// alone while a total is unknown or failed, and no total on another column.

#include "qi/ui/header_text.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>

#include "qi/controllers/processes_controller.h"
#include "qi/snapshot/column_layout.h"

namespace qi::ui {
namespace {

using snapshot::ProcessColumn;

[[nodiscard]] HeaderWords MockWords() {
  return HeaderWords{.cpu_title = L"CPU",
                     .cpu = L"CPU {}%",
                     .memory_title = L"Memory %",
                     .memory = L"Memory {}%",
                     .disk_title = L"Disk",
                     .disk = L"Disk {}%",
                     .network_title = L"Network",
                     .network = L"Network {} Mbps"};
}

[[nodiscard]] std::wstring TextOf(ProcessColumn column, const controllers::ProcessesState& state) {
  return HeaderTotalText(column, state, MockWords()).value_or(L"none");
}

TEST(HeaderTextTest, EachColumnShowsItsTotal) {
  constexpr double kCpu = 12.4;
  constexpr double kMemory = 40.6;
  constexpr double kDisk = 7.0;
  constexpr std::uint64_t kRate = 400'000;  // 3.2 Mbps.
  controllers::ProcessesState state;
  state.cpu.percent = kCpu;
  state.memory.percent = kMemory;
  state.disk.percent = kDisk;
  state.network.bytes_per_second = kRate;
  EXPECT_EQ(TextOf(ProcessColumn::kCpu, state), L"CPU 12%");
  EXPECT_EQ(TextOf(ProcessColumn::kMemoryPercent, state), L"Memory 41%");
  EXPECT_EQ(TextOf(ProcessColumn::kDisk, state), L"Disk 7%");
  EXPECT_FALSE(HeaderTotalText(ProcessColumn::kIo, state, MockWords()));
  EXPECT_EQ(TextOf(ProcessColumn::kNetwork, state), L"Network 3.2 Mbps");
  EXPECT_FALSE(HeaderTotalText(ProcessColumn::kPrivateBytes, state, MockWords()));
}

TEST(HeaderTextTest, AnUnknownOrFailedTotalShowsTheTitle) {
  controllers::ProcessesState state;
  state.disk.error = L"mock disks";
  EXPECT_EQ(TextOf(ProcessColumn::kCpu, state), L"CPU");
  EXPECT_EQ(TextOf(ProcessColumn::kMemoryPercent, state), L"Memory %");
  EXPECT_EQ(TextOf(ProcessColumn::kDisk, state), L"Disk");
  EXPECT_EQ(TextOf(ProcessColumn::kNetwork, state), L"Network");
}

TEST(HeaderTextTest, TheWidestValues) {
  constexpr double kAll = 100.0;
  constexpr std::uint64_t kGigabit = 125'000'000;
  constexpr std::uint64_t kBelowHundred = 12'495'000;  // 99.96 Mbps rounds to 100.
  controllers::ProcessesState state;
  state.cpu.percent = kAll;
  state.network.bytes_per_second = kGigabit;
  EXPECT_EQ(TextOf(ProcessColumn::kCpu, state), L"CPU 100%");
  EXPECT_EQ(TextOf(ProcessColumn::kNetwork, state), L"Network 1000 Mbps");
  state.network.bytes_per_second = 0;
  EXPECT_EQ(TextOf(ProcessColumn::kNetwork, state), L"Network 0 Mbps");
  state.network.bytes_per_second = kBelowHundred;
  EXPECT_EQ(TextOf(ProcessColumn::kNetwork, state), L"Network 100 Mbps");
}

}  // namespace
}  // namespace qi::ui
