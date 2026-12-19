// MappedNames: when a module row's path names another file than the mapped one, and which files it
// opens to find out.

#include "mapped_name.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <expected>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/paths/file_identity.h"
#include "qi/test_support/remote_spellings.h"

namespace qi::services::detail {
namespace {

constexpr const wchar_t* kNtPath = LR"(\Device\MockVolume\mapped.dll)";
constexpr const wchar_t* kMapped = LR"(C:\mock\mapped.dll)";
constexpr const wchar_t* kStated = LR"(C:\mock\stated.dll)";

class MappedNamesTest : public ::testing::Test {
 protected:
  // The file at `path`, as CreateFileW takes it.
  void Set(const std::wstring& path, std::uint64_t id) { files_.insert_or_assign(path, id); }
  [[nodiscard]] bool Differ(const std::wstring& shown, const std::wstring& nt_path = kNtPath,
                            const std::wstring& mapped = kMapped) {
    return names_.Differ({.shown = shown, .nt_path = nt_path, .mapped = mapped});
  }
  [[nodiscard]] const std::vector<std::wstring>& opened() const noexcept { return opened_; }

 private:
  std::map<std::wstring, std::uint64_t> files_;
  std::vector<std::wstring> opened_;
  MappedNames names_{
      [this](const std::wstring& path) -> Result<paths::FileIdentity> {
        opened_.push_back(path);
        const auto found = files_.find(path);
        if (found == files_.end()) {
          return std::unexpected(Error::Win32(2, L"mock open"));
        }
        return paths::FileIdentity{.volume_serial = found->second};
      },
      [](const std::wstring& path) -> Result<std::wstring> {
        // A UNC path, and Z: as a drive mapped to \\mockserver\share.
        if (path.starts_with(LR"(\\)")) {
          return LR"(\Device\Mup\)" + path.substr(2);
        }
        if (path.starts_with(LR"(Z:\)")) {
          return LR"(\Device\LanmanRedirector\;Z:0000000000012345\mockserver\share\)" +
                 path.substr(3);
        }
        return std::unexpected(Error::Win32(3, L"mock path"));
      },
      // MockVolume a volume of this computer, Mup the redirector.
      [](std::wstring_view path) { return path.starts_with(LR"(\Device\Mup\)"); }};
};

TEST_F(MappedNamesTest, OneFileUnderPathsThatDifferInCaseIsNotOpened) {
  EXPECT_FALSE(Differ(LR"(c:\MOCK\mapped.dll)"));
  EXPECT_FALSE(Differ(kNtPath));
  EXPECT_FALSE(Differ(L"")) << "no path shown";
  EXPECT_FALSE(Differ(kStated, L"", L"")) << "no mapped file";
  EXPECT_TRUE(opened().empty());
}

TEST_F(MappedNamesTest, TheFilesDecideForOtherPathsAndOnce) {
  Set(LR"(\\?\GLOBALROOT\Device\MockVolume\mapped.dll)", 1);
  Set(LR"(\\?\C:\mock\MAPPED~1.DLL)", 1);
  Set(LR"(\\?\C:\mock\stated.dll)", 2);
  EXPECT_FALSE(Differ(LR"(C:\mock\MAPPED~1.DLL)")) << "a short name of the same file";
  EXPECT_TRUE(Differ(kStated));
  EXPECT_TRUE(Differ(LR"(C:\mock\gone.dll)")) << "renamed since it was loaded";
  const std::size_t opens = opened().size();
  EXPECT_TRUE(Differ(kStated));
  EXPECT_EQ(opened().size(), opens);
}

// A process can state any path, so one that can lead to a server or a pipe must not make this
// program open it.
TEST_F(MappedNamesTest, NoPathThatCanLeadToAServerOrAPipeIsOpened) {
  for (const wchar_t* path : test_support::kRemoteSpellings) {
    EXPECT_TRUE(Differ(path)) << path;
  }
  EXPECT_TRUE(opened().empty());
}

// Two paths on shares are compared without opening either: server, share and path.
TEST_F(MappedNamesTest, OnSharesTheServerTheShareAndThePathDecide) {
  constexpr const wchar_t* kShared = LR"(\\mockserver\share\a.dll)";
  constexpr const wchar_t* kSharedNt = LR"(\Device\Mup\mockserver\share\a.dll)";
  EXPECT_FALSE(Differ(LR"(\\MOCKSERVER\Share\A.dll)", kSharedNt, kShared));
  EXPECT_FALSE(Differ(LR"(Z:\a.dll)", kSharedNt, kShared)) << "through a mapped drive";
  EXPECT_TRUE(Differ(LR"(C:\mock\a.dll)", kSharedNt, kShared)) << "the same file name, on a drive";
  EXPECT_TRUE(Differ(LR"(\\MOCKSERVER.mock\share\a.dll)", kSharedNt, kShared))
      << "another name of the server";
  EXPECT_TRUE(Differ(LR"(\\otherserver\share\a.dll)", kSharedNt, kShared));
  EXPECT_TRUE(Differ(LR"(\\mockserver\other\a.dll)", kSharedNt, kShared));
  EXPECT_TRUE(Differ(LR"(\\mockserver\share\x\a.dll)", kSharedNt, kShared));
  EXPECT_TRUE(opened().empty());
}

}  // namespace
}  // namespace qi::services::detail
