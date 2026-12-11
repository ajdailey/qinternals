// Native-access lane: every layout row that covers this build, read back from a live process and
// checked against documented APIs (layout_check.h). 64-bit rows read this process; WOW64 rows
// read a 32-bit cmd.exe started for the test. A row for other builds is skipped.

#include <gtest/gtest.h>
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>

#include "layouts/layout_check.h"
#include "layouts/layout_table.h"
#include "layouts/peb_loader.h"
#include "layouts/process_parameters.h"
#include "layouts/wow64_check.h"
#include "qi/native/windows_build.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native::layouts {
namespace {

using test_support::HandleCountGuard;
using test_support::ScopedTempDir;

// The build this test runs on.
[[nodiscard]] std::uint32_t ThisBuild() {
  const Result<WindowsBuild> build = QueryWindowsBuild();
  return build ? build->build : 0;
}

[[nodiscard]] std::string RowName(const ::testing::TestParamInfo<std::size_t>& info,
                                  ProcessWidth width) {
  return std::format("row{}_{}", info.param, width == ProcessWidth::k64 ? "64" : "wow64");
}

// Runs `check` twice, expecting success, and the handle count unchanged by the second run: the
// first run opens what process creation, the loader and psapi keep for later calls.
template <typename Check>
void ExpectPassesTwice(Check check) {
  const Result<void> first = check();
  EXPECT_TRUE(first.has_value()) << first.error().ToString();
  const HandleCountGuard guard;
  const Result<void> second = check();
  EXPECT_TRUE(second.has_value()) << second.error().ToString();
  EXPECT_EQ(guard.Delta(), std::optional<std::int64_t>(0));
}

// A WOW64 cmd.exe started in `directory`, once it runs.
[[nodiscard]] Result<Wow64Child> StartRunning(const std::filesystem::path& image,
                                              const std::filesystem::path& directory) {
  Result<Wow64Child> child = Wow64Child::Start(image, directory);
  if (!child) {
    return child;
  }
  if (Result<void> running = child->WaitUntilRunning(); !running) {
    return std::unexpected(running.error());
  }
  return child;
}

class PebLoaderRowTest : public ::testing::TestWithParam<std::size_t> {};

TEST_P(PebLoaderRowTest, MatchesDocumentedValues) {
  const LayoutRow<PebLoaderOffsets>& row = PebLoaderRows().subspan(GetParam()).front();
  const std::uint32_t build = ThisBuild();
  if (!row.builds.Contains(build)) {
    GTEST_SKIP() << "row covers " << row.builds.first << "-" << row.builds.last << ", not "
                 << build;
  }
  if (row.width == ProcessWidth::k64) {
    const Result<DocumentedProcess> self = ThisProcess();
    ASSERT_TRUE(self.has_value()) << self.error().ToString();
    ExpectPassesTwice([&row, &self]() -> Result<void> {
      if (Result<void> checked =
              CheckPebLoaderRow(GetCurrentProcess(), row.offsets, row.width, self->image_path);
          !checked) {
        return checked;
      }
      return CheckLoadCountInThisProcess(row.offsets);
    });
    return;
  }
  const std::optional<std::filesystem::path> image = Wow64CommandProcessor();
  if (!image) {
    GTEST_SKIP() << "WOW64 is not installed";
  }
  const ScopedTempDir directory;
  ExpectPassesTwice([&row, &image, &directory]() -> Result<void> {
    const Result<Wow64Child> child = StartRunning(*image, directory.path());
    if (!child) {
      return std::unexpected(child.error());
    }
    return CheckPebLoaderRow(child->process(), row.offsets, row.width, image->wstring());
  });
}

INSTANTIATE_TEST_SUITE_P(Rows, PebLoaderRowTest,
                         ::testing::Range<std::size_t>(0, PebLoaderRows().size()),
                         [](const ::testing::TestParamInfo<std::size_t>& info) {
                           return RowName(info, PebLoaderRows().subspan(info.param).front().width);
                         });

// LDR_DDAG_NODE.LowestLink follows LoadCount and LoadWhileUnloadingCount.
constexpr std::uint32_t kLowestLinkAfterLoadCount = 8;

// The 64-bit row with LoadCount read from LowestLink: a second load leaves that field unchanged,
// so the load-count check fails.
TEST(PebLoaderPlantedTest, WrongLoadCountOffsetFails) {
  const LayoutRow<PebLoaderOffsets>* row = FindRow(PebLoaderRows(), ThisBuild(), ProcessWidth::k64);
  if (row == nullptr) {
    GTEST_SKIP() << "no 64-bit row for build " << ThisBuild();
  }
  PebLoaderOffsets planted = row->offsets;
  planted.ddag_load_count += kLowestLinkAfterLoadCount;
  const Result<void> checked = CheckLoadCountInThisProcess(planted);
  ASSERT_FALSE(checked.has_value());
  const std::wstring message = checked.error().ToString();
  EXPECT_EQ(checked.error().code(), static_cast<std::uint32_t>(ERROR_INVALID_DATA)) << message;
  EXPECT_NE(message.find(L"load count"), std::wstring::npos) << message;
}

class ProcessParametersRowTest : public ::testing::TestWithParam<std::size_t> {};

TEST_P(ProcessParametersRowTest, MatchesDocumentedValues) {
  const LayoutRow<ProcessParametersOffsets>& row =
      ProcessParametersRows().subspan(GetParam()).front();
  const std::uint32_t build = ThisBuild();
  if (!row.builds.Contains(build)) {
    GTEST_SKIP() << "row covers " << row.builds.first << "-" << row.builds.last << ", not "
                 << build;
  }
  const Result<DocumentedProcess> self = ThisProcess();
  ASSERT_TRUE(self.has_value()) << self.error().ToString();
  if (row.width == ProcessWidth::k64) {
    ExpectPassesTwice([&row, &self] {
      return CheckProcessParametersRow(GetCurrentProcess(), row.offsets, row.width, *self);
    });
    return;
  }
  const std::optional<std::filesystem::path> image = Wow64CommandProcessor();
  if (!image) {
    GTEST_SKIP() << "WOW64 is not installed";
  }
  const ScopedTempDir directory;
  ExpectPassesTwice([&row, &self, &image, &directory]() -> Result<void> {
    const Result<Wow64Child> child = StartRunning(*image, directory.path());
    if (!child) {
      return std::unexpected(child.error());
    }
    const DocumentedProcess expected{.image_path = image->wstring(),
                                     .command_line = child->command_line(),
                                     .current_directory = directory.path().wstring(),
                                     .system_root = self->system_root};
    return CheckProcessParametersRow(child->process(), row.offsets, row.width, expected);
  });
}

INSTANTIATE_TEST_SUITE_P(Rows, ProcessParametersRowTest,
                         ::testing::Range<std::size_t>(0, ProcessParametersRows().size()),
                         [](const ::testing::TestParamInfo<std::size_t>& info) {
                           return RowName(
                               info, ProcessParametersRows().subspan(info.param).front().width);
                         });

}  // namespace
}  // namespace qi::native::layouts
