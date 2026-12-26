// MappingsOf over made-up regions: a mapping of the file kept by its identity, other names and
// files left out, no region on a share or a pipe opened, the limit on their bytes and the stop.

#include "image_regions.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <stop_token>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/paths/file_identity.h"
#include "qi/test_support/remote_spellings.h"

namespace qi::enrich::detail {
namespace {

constexpr paths::FileIdentity kFile{.volume_serial = 1};
constexpr paths::FileIdentity kOther{.volume_serial = 2};

TEST(MappingsOfTest, OnlyAMappingOfTheFileIsKeptAndNoShareIsOpened) {
  constexpr std::uint64_t kImage = 0x10000;
  constexpr std::uint64_t kCopy = 0x20000;
  constexpr std::uint64_t kElse = 0x30000;
  std::vector<ImageRegion> regions{
      {.base = kImage, .nt_name = LR"(\Device\HarddiskVolume3\mock\a.dll)"},
      {.base = kCopy, .nt_name = LR"(\Device\HarddiskVolume3\mock\copy\A.DLL)"},
      {.base = kElse, .nt_name = LR"(\Device\HarddiskVolume3\mock\b.dll)"}};
  std::uint64_t remote = kElse;
  for (const wchar_t* path : test_support::kRemoteSpellings) {
    regions.push_back({.base = ++remote, .nt_name = path});
  }
  regions.push_back({.base = ++remote, .nt_name = LR"(\Device\Mup\mockserver\share\a.dll)"});
  std::vector<std::wstring> opened;
  const FileMappings mappings =
      MappingsOf(regions, L"a.dll", kFile,
                 [&opened](const std::wstring& path) {
                   opened.push_back(path);
                   return Result<paths::FileIdentity>(path.contains(L"copy") ? kOther : kFile);
                 },
                 {});
  EXPECT_EQ(mappings.bases, std::vector<std::uint64_t>{kImage});
  EXPECT_EQ(mappings.left_out, std::nullopt);
  EXPECT_EQ(opened, (std::vector<std::wstring>{
                        LR"(\\?\GLOBALROOT\Device\HarddiskVolume3\mock\a.dll)",
                        LR"(\\?\GLOBALROOT\Device\HarddiskVolume3\mock\copy\A.DLL)"}))
      << "another name, a share and a pipe are never opened";
}

struct Mappings {
  std::size_t count = 0;
  std::uint64_t size = 1;  // Of each, in bytes.
};

[[nodiscard]] std::vector<ImageRegion> Mapped(Mappings of_file) {
  std::vector<ImageRegion> regions;
  regions.reserve(of_file.count);
  for (std::size_t i = 0; i < of_file.count; ++i) {
    regions.push_back(
        {.base = i, .size = of_file.size, .nt_name = LR"(\Device\HarddiskVolume3\mock\a.dll)"});
  }
  return regions;
}

// Past the limit on their bytes the mappings are left out and named so, and one path is opened
// once. A mapping counts for 1 MiB at least; the first is taken whatever its size.
TEST(MappingsOfTest, MappingsPastTheLimitAreLeftOutAndSaid) {
  constexpr std::size_t kMostSmall = kMostMappedBytes / kLeastMappedBytes;
  constexpr std::uint64_t kQuarter = kMostMappedBytes / 4;
  int opened = 0;
  const auto mappings_of = [&opened](const std::vector<ImageRegion>& regions) {
    return MappingsOf(regions, L"a.dll", kFile,
                      [&opened](const std::wstring& /*path*/) {
                        ++opened;
                        return Result<paths::FileIdentity>(kFile);
                      },
                      {});
  };
  const FileMappings all = mappings_of(Mapped({.count = kMostSmall}));
  EXPECT_EQ(all.bases.size(), kMostSmall);
  EXPECT_EQ(all.left_out, std::nullopt);
  EXPECT_EQ(opened, 1);
  const FileMappings some = mappings_of(Mapped({.count = kMostSmall + 1}));
  EXPECT_EQ(some.bases.size(), kMostSmall);
  const std::wstring said = some.left_out ? some.left_out->ToString() : std::wstring();
  EXPECT_TRUE(said.contains(L"not every mapping")) << said;

  EXPECT_EQ(mappings_of(Mapped({.count = 4, .size = kQuarter})).left_out, std::nullopt);
  EXPECT_EQ(mappings_of(Mapped({.count = 4 + 1, .size = kQuarter})).bases.size(), 4U);
  const FileMappings huge = mappings_of(Mapped({.count = 2, .size = 2 * kMostMappedBytes}));
  EXPECT_EQ(huge.bases.size(), 1U);
  EXPECT_NE(huge.left_out, std::nullopt);
}

TEST(MappingsOfTest, NothingIsOpenedAfterAStop) {
  constexpr std::uint32_t kErrorCancelled = 1223;
  std::vector<ImageRegion> regions = Mapped({.count = 1});
  regions.push_back({.base = 1, .nt_name = LR"(\Device\HarddiskVolume3\mock\copy\a.dll)"});
  std::stop_source stop;
  int opened = 0;
  const FileMappings mappings = MappingsOf(
      regions, L"a.dll", kFile,
      [&](const std::wstring& /*path*/) {
        ++opened;
        stop.request_stop();
        return Result<paths::FileIdentity>(kFile);
      },
      stop.get_token());
  EXPECT_EQ(opened, 1);
  EXPECT_EQ(mappings.left_out ? mappings.left_out->code() : 0U, kErrorCancelled);
}

}  // namespace
}  // namespace qi::enrich::detail
