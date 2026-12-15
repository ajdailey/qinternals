// Native-access lane: the WOW64 layout check against a 32-bit child, with the rows that cover this
// build, with planted wrong offsets, and through the cache on an unverified build.

#include "layouts/wow64_check.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

#include "layouts/layout_table.h"
#include "layouts/peb_loader.h"
#include "layouts/process_parameters.h"
#include "qi/native/windows_build.h"
#include "qi/test_support/handle_count_guard.h"

namespace qi::native::layouts {
namespace {

using test_support::HandleCountGuard;

constexpr std::uint32_t kListEntry32Size = 8;

class Wow64CheckTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const Result<WindowsBuild> build = QueryWindowsBuild();
    ASSERT_TRUE(build.has_value()) << build.error().ToString();
    build_ = build->build;
    loader_ = FindRow(PebLoaderRows(), build_, ProcessWidth::kWow64);
    parameters_ = FindRow(ProcessParametersRows(), build_, ProcessWidth::kWow64);
    if (loader_ == nullptr || parameters_ == nullptr) {
      GTEST_SKIP() << "no WOW64 row for build " << build_;
    }
    if (!Wow64CommandProcessor()) {
      GTEST_SKIP() << "WOW64 is not installed";
    }
    // The first child of a process leaves handles that later process creation reuses.
    const Result<void> warm_up = RunWow64LayoutCheck(loader_->offsets, parameters_->offsets);
    ASSERT_TRUE(warm_up.has_value()) << warm_up.error().ToString();
  }

  [[nodiscard]] std::uint32_t build() const noexcept { return build_; }
  [[nodiscard]] const LayoutRow<PebLoaderOffsets>& loader() const noexcept { return *loader_; }
  [[nodiscard]] const LayoutRow<ProcessParametersOffsets>& parameters() const noexcept {
    return *parameters_;
  }

 private:
  std::uint32_t build_ = 0;
  const LayoutRow<PebLoaderOffsets>* loader_ = nullptr;
  const LayoutRow<ProcessParametersOffsets>* parameters_ = nullptr;
};

TEST_F(Wow64CheckTest, RowsForThisBuildPass) {
  const HandleCountGuard guard;
  const Result<void> checked = RunWow64LayoutCheck(loader().offsets, parameters().offsets);
  EXPECT_TRUE(checked.has_value()) << checked.error().ToString();
  EXPECT_EQ(guard.Delta(), std::optional<std::int64_t>(0));
}

// The child is ended and its handles closed as on every other path.
TEST_F(Wow64CheckTest, AStopEndsTheCheck) {
  const HandleCountGuard guard;
  std::stop_source stop;
  stop.request_stop();
  EXPECT_EQ(RunWow64LayoutCheck(loader().offsets, parameters().offsets, stop.get_token()),
            Result<void>(std::unexpected(CheckCanceled())));
  EXPECT_EQ(guard.Delta(), std::optional<std::int64_t>(0));
}

// Runs the check with planted offsets and expects ERROR_INVALID_DATA with `field` in the message,
// and the handle count unchanged.
void ExpectPlantedFails(const PebLoaderOffsets& loader, const ProcessParametersOffsets& parameters,
                        std::wstring_view field) {
  const HandleCountGuard guard;
  const Result<void> checked = RunWow64LayoutCheck(loader, parameters);
  ASSERT_FALSE(checked.has_value());
  const std::wstring message = checked.error().ToString();
  EXPECT_EQ(checked.error().code(), static_cast<std::uint32_t>(ERROR_INVALID_DATA)) << message;
  EXPECT_NE(message.find(field), std::wstring::npos) << message;
  EXPECT_EQ(guard.Delta(), std::optional<std::int64_t>(0));
}

TEST_F(Wow64CheckTest, WrongFullNameOffsetFails) {
  PebLoaderOffsets planted = loader().offsets;
  planted.entry_full_name = planted.entry_base_name;  // Reads "cmd.exe" as the full path.
  ExpectPlantedFails(planted, parameters().offsets, L"first loader entry");
}

TEST_F(Wow64CheckTest, WrongSizeOffsetFails) {
  PebLoaderOffsets planted = loader().offsets;
  planted.entry_size_of_image = planted.entry_full_name;  // Reads the name's two lengths.
  ExpectPlantedFails(planted, parameters().offsets, L"size ");
}

TEST_F(Wow64CheckTest, WrongFlagsOffsetFails) {
  PebLoaderOffsets planted = loader().offsets;
  planted.entry_flags = planted.entry_obsolete_load_count;
  ExpectPlantedFails(planted, parameters().offsets, L"flags ");
}

TEST_F(Wow64CheckTest, WrongNodeModuleLinkOffsetFails) {
  PebLoaderOffsets planted = loader().offsets;
  planted.entry_node_module_link += kListEntry32Size;  // LoadContext follows NodeModuleLink.
  ExpectPlantedFails(planted, parameters().offsets, L"does not list the entry");
}

TEST_F(Wow64CheckTest, WrongParametersOffsetFails) {
  ProcessParametersOffsets planted = parameters().offsets;
  planted.command_line = planted.image_path_name;  // Reads the image path as the command line.
  ExpectPlantedFails(loader().offsets, planted, L"command line");
}

TEST_F(Wow64CheckTest, CheckedRowsAreTheRowsForThisBuild) {
  const Result<Wow64Rows> first = CheckedWow64Rows(build());
  ASSERT_TRUE(first.has_value()) << first.error().ToString();
  EXPECT_EQ(first->loader, &loader());
  EXPECT_EQ(first->parameters, &parameters());
}

// A later build missing from the verified lists, covered by the same open-ended rows, runs the
// cached check: every call returns this build's rows.
TEST_F(Wow64CheckTest, CheckedRowsOnAnUnverifiedBuildPassTheCachedCheck) {
  std::uint32_t later = build() + 1;
  while (!Unverified(loader(), later) || !Unverified(parameters(), later)) {
    ++later;
  }
  if (FindRow(PebLoaderRows(), later, ProcessWidth::kWow64) != &loader() ||
      FindRow(ProcessParametersRows(), later, ProcessWidth::kWow64) != &parameters()) {
    GTEST_SKIP() << "this build's rows do not cover build " << later;
  }
  for (int call = 0; call < 2; ++call) {
    const Result<Wow64Rows> rows = CheckedWow64Rows(later);
    ASSERT_TRUE(rows.has_value()) << rows.error().ToString();
    EXPECT_EQ(rows->loader, &loader());
    EXPECT_EQ(rows->parameters, &parameters());
  }
}

}  // namespace
}  // namespace qi::native::layouts
