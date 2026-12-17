// ReadSignature in cache-only mode, which makes no network request: an unsigned file, a signature
// in a catalog and one in the file, and a changed copy of each. The online test is in
// signatures_online_test.cpp.

#include "qi/native/signatures.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <ios>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include "pe_builder.h"
#include "qi/native/open_file.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/result_value.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "signature_fixtures.h"

namespace qi::native {
namespace {

using test::CatalogSignedFile;
using test::EmbeddedSignedFile;
using test::ReadWhole;
using test::WriteWhole;
using test_support::ScopedTempDir;

// The facts of the file at `path`; a failure is a test failure with its error.
[[nodiscard]] SignatureFacts FactsOf(const std::filesystem::path& path) {
  const Result<OpenFile> file = OpenFile::Open(path.wstring());
  if (!file) {
    ADD_FAILURE() << file.error().ToString();
    return {};
  }
  return test_support::ValueOf(
             ReadSignature(*file, RevocationMode::kCacheOnly, SignatureData::kNone))
      .value_or(SignatureFacts{});
}

// The NT path of `path` under \\?\GLOBALROOT, the form a module's file is opened by.
[[nodiscard]] std::wstring GlobalRootPath(const std::filesystem::path& path) {
  const wil::unique_hfile file(CreateFileW(path.c_str(), 0, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                           FILE_ATTRIBUTE_NORMAL, nullptr));
  constexpr DWORD kRoom = 1024;
  std::wstring name(kRoom, L'\0');
  const DWORD size = GetFinalPathNameByHandleW(file.get(), name.data(), kRoom,
                                               FILE_NAME_NORMALIZED | VOLUME_NAME_NT);
  EXPECT_TRUE(size > 0 && size < kRoom) << GetLastError();
  name.resize(size < kRoom ? size : 0);
  return LR"(\\?\GLOBALROOT)" + name;
}

TEST(SignaturesTest, AFileWithoutASignatureNamesNoSigner) {
  const ScopedTempDir dir;
  const std::filesystem::path image = dir.path() / L"mock.exe";
  WriteWhole(image, pe::testing::BuildImage(pe::testing::MockImageSpec()));
  const std::filesystem::path text = dir.path() / L"mock.dat";
  WriteWhole(text, std::vector<std::byte>(4, std::byte{'a'}));
  for (const std::filesystem::path& path : {image, text}) {
    const SignatureFacts facts = FactsOf(path);
    EXPECT_TRUE(facts.code == kTrustNoSignature || facts.code == kTrustUnknownFileType)
        << path << " 0x" << std::hex << facts.code;
    EXPECT_FALSE(facts.has_signer) << path;
    EXPECT_FALSE(facts.catalog) << path;
    EXPECT_TRUE(facts.signer.empty()) << path;
  }
}

TEST(SignaturesTest, ASystemFileIsSignedInACatalog) {
  const SignatureFacts facts = FactsOf(CatalogSignedFile());
  EXPECT_EQ(facts.code, 0U);
  EXPECT_TRUE(facts.catalog);
  EXPECT_TRUE(facts.has_signer);
  EXPECT_EQ(facts.signer, L"Microsoft Windows");
}

TEST(SignaturesTest, AnNtPathGivesTheSameSignature) {
  for (const std::filesystem::path& path : {CatalogSignedFile(), EmbeddedSignedFile()}) {
    const std::wstring nt_path = GlobalRootPath(path);
    const SignatureFacts facts = FactsOf(nt_path);
    const SignatureFacts expected = FactsOf(path);
    EXPECT_EQ(facts.code, expected.code) << nt_path;
    EXPECT_EQ(facts.signer, expected.signer) << nt_path;
    EXPECT_EQ(facts.catalog, expected.catalog) << nt_path;
  }
}

TEST(SignaturesTest, AChangedCopyOfASystemFileIsInNoCatalog) {
  const ScopedTempDir dir;
  std::vector<std::byte> bytes = ReadWhole(CatalogSignedFile());
  ASSERT_FALSE(bytes.empty());
  const std::filesystem::path same = dir.path() / L"same.exe";
  WriteWhole(same, bytes);
  EXPECT_TRUE(FactsOf(same).catalog) << "the content counts, not the path";
  bytes.back() ^= std::byte{1};
  const std::filesystem::path changed = dir.path() / L"changed.exe";
  WriteWhole(changed, bytes);
  const SignatureFacts facts = FactsOf(changed);
  EXPECT_EQ(facts.code, kTrustNoSignature);
  EXPECT_FALSE(facts.has_signer);
  EXPECT_FALSE(facts.catalog);
}

TEST(SignaturesTest, AnEmbeddedSignatureIsReadFromTheFile) {
  const SignatureFacts facts = FactsOf(EmbeddedSignedFile());
  EXPECT_EQ(facts.code, 0U);
  EXPECT_FALSE(facts.catalog);
  EXPECT_TRUE(facts.has_signer);
  EXPECT_TRUE(facts.signer.starts_with(L"Microsoft ")) << facts.signer;
  // A status that is not known shows as such in the chain, whatever the code says.
  EXPECT_EQ(facts.revocation_known,
            (facts.chain_errors & (kChainRevocationUnknown | kChainRevocationOffline)) == 0);
}

TEST(SignaturesTest, AChangedByteOfTheContentIsABadDigest) {
  const ScopedTempDir dir;
  std::vector<std::byte> bytes = ReadWhole(EmbeddedSignedFile());
  ASSERT_FALSE(bytes.empty());
  bytes.at(bytes.size() / 2) ^= std::byte{1};
  const std::filesystem::path changed = dir.path() / L"changed.dll";
  WriteWhole(changed, bytes);
  EXPECT_EQ(FactsOf(changed).code, kTrustBadDigest);
}

// The signature has the code of no signature, and only the signer tells it apart.
TEST(SignaturesTest, AChangedSignatureValueStillNamesItsSigner) {
  const ScopedTempDir dir;
  std::vector<std::byte> bytes = ReadWhole(EmbeddedSignedFile());
  const std::vector<std::byte> value = test::SignatureValue(EmbeddedSignedFile());
  ASSERT_FALSE(value.empty());
  const auto found = std::ranges::search(bytes, value);
  ASSERT_FALSE(found.empty());
  found.front() ^= std::byte{1};
  const std::filesystem::path changed = dir.path() / L"damaged.dll";
  WriteWhole(changed, bytes);
  const SignatureFacts facts = FactsOf(changed);
  EXPECT_EQ(facts.code, kTrustNoSignature);
  EXPECT_EQ(facts.last_error, kTrustNoSignature);
  EXPECT_TRUE(facts.has_signer);
  EXPECT_FALSE(facts.catalog);
}

// Windows opens handles for its own caches on the first checks and keeps them.
TEST(SignaturesTest, AChecksHandlesAreClosed) {
  const auto check_all = [] {
    static_cast<void>(FactsOf(CatalogSignedFile()));
    static_cast<void>(FactsOf(EmbeddedSignedFile()));
  };
  constexpr int kWarmUps = 3;
  for (int i = 0; i < kWarmUps; ++i) {
    check_all();
  }
  const test_support::HandleCountGuard guard;
  constexpr int kChecks = 5;
  for (int i = 0; i < kChecks; ++i) {
    check_all();
  }
  EXPECT_EQ(guard.Delta(), std::optional<std::int64_t>(0));
}

// The handle that is open serves every read: another file under the name is not seen.
TEST(OpenFileTest, AReplacedFileIsReadAsItWasOpened) {
  const ScopedTempDir dir;
  const std::filesystem::path path = dir.path() / L"mock.bin";
  const std::filesystem::path other = dir.path() / L"other.bin";
  WriteWhole(path, std::vector<std::byte>(4, std::byte{1}));
  WriteWhole(other, std::vector<std::byte>(2, std::byte{2}));
  const Result<OpenFile> file = OpenFile::Open(path.wstring());
  ASSERT_TRUE(file) << file.error().ToString();
  const FileIdentityFields before =
      test_support::ValueOf(file->Identity()).value_or(FileIdentityFields{});
  EXPECT_EQ(before.size, 4U);
  std::filesystem::rename(path, dir.path() / L"aside.bin");
  std::filesystem::rename(other, path);
  EXPECT_EQ(test_support::ValueOf(file->Read({.offset = 1, .count = 4})),
            std::vector<std::byte>(3, std::byte{1}));
  EXPECT_EQ(test_support::ValueOf(file->Identity()).value_or(FileIdentityFields{}).file_id,
            before.file_id);
}

// Others keep writing to a file that is open here, and a second identity shows it.
TEST(OpenFileTest, AWriteMeanwhileChangesTheIdentity) {
  const ScopedTempDir dir;
  const std::filesystem::path path = dir.path() / L"mock.bin";
  WriteWhole(path, std::vector<std::byte>(4, std::byte{1}));
  const Result<OpenFile> file = OpenFile::Open(path.wstring());
  ASSERT_TRUE(file) << file.error().ToString();
  WriteWhole(path, std::vector<std::byte>(3, std::byte{1}));
  EXPECT_EQ(test_support::ValueOf(file->Identity()).value_or(FileIdentityFields{}).size, 3U);
}

// The same size written, and the last write time set back after it. Windows documents the last
// write time as complete only once the writer closes its handle, so the test prints what holds
// before.
TEST(OpenFileTest, AWriteOfTheSameSizeChangesTheIdentityOnceTheWriterCloses) {
  const ScopedTempDir dir;
  const std::filesystem::path path = dir.path() / L"mock.bin";
  WriteWhole(path, std::vector<std::byte>(4, std::byte{1}));
  const Result<OpenFile> file = OpenFile::Open(path.wstring());
  ASSERT_TRUE(file) << file.error().ToString();
  const auto identity = [&file] {
    return test_support::ValueOf(file->Identity()).value_or(FileIdentityFields{});
  };
  const FileIdentityFields before = identity();
  // Past the resolution of the system time a file system stamps.
  constexpr DWORD kClockStepMs = 50;
  Sleep(kClockStepMs);
  {
    const wil::unique_hfile writer(CreateFileW(path.c_str(), GENERIC_WRITE,
                                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(writer) << GetLastError();
    DWORD written = 0;
    ASSERT_NE(WriteFile(writer.get(), "mock", 4, &written, nullptr), FALSE) << GetLastError();
    const auto print = [](const char* write, const FileIdentityFields& then,
                          const FileIdentityFields& now) {
      std::cout << "writer open, " << write << " write: last write "
                << (now.last_write != then.last_write ? "" : "not ") << "moved, change time "
                << (now.change_time != then.change_time ? "" : "not ") << "moved\n";
    };
    const FileIdentityFields first = identity();
    EXPECT_EQ(first.size, before.size);
    print("first", before, first);
    Sleep(kClockStepMs);
    ASSERT_NE(SetFilePointerEx(writer.get(), LARGE_INTEGER{}, nullptr, FILE_BEGIN), FALSE);
    ASSERT_NE(WriteFile(writer.get(), "mick", 4, &written, nullptr), FALSE) << GetLastError();
    print("second", first, identity());
  }
  EXPECT_EQ(test_support::ValueOf(file->Read({.offset = 0, .count = 1})),
            std::vector<std::byte>(1, std::byte{'m'}));
  const FileIdentityFields closed = identity();
  EXPECT_NE(closed.last_write, before.last_write);
  EXPECT_NE(closed.change_time, before.change_time);
  {
    const wil::unique_hfile setter(CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES,
                                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(setter) << GetLastError();
    const auto back = std::bit_cast<FILETIME>(before.last_write);
    ASSERT_NE(SetFileTime(setter.get(), nullptr, nullptr, &back), FALSE) << GetLastError();
  }
  const FileIdentityFields set_back = identity();
  EXPECT_EQ(set_back.last_write, before.last_write);
  EXPECT_EQ(set_back.size, before.size);
  EXPECT_NE(set_back.change_time, before.change_time);
}

TEST(OpenFileTest, AMissingFileAndAFolderFail) {
  const ScopedTempDir dir;
  EXPECT_FALSE(OpenFile::Open((dir.path() / L"missing").wstring()));
  EXPECT_FALSE(OpenFile::Open(dir.path().wstring()));
}

}  // namespace
}  // namespace qi::native
