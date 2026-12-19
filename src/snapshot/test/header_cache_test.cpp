// HeaderCache over a fake reader: one read per file, and no read of a file on a share unless the
// scope asks for it.

#include "header_cache.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/devices.h"
#include "qi/pe/pe_image.h"
#include "qi/snapshot/module_snapshot.h"
#include "qi/test_support/remote_spellings.h"
#include "qi/test_support/result_value.h"

namespace qi::snapshot::detail {
namespace {

class FakeReader final : public HeaderReader {
 public:
  [[nodiscard]] Result<pe::ImageHeaders> Read(const std::wstring& path) override {
    paths_.push_back(path);
    return pe::ImageHeaders();
  }
  [[nodiscard]] const std::vector<std::wstring>& paths() const noexcept { return paths_; }

 private:
  std::vector<std::wstring> paths_;
};

// The device of the Windows folder's volume, which OnShare counts as local.
[[nodiscard]] std::wstring SystemVolume() {
  const std::wstring windows =
      test_support::ValueOf(native::WindowsDirectory()).value_or(std::wstring(L"C:"));
  for (const native::DriveDevice& drive : native::QueryDriveDevices()) {
    if (drive.letter == windows.front()) {
      return drive.target;
    }
  }
  return {};
}

[[nodiscard]] ModuleRow RowAt(const std::wstring& nt_path) {
  ModuleRow row;
  row.nt_path = nt_path;
  return row;
}

TEST(HeaderCacheTest, AFileIsReadOncePerPathWithoutCase) {
  FakeReader reader;
  HeaderCache cache(reader, false);
  EXPECT_TRUE(cache.Get(RowAt(SystemVolume() + L"\\mock\\a.dll")));
  EXPECT_TRUE(cache.Get(RowAt(SystemVolume() + L"\\MOCK\\A.dll")));
  EXPECT_EQ(reader.paths().size(), 1U);
  ModuleRow view = RowAt(SystemVolume() + L"\\mock\\b.dat");
  view.kind = ModuleKind::kMapped;
  EXPECT_FALSE(cache.Get(view)) << "a data view has no headers";
  EXPECT_EQ(reader.paths().size(), 1U);
}

TEST(HeaderCacheTest, AFileOnAShareIsReadOnlyWhenAsked) {
  ModuleRow loaded;  // In a loader list alone.
  loaded.loader_path = L"\\\\mockserver\\share\\a.dll";
  const std::vector<ModuleRow> shares{
      RowAt(L"\\Device\\Mup\\mockserver\\share\\a.dll"),
      RowAt(L"\\device\\mup\\mockserver\\share\\b.dll"),
      RowAt(L"\\Device\\LanmanRedirector\\;Z:0\\mockserver\\share\\c.dll"),
      RowAt(L"\\??\\UNC\\mockserver\\share\\d.sys"), loaded};
  FakeReader reader;
  HeaderCache local(reader, false);
  for (const ModuleRow& row : shares) {
    EXPECT_FALSE(local.Get(row)) << row.nt_path;
  }
  EXPECT_TRUE(reader.paths().empty());
  EXPECT_FALSE(local.Get(RowAt(L"\\Device\\MupMock\\a.dll"))) << "a device of no volume";
  EXPECT_TRUE(local.Get(RowAt(L"\\SystemRoot\\system32\\mock.sys")));

  FakeReader all_reader;
  HeaderCache all(all_reader, true);
  for (const ModuleRow& row : shares) {
    EXPECT_EQ(all.Get(row).has_value(), !row.nt_path.empty()) << row.nt_path;
  }
  EXPECT_EQ(all_reader.paths().size(), shares.size() - 1);
}

// The process writes its loader list: no scope lets such a path lead to a server or a pipe.
TEST(HeaderCacheTest, AStatedPathIsReadOnALocalDriveAlone) {
  FakeReader reader;
  HeaderCache all(reader, true);
  for (const wchar_t* path : test_support::kRemoteSpellings) {
    ModuleRow row;
    row.loader_path = path;
    EXPECT_FALSE(all.Get(row)) << path;
  }
  EXPECT_TRUE(reader.paths().empty());
  // A device name with an extension, and a last dot, read as named.
  const std::wstring drive =
      test_support::ValueOf(native::WindowsDirectory()).value_or(std::wstring(L"C:")).substr(0, 2);
  for (const wchar_t* name : {L"CON.dll", L"COM1.dll", L"a.dll."}) {
    ModuleRow row;
    row.loader_path = drive + L"\\mock\\" + name;
    static_cast<void>(all.Get(row));
    ASSERT_FALSE(reader.paths().empty());
    EXPECT_EQ(reader.paths().back(), LR"(\\?\)" + row.loader_path);
  }
}

}  // namespace
}  // namespace qi::snapshot::detail
