// Native-access lane: the class 5 probe's check passes with this build's row and refuses the row
// with any one reserved-field offset moved by 8 bytes, naming the field.

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "layouts/layout_table.h"
#include "layouts/system_information.h"
#include "probes/system_checks.h"
#include "qi/native/processes.h"
#include "qi/native/windows_build.h"

namespace qi::native {
namespace {

using layouts::SystemProcessOffsets;

constexpr std::size_t kShift = 8;

struct Planted {
  std::size_t SystemProcessOffsets::* field;
  std::vector<std::wstring> names;  // The reason names one of these.
};

// The default clock tick in 100 ns units: process times advance by it.
constexpr std::uint64_t kTick = 156'250;
constexpr std::uint64_t kTicksApart = 3;
constexpr std::chrono::milliseconds kSpinBound{2000};
constexpr int kSpinsPerRead = 100'000;

// UserTime shifted by 8 reads KernelTime, which passes the check when it falls between the two
// UserTime reads: tick-quantized times that are equal. True when user and kernel time are at
// least three ticks apart either way; otherwise spins in user mode until user time leads by three.
// The check retries once: up to two enumerations of kernel work run after the spin.
[[nodiscard]] bool SpinUntilTimesApart() {
  const auto deadline = std::chrono::steady_clock::now() + kSpinBound;
  volatile std::uint64_t sink = 0;  // Keeps the spin from being optimized away.
  for (;;) {
    const Result<ProcessTimes> times = ProcessHandle::Current().Times();
    if (times && (times->user >= times->kernel + (kTicksApart * kTick) ||
                  times->kernel >= times->user + (kTicksApart * kTick))) {
      return true;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    for (int i = 0; i < kSpinsPerRead; ++i) {
      sink = sink + static_cast<std::uint64_t>(i);
    }
  }
}

TEST(SystemLayoutTest, TheClassFiveCheckRefusesEveryShiftedField) {
  const Result<WindowsBuild> build = QueryWindowsBuild();
  ASSERT_TRUE(build) << build.error().ToString();
  const auto* row =
      layouts::FindRow(layouts::SystemProcessRows(), build->build, layouts::ProcessWidth::k64);
  if (row == nullptr) {
    GTEST_SKIP() << "no SystemProcessInformation row for build " << build->build;
  }
  const probes::Outcome real = probes::CheckSystemProcessOffsets(row->offsets);
  ASSERT_TRUE(real) << real.error();

  const std::vector<Planted> planted = {
      {.field = &SystemProcessOffsets::private_working_set, .names = {L"WorkingSetPrivateSize"}},
      {.field = &SystemProcessOffsets::create_time, .names = {L"CreateTime"}},
      {.field = &SystemProcessOffsets::user_time, .names = {L"UserTime"}},
      {.field = &SystemProcessOffsets::kernel_time, .names = {L"KernelTime"}},
      // Reads HandleCount with SessionId above it: the decoder refuses a parent PID wider than 32
      // bits (any process outside session 0), otherwise the Toolhelp32 comparison; both name
      // the field.
      {.field = &SystemProcessOffsets::parent_pid, .names = {L"InheritedFromUniqueProcessId"}},
      {.field = &SystemProcessOffsets::page_faults, .names = {L"PageFaultCount"}},
      {.field = &SystemProcessOffsets::io, .names = {L"OperationCount", L"TransferCount"}},
  };
  for (const Planted& plant : planted) {
    // Right before each time plant: every check runs kernel-mode work, which can bring the two
    // times within three ticks again.
    if (plant.field == &SystemProcessOffsets::user_time ||
        plant.field == &SystemProcessOffsets::kernel_time) {
      ASSERT_TRUE(SpinUntilTimesApart()) << "user and kernel time not three ticks apart in 2 s";
    }
    SystemProcessOffsets offsets = row->offsets;
    offsets.*plant.field += kShift;
    const probes::Outcome outcome = probes::CheckSystemProcessOffsets(offsets);
    ASSERT_FALSE(outcome) << plant.names.front() << " shifted passed";
    bool named = false;
    for (const std::wstring& name : plant.names) {
      named = named || outcome.error().find(name) != std::wstring::npos;
    }
    EXPECT_TRUE(named) << "shifted " << testing::PrintToString(plant.names.front())
                       << ", reason: " << testing::PrintToString(outcome.error());
  }
}

}  // namespace
}  // namespace qi::native
