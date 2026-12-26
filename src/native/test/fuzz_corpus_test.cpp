// The loader_walk and process_params seed corpora: each committed seed replays through its fuzz
// harness and decodes to its expected outcome.

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "layouts/layout_readers.h"
#include "layouts/layout_table.h"
#include "layouts/peb_loader.h"
#include "layouts/process_parameters.h"
#include "remote_memory.h"

namespace qi::native::fuzz {
int LoaderWalkOneInput(const std::uint8_t* data, std::size_t size);
int ProcessParamsOneInput(const std::uint8_t* data, std::size_t size);
std::vector<std::uint64_t> ParametersBlock(std::span<const std::byte> source,
                                           const layouts::ProcessParametersOffsets& offsets,
                                           layouts::ProcessWidth width);
}  // namespace qi::native::fuzz

namespace qi::native {
namespace {

using layouts::LoaderWalkEnd;
using layouts::ProcessWidth;

constexpr std::uint32_t kBuild = 26300;
constexpr std::uint64_t kBase = 0x10000;  // The harness's memory base.
constexpr std::size_t kMaxLinks = 64;

[[nodiscard]] std::vector<std::uint8_t> ReadSeed(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
  std::vector<std::uint8_t> bytes(chars.size());
  for (std::size_t i = 0; i < chars.size(); ++i) {
    bytes.at(i) = static_cast<std::uint8_t>(chars.at(i));
  }
  return bytes;
}

[[nodiscard]] ProcessWidth WidthOf(const std::vector<std::uint8_t>& seed) {
  return (seed.front() & 1U) != 0 ? ProcessWidth::kWow64 : ProcessWidth::k64;
}

// A walk's end and its entry count.
struct WalkOutcome {
  LoaderWalkEnd end = LoaderWalkEnd::kComplete;
  std::size_t entries = 0;

  friend bool operator==(const WalkOutcome&, const WalkOutcome&) = default;
};

TEST(FuzzCorpusTest, ReplaysTheLoaderWalkCorpus) {
  const std::map<std::wstring, WalkOutcome> expected = {
      {L"complete_64.bin", {.end = LoaderWalkEnd::kComplete, .entries = 3}},
      {L"complete_wow64.bin", {.end = LoaderWalkEnd::kComplete, .entries = 2}},
      {L"empty_64.bin", {.end = LoaderWalkEnd::kComplete, .entries = 0}},
      {L"cycle_64.bin", {.end = LoaderWalkEnd::kCycle, .entries = 3}},
      {L"changed_64.bin", {.end = LoaderWalkEnd::kChanged, .entries = 2}},
      {L"truncated_64.bin", {.end = LoaderWalkEnd::kChanged, .entries = 0}},
  };
  std::size_t seeds = 0;
  for (const auto& entry : std::filesystem::directory_iterator(QI_LOADER_WALK_CORPUS)) {
    const std::vector<std::uint8_t> seed = ReadSeed(entry.path());
    ASSERT_FALSE(seed.empty()) << entry.path();
    EXPECT_EQ(fuzz::LoaderWalkOneInput(seed.data(), seed.size()), 0) << entry.path();
    const auto found = expected.find(entry.path().filename().wstring());
    ASSERT_NE(found, expected.end()) << "a seed without an expected outcome: " << entry.path();
    const ProcessWidth width = WidthOf(seed);
    const BufferRemoteMemory memory(kBase, std::as_bytes(std::span(seed).subspan(1)));
    const Result<layouts::LoaderList> list = layouts::ReadLoaderList(
        memory, kBase, layouts::FindRow(layouts::PebLoaderRows(), kBuild, width)->offsets, width,
        {.links = kMaxLinks});
    ASSERT_TRUE(list) << entry.path() << ": " << list.error().ToString();
    EXPECT_EQ((WalkOutcome{.end = list->end, .entries = list->entries.size()}), found->second)
        << entry.path();
    ++seeds;
  }
  EXPECT_EQ(seeds, expected.size());
}

TEST(FuzzCorpusTest, ReplaysTheProcessParamsCorpus) {
  // The current directory each seed decodes to.
  const std::map<std::wstring, std::wstring> expected = {
      {L"relative_64.bin", L"C:\\mock\\"},
      {L"relative_wow64.bin", L"C:\\mock\\"},
      {L"empty_normalized_64.bin", L""},
      {L"width_only.bin", L""},
  };
  std::size_t seeds = 0;
  for (const auto& entry : std::filesystem::directory_iterator(QI_PROCESS_PARAMS_CORPUS)) {
    const std::vector<std::uint8_t> seed = ReadSeed(entry.path());
    ASSERT_FALSE(seed.empty()) << entry.path();
    EXPECT_EQ(fuzz::ProcessParamsOneInput(seed.data(), seed.size()), 0) << entry.path();
    const auto found = expected.find(entry.path().filename().wstring());
    ASSERT_NE(found, expected.end()) << "a seed without an expected outcome: " << entry.path();
    ++seeds;
    const ProcessWidth width = WidthOf(seed);
    const layouts::ProcessParametersOffsets& offsets =
        layouts::FindRow(layouts::ProcessParametersRows(), kBuild, width)->offsets;
    const std::vector<std::uint64_t> block =
        fuzz::ParametersBlock(std::as_bytes(std::span(seed).subspan(1)), offsets, width);
    const Result<layouts::ProcessParameters> parameters = layouts::ReadProcessParametersAt(
        GetCurrentProcess(), std::bit_cast<std::uintptr_t>(block.data()), offsets, width);
    ASSERT_TRUE(parameters) << entry.path() << ": " << parameters.error().ToString();
    EXPECT_EQ(parameters->current_directory, found->second) << entry.path();
  }
  EXPECT_EQ(seeds, expected.size());
}

}  // namespace
}  // namespace qi::native
