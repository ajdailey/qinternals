// The layout readers against mock structures in this process's memory, the loader flags check,
// the verified-build lookup and the WOW64 check cache. Default lane: ReadProcessMemory on this
// process only.

#include "layouts/layout_check.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <ios>
#include <span>
#include <stop_token>
#include <string_view>
#include <tuple>
#include <vector>

#include "layouts/layout_readers.h"
#include "layouts/layout_table.h"
#include "layouts/peb_loader.h"
#include "layouts/process_parameters.h"
#include "layouts/wow64_check.h"

namespace qi::native::layouts {
namespace {

// A 64-bit UNICODE_STRING.
struct MockUnicodeString {
  std::uint16_t length = 0;
  std::uint16_t maximum_length = 0;
  std::uint32_t padding = 0;
  std::uint64_t buffer = 0;
};

constexpr ProcessParametersOffsets kMockOffsets{.peb_process_parameters = 0,
                                                .flags = 0x08,
                                                .current_directory = 0x10,
                                                .image_path_name = 0x20,
                                                .command_line = 0x30,
                                                .environment = 0x40,
                                                .environment_size = 0x48};
constexpr std::size_t kBlockSize = 0x100;
constexpr std::size_t kDirectoryText = 0x60;
constexpr std::size_t kImageText = 0x90;
constexpr std::size_t kCommandText = 0xC0;
constexpr std::uint64_t kMockEnvironment = 0x1234000;
constexpr std::uint64_t kMockEnvironmentSize = 0x200;
constexpr std::wstring_view kDirectory = L"C:\\mock";
constexpr std::wstring_view kImage = L"C:\\mock\\mock.exe";
constexpr std::wstring_view kCommand = L"mock.exe /flagword";
constexpr std::uint32_t kNormalized = 0x1;

template <typename T>
void Put(std::span<std::byte> block, std::size_t offset, const T& value) {
  std::memcpy(block.subspan(offset, sizeof(T)).data(), &value, sizeof(T));
}

// A parameters block whose strings point at text inside it: by address when `normalized`,
// otherwise by offset from the block.
[[nodiscard]] std::vector<std::byte> MockBlock(bool normalized) {
  std::vector<std::byte> block(kBlockSize);
  const std::uint64_t base = normalized ? std::bit_cast<std::uintptr_t>(block.data()) : 0;
  Put(block, kMockOffsets.flags, normalized ? kNormalized : 0U);
  for (const auto& [field, text_offset, text] :
       {std::tuple{kMockOffsets.current_directory, kDirectoryText, kDirectory},
        std::tuple{kMockOffsets.image_path_name, kImageText, kImage},
        std::tuple{kMockOffsets.command_line, kCommandText, kCommand}}) {
    const auto bytes = static_cast<std::uint16_t>(text.size() * sizeof(wchar_t));
    Put(block, field,
        MockUnicodeString{.length = bytes, .maximum_length = bytes, .buffer = base + text_offset});
    std::memcpy(std::span(block).subspan(text_offset, bytes).data(), text.data(), bytes);
  }
  Put(block, kMockOffsets.environment, kMockEnvironment);
  Put(block, kMockOffsets.environment_size, kMockEnvironmentSize);
  return block;
}

void ExpectMockParameters(bool normalized) {
  const std::vector<std::byte> block = MockBlock(normalized);
  const Result<ProcessParameters> parameters =
      ReadProcessParametersAt(GetCurrentProcess(), std::bit_cast<std::uintptr_t>(block.data()),
                              kMockOffsets, ProcessWidth::k64);
  ASSERT_TRUE(parameters.has_value()) << parameters.error().ToString();
  EXPECT_EQ(parameters->normalized, normalized);
  EXPECT_EQ(parameters->current_directory, kDirectory);
  EXPECT_EQ(parameters->image_path_name, kImage);
  EXPECT_EQ(parameters->command_line, kCommand);
  EXPECT_EQ(parameters->environment, kMockEnvironment);
  EXPECT_EQ(parameters->environment_size, kMockEnvironmentSize);
}

TEST(LayoutCheckTest, NormalizedParametersPointAtTheirText) { ExpectMockParameters(true); }

TEST(LayoutCheckTest, DenormalizedParametersAreOffsetsFromTheBlock) { ExpectMockParameters(false); }

TEST(LayoutCheckTest, CachedCheckRunsOnce) {
  CachedCheck cache;
  int runs = 0;
  const auto failing = [&runs]() -> Result<void> {
    ++runs;
    return std::unexpected(Error::Win32(ERROR_INVALID_DATA, L"mock check"));
  };
  const Result<void> first = cache.Get(failing);
  const Result<void> second = cache.Get(failing);
  EXPECT_EQ(runs, 1);
  ASSERT_FALSE(first.has_value());
  EXPECT_EQ(first, second);
}

// A caller whose stop is requested runs no check, and reads one that has run.
TEST(LayoutCheckTest, AStoppedCallerRunsNoCheck) {
  CachedCheck cache;
  std::stop_source stop;
  stop.request_stop();
  int runs = 0;
  const auto passing = [&runs]() -> Result<void> {
    ++runs;
    return {};
  };
  EXPECT_EQ(cache.Get(passing, stop.get_token()), Result<void>(std::unexpected(CheckCanceled())));
  EXPECT_EQ(runs, 0);
  EXPECT_TRUE(cache.Get(passing));
  EXPECT_TRUE(cache.Get(passing, stop.get_token()));
  EXPECT_EQ(runs, 1);
}

// A check its stop token ended is not the result: the next call runs it again.
TEST(LayoutCheckTest, ACanceledCheckRunsAgain) {
  CachedCheck cache;
  EXPECT_EQ(cache.Get([]() -> Result<void> { return std::unexpected(CheckCanceled()); }),
            Result<void>(std::unexpected(CheckCanceled())));
  int runs = 0;
  EXPECT_TRUE(cache.Get([&runs]() -> Result<void> {
    ++runs;
    return {};
  }));
  EXPECT_EQ(runs, 1);
}

struct MockOffsets {
  std::uint32_t field = 0;
};

constexpr std::uint32_t kVerified = 26300;
constexpr std::array<std::uint32_t, 1> kVerifiedList = {kVerified};

TEST(LayoutCheckTest, UnverifiedIsEveryBuildNotInTheList) {
  constexpr LayoutRow<MockOffsets> kRow{.builds = {.first = 1, .last = kOpenEnded},
                                        .width = ProcessWidth::kWow64,
                                        .offsets = {},
                                        .verified_x64 = kVerifiedList,
                                        .verified_arm64 = kVerifiedList};
  EXPECT_TRUE(Unverified(kRow, kVerified - 1));
  EXPECT_FALSE(Unverified(kRow, kVerified));
  EXPECT_TRUE(Unverified(kRow, kVerified + 1));
  constexpr LayoutRow<MockOffsets> kNoList{.builds = {.first = 1, .last = kOpenEnded},
                                           .width = ProcessWidth::kWow64,
                                           .offsets = {},
                                           .verified_x64 = {},
                                           .verified_arm64 = {}};
  EXPECT_TRUE(Unverified(kNoList, kVerified));
}

// Flags values read on build 26300.
constexpr std::array<std::uint32_t, 6> kListedFlags = {0x20A2CC, 0x20A2C4, 0x2CA2CC,
                                                       0xA2CC,   0x22C0,   0x14002C0};
// ObsoleteLoadCount values (0xFFFF, 6), zero, and the set bits without InExceptionTable.
constexpr std::array<std::uint32_t, 4> kNeighborValues = {0xFFFF, 0x6, 0x0, 0xC0};

TEST(LayoutCheckTest, PlausibleLoaderFlagsAcceptsListedEntriesOnly) {
  for (const std::uint32_t flags : kListedFlags) {
    EXPECT_TRUE(PlausibleLoaderFlags(flags)) << std::hex << flags;
  }
  for (const std::uint32_t flags : kNeighborValues) {
    EXPECT_FALSE(PlausibleLoaderFlags(flags)) << std::hex << flags;
  }
}

TEST(LayoutCheckTest, NewestRowsCoverLaterBuilds) {
  for (const ProcessWidth width : {ProcessWidth::k64, ProcessWidth::kWow64}) {
    EXPECT_NE(FindRow(PebLoaderRows(), kOpenEnded, width), nullptr);
    EXPECT_NE(FindRow(ProcessParametersRows(), kOpenEnded, width), nullptr);
  }
}

}  // namespace
}  // namespace qi::native::layouts
