// HeaderCache over a fake reader: one read per file, and no read of a file on a share unless the
// scope asks for it.

#include "header_cache.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/pe/pe_image.h"
#include "qi/snapshot/module_snapshot.h"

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

[[nodiscard]] ModuleRow RowAt(const std::wstring& nt_path) {
  ModuleRow row;
  row.nt_path = nt_path;
  return row;
}

TEST(HeaderCacheTest, AFileIsReadOncePerPathWithoutCase) {
  FakeReader reader;
  HeaderCache cache(reader, false);
  EXPECT_TRUE(cache.Get(RowAt(L"\\Device\\HarddiskVolume3\\mock\\a.dll")));
  EXPECT_TRUE(cache.Get(RowAt(L"\\Device\\HarddiskVolume3\\MOCK\\A.dll")));
  EXPECT_EQ(reader.paths().size(), 1U);
  ModuleRow view = RowAt(L"\\Device\\HarddiskVolume3\\mock\\b.dat");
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
  EXPECT_TRUE(local.Get(RowAt(L"\\Device\\MupMock\\a.dll"))) << "another device";
  EXPECT_TRUE(local.Get(RowAt(L"\\SystemRoot\\system32\\mock.sys")));

  FakeReader all_reader;
  HeaderCache all(all_reader, true);
  for (const ModuleRow& row : shares) {
    EXPECT_TRUE(all.Get(row)) << row.nt_path;
  }
  EXPECT_EQ(all_reader.paths().size(), shares.size());
}

}  // namespace
}  // namespace qi::snapshot::detail
