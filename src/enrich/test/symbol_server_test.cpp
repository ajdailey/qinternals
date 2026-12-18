// The symbol server's rules: the URLs and cache folders Options > Symbols accepts, the key and the
// PDB names the cache and the server use, and the request URL.

#include "qi/enrich/symbol_server.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

#include "debug_builder.h"
#include "qi/pe/debug_info.h"

namespace qi::enrich {
namespace {

using pe::testing::kMockPdbAge;
using pe::testing::kMockPdbGuid;

TEST(SymbolServerTest, AcceptsAnHttpsServerOrNone) {
  for (const std::wstring_view url : std::initializer_list<std::wstring_view>{
           L"", kMicrosoftSymbolServer, L"HTTPS://symbols.example.test/",
           L"https://mock-host:8443/a/b"}) {
    EXPECT_EQ(CheckServerUrl(url), std::nullopt) << std::wstring(url);
  }
}

TEST(SymbolServerTest, RefusesEachUrlProblem) {
  struct UrlCase {
    std::wstring_view url;
    ServerUrlProblem problem;
  };
  const std::array kCases{
      UrlCase{.url = L"http://mock-host/symbols", .problem = ServerUrlProblem::kNotHttps},
      UrlCase{.url = L"ftp://mock-host/symbols", .problem = ServerUrlProblem::kNotHttps},
      UrlCase{.url = L"mock-host/symbols", .problem = ServerUrlProblem::kNotHttps},
      UrlCase{.url = L"https://", .problem = ServerUrlProblem::kNoHost},
      UrlCase{.url = L"https:///symbols", .problem = ServerUrlProblem::kNoHost},
      UrlCase{.url = L"https://:443/symbols", .problem = ServerUrlProblem::kNoHost},
      UrlCase{.url = L"https://user:pass@mock-host/symbols",
              .problem = ServerUrlProblem::kCredentials},
      UrlCase{.url = L"https://mock-host/symbols?key=1", .problem = ServerUrlProblem::kQuery},
      UrlCase{.url = L"https://mock-host/symbols#part", .problem = ServerUrlProblem::kFragment},
      UrlCase{.url = L"https://mock host/symbols", .problem = ServerUrlProblem::kCharacter},
      UrlCase{.url = L"https://mock-host\\symbols", .problem = ServerUrlProblem::kCharacter},
      UrlCase{.url = L"https://mock-host/sym\tbols", .problem = ServerUrlProblem::kCharacter},
  };
  for (const auto& entry : kCases) {
    EXPECT_EQ(CheckServerUrl(entry.url), std::optional(entry.problem)) << std::wstring(entry.url);
  }
}

TEST(SymbolServerTest, AcceptsAFullDrivePathWithoutASemicolon) {
  EXPECT_EQ(CheckCacheFolder(L"C:\\Users\\mock\\Symbols"), std::nullopt);
  EXPECT_EQ(CheckCacheFolder(L"d:\\"), std::nullopt);
  for (const std::wstring_view folder : std::initializer_list<std::wstring_view>{
           L"", L"Symbols", L"C:Symbols", L"\\\\mock-host\\share", L"\\\\?\\C:\\Symbols",
           L"/home/mock"}) {
    EXPECT_EQ(CheckCacheFolder(folder), std::optional(CacheFolderProblem::kNotLocalPath))
        << std::wstring(folder);
  }
  EXPECT_EQ(CheckCacheFolder(L"C:\\a;b"), std::optional(CacheFolderProblem::kCharacter));
  EXPECT_EQ(CheckCacheFolder(L"C:\\a\nb"), std::optional(CacheFolderProblem::kCharacter));
}

TEST(SymbolServerTest, TheKeyIsTheGuidAsTextAndTheAgeInHex) {
  constexpr std::uint32_t kAge = 0x1A;
  EXPECT_EQ(KeyText({.guid = kMockPdbGuid, .age = kMockPdbAge, .name = "mock.pdb"}),
            L"76543210BA98FEDC0123456789ABCDEF3");
  EXPECT_EQ(KeyText({.guid = kMockPdbGuid, .age = kAge, .name = "mock.pdb"}),
            L"76543210BA98FEDC0123456789ABCDEF1A");
}

TEST(SymbolServerTest, APlainFileNameCannotLeaveItsFolderOrItsUrlSegment) {
  for (const std::wstring_view name :
       std::initializer_list<std::wstring_view>{L"ntdll.pdb", L"mock file.pdb", L"a.b.c"}) {
    EXPECT_TRUE(IsPlainFileName(name)) << std::wstring(name);
  }
  const std::wstring long_name(256, L'a');
  for (const std::wstring_view name :
       {std::wstring_view(L""), std::wstring_view(L"."), std::wstring_view(L".."),
        std::wstring_view(L"..\\mock.pdb"), std::wstring_view(L"dir/mock.pdb"),
        std::wstring_view(L"C:mock.pdb"), std::wstring_view(L"mock;.pdb"),
        std::wstring_view(L"mock#.pdb"), std::wstring_view(L"mock%2e.pdb"),
        std::wstring_view(L"mock.pdb."), std::wstring_view(L"mock.pdb "),
        std::wstring_view(L"mock\x01.pdb"), std::wstring_view(long_name)}) {
    EXPECT_FALSE(IsPlainFileName(name)) << std::wstring(name);
  }
}

TEST(SymbolServerTest, AReservedDeviceNameIsRefusedWithOrWithoutAnExtension) {
  for (const std::wstring_view name : std::initializer_list<std::wstring_view>{
           L"CON", L"nul.pdb", L"COM1.pdb", L"lpt9", L"AUX.x", L"Prn.a.b", L"com\u00B9.pdb",
           L"CON .pdb", L"conout$", L"CONIN$.pdb", L"lpt0.pdb"}) {
    EXPECT_FALSE(IsPlainFileName(name)) << std::wstring(name);
  }
  for (const std::wstring_view name : std::initializer_list<std::wstring_view>{
           L"console.pdb", L"COM10.pdb", L"comx.pdb", L"nul_.pdb", L"lpt.pdb"}) {
    EXPECT_TRUE(IsPlainFileName(name)) << std::wstring(name);
  }
}

TEST(SymbolServerTest, TheHostIsWhatFollowsTheSchemeUpToThePath) {
  EXPECT_EQ(HostOf(kMicrosoftSymbolServer), L"msdl.microsoft.com");
  EXPECT_EQ(HostOf(L"https://mock-host:8443"), L"mock-host:8443");
}

TEST(SymbolServerTest, TheUrlNamesThePdbTwiceAroundItsKey) {
  const PdbKey pdb{.name = L"mock.pdb", .key = L"ABC1", .reference = {}};
  EXPECT_EQ(PdbUrl(L"https://mock-host/symbols/", pdb),
            L"https://mock-host/symbols/mock.pdb/ABC1/mock.pdb");
  EXPECT_EQ(PdbUrl(L"https://mock-host", pdb), L"https://mock-host/mock.pdb/ABC1/mock.pdb");
}

}  // namespace
}  // namespace qi::enrich
