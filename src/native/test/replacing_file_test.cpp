// ReplacingFile: the target until the commit, what a commit that fails or is canceled leaves, the
// name of a file that cannot replace its target, and CheckReplaceable.

#include "qi/native/replacing_file.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "file_text.h"
#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

using test_support::HandleCountGuard;
using test_support::ScopedTempDir;

constexpr std::optional<std::int64_t> kUnchanged = 0;

// The target stays as it was until the commit, and a file that is not committed leaves nothing.
TEST(ReplacingFileTest, AFileWrittenInPartsReplacesAtItsCommitOnly) {
  const ScopedTempDir dir;
  const std::wstring path = (dir.path() / L"rows.csv").wstring();
  const HandleCountGuard guard;
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("old")));
  for (const bool commit : {false, true}) {
    {
      Result<ReplacingFile> file = ReplacingFile::Create(path);
      ASSERT_TRUE(file);
      EXPECT_TRUE(file->Write(Bytes("first ")));
      EXPECT_TRUE(file->Write(Bytes("second")));
      EXPECT_EQ(TextOf(ReadFileCapped(path, 100)), "old");
      if (commit) {
        EXPECT_TRUE(file->Commit());
      }
    }
    EXPECT_EQ(TextOf(ReadFileCapped(path, 100)), commit ? "first second" : "old");
    const Result<std::vector<DirectoryEntry>> entries = ListDirectory(dir.path().wstring());
    ASSERT_TRUE(entries);
    EXPECT_EQ(entries->size(), 1U);
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(ReplacingFileTest, ACommitThatFailsLeavesTheTargetAndNoTemporaryFile) {
  const ScopedTempDir dir;
  const std::wstring path = (dir.path() / L"rows.csv").wstring();
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("old")));
  const wil::unique_hfile reader(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  ASSERT_TRUE(reader);
  Result<ReplacingFile> file = ReplacingFile::Create(path);
  ASSERT_TRUE(file);
  EXPECT_TRUE(file->Write(Bytes("new")));
  EXPECT_FALSE(file->Commit());
  const Result<std::vector<DirectoryEntry>> entries = ListDirectory(dir.path().wstring());
  ASSERT_TRUE(entries);
  EXPECT_EQ(entries->size(), 1U);
}

// More than Write leaves unflushed, and a stop requested before the commit.
TEST(ReplacingFileTest, ACanceledCommitLeavesTheTargetAndNoTemporaryFile) {
  constexpr std::size_t kBytes = std::size_t{17} << 20;
  const ScopedTempDir dir;
  const std::wstring path = (dir.path() / L"rows.csv").wstring();
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("old")));
  Result<ReplacingFile> file = ReplacingFile::Create(path);
  ASSERT_TRUE(file);
  EXPECT_TRUE(file->Write(std::vector<std::byte>(kBytes)));
  std::stop_source stop;
  stop.request_stop();
  const Result<void> committed = file->Commit(stop.get_token());
  ASSERT_FALSE(committed);
  EXPECT_EQ(committed.error().code(), static_cast<std::uint32_t>(ERROR_CANCELLED));
  EXPECT_EQ(TextOf(ReadFileCapped(path, 100)), "old");
  const Result<std::vector<DirectoryEntry>> entries = ListDirectory(dir.path().wstring());
  ASSERT_TRUE(entries);
  EXPECT_EQ(entries->size(), 1U);
}

// The target is open in another program and the first free name is the third: the new file goes
// there, and the taken names keep theirs.
TEST(ReplacingFileTest, AFileThatCannotReplaceItsTargetTakesTheFirstFreeName) {
  const ScopedTempDir dir;
  const auto at = [&dir](const wchar_t* name) { return (dir.path() / name).wstring(); };
  const std::wstring path = at(L"rows.v1.csv");
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("old")));
  ASSERT_TRUE(WriteFileReplacing(at(L"rows.v1 (2).csv"), Bytes("taken")));
  const HandleCountGuard guard;
  {
    const wil::unique_hfile reader(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(reader);
    Result<ReplacingFile> file = ReplacingFile::Create(path);
    ASSERT_TRUE(file);
    EXPECT_TRUE(file->Write(Bytes("new")));
    const Result<std::wstring> kept = file->CommitOrKeep();
    ASSERT_TRUE(kept) << kept.error().ToString();
    EXPECT_EQ(*kept, at(L"rows.v1 (3).csv"));
  }
  EXPECT_EQ(TextOf(ReadFileCapped(at(L"rows.v1 (3).csv"), 100)), "new");
  EXPECT_EQ(TextOf(ReadFileCapped(at(L"rows.v1 (2).csv"), 100)), "taken");
  EXPECT_EQ(TextOf(ReadFileCapped(path, 100)), "old");
  Result<ReplacingFile> file = ReplacingFile::Create(path);
  ASSERT_TRUE(file);
  EXPECT_TRUE(file->Write(Bytes("newer")));
  EXPECT_EQ(file->CommitOrKeep().value_or(L""), path) << "the reader is closed";
  EXPECT_EQ(TextOf(ReadFileCapped(path, 100)), "newer");
  const Result<std::vector<DirectoryEntry>> entries = ListDirectory(dir.path().wstring());
  ASSERT_TRUE(entries);
  EXPECT_EQ(entries->size(), 3U);
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

// Every name is taken, and a stop requested before the commit: the file is deleted.
TEST(ReplacingFileTest, AFileThatFindsNoFreeNameOrIsCanceledLeavesNothing) {
  constexpr std::size_t kNames = 999;  // The target and (2) to (999).
  const ScopedTempDir dir;
  const std::filesystem::path path = dir.path() / L"rows.csv";
  for (std::size_t number = 1; number <= kNames; ++number) {
    ASSERT_TRUE(std::filesystem::create_directory(
        number == 1 ? path : dir.path() / std::format(L"rows ({}).csv", number)));
  }
  for (const bool canceled : {false, true}) {
    if (canceled) {
      ASSERT_TRUE(std::filesystem::remove(dir.path() / L"rows (2).csv"));
    }
    Result<ReplacingFile> file = ReplacingFile::Create(path.wstring());
    ASSERT_TRUE(file);
    EXPECT_TRUE(file->Write(Bytes("new")));
    std::stop_source stop;
    if (canceled) {
      stop.request_stop();
    }
    const Result<std::wstring> kept = file->CommitOrKeep(stop.get_token());
    ASSERT_FALSE(kept) << canceled;
    EXPECT_EQ(kept.error().code(), canceled ? DWORD{ERROR_CANCELLED} : DWORD{ERROR_ACCESS_DENIED});
    const Result<std::vector<DirectoryEntry>> entries = ListDirectory(dir.path().wstring());
    ASSERT_TRUE(entries);
    EXPECT_EQ(entries->size(), kNames - (canceled ? 1U : 0U));
  }
}

TEST(ReplacingFileTest, ATargetThatCannotBeReplacedIsFoundBeforeTheWrite) {
  const ScopedTempDir dir;
  const std::wstring path = (dir.path() / L"rows.csv").wstring();
  const auto code = [&path] {
    const Result<void> checked = CheckReplaceable(path);
    return checked ? DWORD{ERROR_SUCCESS} : checked.error().code();
  };
  const HandleCountGuard guard;
  EXPECT_EQ(code(), DWORD{ERROR_SUCCESS}) << "nothing is there";
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("old")));
  EXPECT_EQ(code(), DWORD{ERROR_SUCCESS});
  ASSERT_NE(SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_READONLY), FALSE);
  EXPECT_EQ(code(), DWORD{ERROR_FILE_READ_ONLY});
  ASSERT_NE(SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL), FALSE);
  {
    const wil::unique_hfile reader(CreateFileW(path.c_str(), GENERIC_READ,
                                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(reader);
    EXPECT_EQ(code(), DWORD{ERROR_SHARING_VIOLATION});
  }
  EXPECT_EQ(code(), DWORD{ERROR_SUCCESS});
  EXPECT_EQ(TextOf(ReadFileCapped(path, 100)), "old");
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

// The move fails beside a reader that shares delete access too, and the check tells it first.
TEST(ReplacingFileTest, TheCheckAndTheCommitAgreeOnATargetAnotherHandleReads) {
  const ScopedTempDir dir;
  const std::wstring path = (dir.path() / L"rows.csv").wstring();
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("old")));
  for (const DWORD sharing : {DWORD{FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE},
                              DWORD{FILE_SHARE_DELETE}, DWORD{FILE_SHARE_READ}}) {
    const wil::unique_hfile reader(CreateFileW(path.c_str(), GENERIC_READ, sharing, nullptr,
                                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(reader) << sharing;
    const Result<void> checked = CheckReplaceable(path);
    ASSERT_FALSE(checked) << sharing;
    EXPECT_EQ(checked.error().code(), static_cast<std::uint32_t>(ERROR_SHARING_VIOLATION));
    Result<ReplacingFile> file = ReplacingFile::Create(path);
    ASSERT_TRUE(file);
    EXPECT_TRUE(file->Write(Bytes("new")));
    EXPECT_FALSE(file->Commit()) << sharing;
  }
  EXPECT_TRUE(CheckReplaceable(path)) << "the readers are closed";
  EXPECT_EQ(TextOf(ReadFileCapped(path, 100)), "old");
}

}  // namespace
}  // namespace qi::native
