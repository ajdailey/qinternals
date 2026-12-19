// MappingsOf over made-up regions: a mapping of the file kept by its identity, other names and
// files left out, and no region on a share or a pipe opened.

#include "image_regions.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <expected>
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
  const std::vector<std::uint64_t> bases =
      MappingsOf(regions, L"a.dll", kFile, [&opened](const std::wstring& path) {
        opened.push_back(path);
        return Result<paths::FileIdentity>(path.contains(L"copy") ? kOther : kFile);
      });
  EXPECT_EQ(bases, std::vector<std::uint64_t>{kImage});
  EXPECT_EQ(opened, (std::vector<std::wstring>{
                        LR"(\\?\GLOBALROOT\Device\HarddiskVolume3\mock\a.dll)",
                        LR"(\\?\GLOBALROOT\Device\HarddiskVolume3\mock\copy\A.DLL)"}))
      << "another name, a share and a pipe are never opened";
}

}  // namespace
}  // namespace qi::enrich::detail
