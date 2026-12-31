// ReplacingFile: the target until the commit, what a commit that fails or is canceled leaves, the
// name of a file that cannot replace its target, and CheckTarget.

#include "qi/native/replacing_file.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "file_text.h"
#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "replace_tries.h"

namespace qi::native {
namespace {

using test_support::HandleCountGuard;
using test_support::RecordingLogSink;
using test_support::ScopedTempDir;

constexpr std::optional<std::int64_t> kUnchanged = 0;

// Whether a file written now could replace `path`.
[[nodiscard]] Result<void> Check(const std::wstring& path) {
  return ReplacingFile::Create(path).and_then(
      [](const ReplacingFile& file) { return file.CheckTarget(); });
}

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

// The volume's space, for a path as given, for one longer than MAX_PATH and in a held folder.
TEST(ReplacingFileTest, TheSpaceIsThatOfTheFilesVolume) {
  const ScopedTempDir dir;
  ULARGE_INTEGER total{};
  ASSERT_NE(GetDiskFreeSpaceExW(dir.path().c_str(), nullptr, &total, nullptr), FALSE);
  std::filesystem::path deep = dir.path();
  constexpr std::size_t kPartLength = 100;
  for (int i = 0; i < 3; ++i) {
    deep /= std::wstring(kPartLength, L'd');
    ASSERT_TRUE(CreateDirectoryW((LR"(\\?\)" + deep.wstring()).c_str(), nullptr));
  }
  for (const std::wstring& folder : {dir.path().wstring(), LR"(\\?\)" + deep.wstring()}) {
    const Result<ReplacingFile> file = ReplacingFile::Create(folder + L"\\rows.csv");
    ASSERT_TRUE(file) << file.error().ToString();
    const Result<VolumeSpace> space = file->Space();
    ASSERT_TRUE(space) << space.error().ToString();
    EXPECT_EQ(space->total, total.QuadPart);
    EXPECT_GT(space->free, 0U);
    EXPECT_LE(space->free, space->total);
  }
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
    const Result<PlacedFile> kept = file->CommitOrKeep();
    ASSERT_TRUE(kept) << kept.error().ToString();
    EXPECT_EQ(*kept, PlacedFile{.path = at(L"rows.v1 (3).csv")});
  }
  EXPECT_EQ(TextOf(ReadFileCapped(at(L"rows.v1 (3).csv"), 100)), "new");
  EXPECT_EQ(TextOf(ReadFileCapped(at(L"rows.v1 (2).csv"), 100)), "taken");
  EXPECT_EQ(TextOf(ReadFileCapped(path, 100)), "old");
  Result<ReplacingFile> file = ReplacingFile::Create(path);
  ASSERT_TRUE(file);
  EXPECT_TRUE(file->Write(Bytes("newer")));
  EXPECT_EQ(file->CommitOrKeep().value_or(PlacedFile{}), PlacedFile{.path = path})
      << "the reader is closed";
  EXPECT_EQ(TextOf(ReadFileCapped(path, 100)), "newer");
  const Result<std::vector<DirectoryEntry>> entries = ListDirectory(dir.path().wstring());
  ASSERT_TRUE(entries);
  EXPECT_EQ(entries->size(), 3U);
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

// MoveOrKeep tells the file in use by these errors: a source held without delete sharing is a
// sharing violation, whatever is at the target; a target that is open is found by a move that
// replaces nothing, and refused as access denied by one that replaces.
TEST(ReplacingFileTest, TheMovesErrorsTellWhichFileIsInUse) {
  const ScopedTempDir dir;
  const std::wstring from = (dir.path() / L"new.tmp").wstring();
  const std::wstring to = (dir.path() / L"rows.csv").wstring();
  ASSERT_TRUE(WriteFileReplacing(from, Bytes("new")));
  const auto move = [&from, &to](DWORD flags) {
    return MoveFileExW(from.c_str(), to.c_str(), flags) != FALSE ? DWORD{ERROR_SUCCESS}
                                                                 : GetLastError();
  };
  const auto open = [](const std::wstring& path) {
    return wil::unique_hfile(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  };
  for (const bool target : {false, true}) {
    if (target) {
      ASSERT_TRUE(WriteFileReplacing(to, Bytes("old")));
    }
    const wil::unique_hfile holder = open(from);
    ASSERT_TRUE(holder);
    EXPECT_EQ(move(0), DWORD{ERROR_SHARING_VIOLATION}) << target;
    EXPECT_EQ(move(MOVEFILE_REPLACE_EXISTING), DWORD{ERROR_SHARING_VIOLATION}) << target;
  }
  const wil::unique_hfile reader = open(to);
  ASSERT_TRUE(reader);
  EXPECT_EQ(move(0), DWORD{ERROR_ALREADY_EXISTS});
  EXPECT_EQ(move(MOVEFILE_REPLACE_EXISTING), DWORD{ERROR_ACCESS_DENIED});
}

// MoveOrKeep's moves over a finished file a scanner has open, which it closes after a few pauses or
// not at all. No pause takes time.
TEST(ReplacingFileTest, AFinishedFileInUseTakesItsNameOnceClosedOrStaysWhole) {
  constexpr int kClosedAfter = 20;
  const ScopedTempDir dir;
  const std::wstring from = (dir.path() / L"rows.csv.7.tmp").wstring();
  const std::wstring to = (dir.path() / L"rows.csv").wstring();
  ASSERT_TRUE(WriteFileReplacing(to, Bytes("old")));
  for (const bool closes : {false, true}) {
    ASSERT_TRUE(WriteFileReplacing(from, Bytes("new")));
    wil::unique_hfile scanner(CreateFileW(from.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(scanner);
    const FinishedFile file{
        .temporary = from,
        .move = [&from](const std::wstring& name, bool replace) -> std::uint32_t {
          const DWORD flags = replace ? DWORD{MOVEFILE_REPLACE_EXISTING} : DWORD{0};
          return MoveFileExW(from.c_str(), name.c_str(), flags) != FALSE ? DWORD{ERROR_SUCCESS}
                                                                         : GetLastError();
        }};
    int pauses = 0;
    const Result<PlacedFile> put = MoveOrKeep(
        file, to, {},
        {.now = [&pauses] { return std::chrono::steady_clock::time_point(pauses * kRetryPause); },
         .pause =
             [&pauses, &scanner, closes] {
               if (++pauses == kClosedAfter && closes) {
                 scanner.reset();
               }
             }});
    ASSERT_TRUE(put) << put.error().ToString();
    EXPECT_EQ(*put, (PlacedFile{.path = closes ? to : from, .held = !closes}));
    scanner.reset();
    EXPECT_EQ(TextOf(ReadFileCapped(put->path, 100)), "new");
    EXPECT_EQ(TextOf(ReadFileCapped(to, 100)), closes ? "new" : "old");
  }
}

// Windows does not delete a read-only file.
TEST(ReplacingFileTest, ATemporaryFileThatCannotBeDeletedIsLogged) {
  const ScopedTempDir dir;
  const std::wstring path = (dir.path() / L"rows.csv").wstring();
  RecordingLogSink log;
  {
    const Result<ReplacingFile> deleted = ReplacingFile::Create(path, {.log = &log});
    ASSERT_TRUE(deleted);
  }
  EXPECT_TRUE(log.Lines().empty());
  std::wstring temporary;
  {
    const Result<ReplacingFile> file = ReplacingFile::Create(path, {.log = &log});
    ASSERT_TRUE(file);
    const Result<std::vector<DirectoryEntry>> entries = ListDirectory(dir.path().wstring());
    ASSERT_TRUE(entries);
    ASSERT_EQ(entries->size(), 1U);
    temporary = (dir.path() / entries->front().name).wstring();
    ASSERT_NE(SetFileAttributesW(temporary.c_str(), FILE_ATTRIBUTE_READONLY), FALSE);
  }
  ASSERT_NE(SetFileAttributesW(temporary.c_str(), FILE_ATTRIBUTE_NORMAL), FALSE) << "it stays";
  EXPECT_EQ(log.Lines().size(), 1U);
  EXPECT_EQ(log.Count(temporary), 1U);
}

// Every name is taken: the file stays whole under its temporary name. After a stop it is deleted.
TEST(ReplacingFileTest, AFileThatFindsNoFreeNameStaysAndACanceledOneLeavesNothing) {
  constexpr std::size_t kNames = 999;  // The target and (2) to (999).
  const ScopedTempDir dir;
  const std::filesystem::path path = dir.path() / L"rows.csv";
  for (std::size_t number = 1; number <= kNames; ++number) {
    ASSERT_TRUE(std::filesystem::create_directory(
        number == 1 ? path : dir.path() / std::format(L"rows ({}).csv", number)));
  }
  // First canceled with a free name, then with none, then not canceled.
  for (const auto& [canceled, free] :
       {std::pair(true, true), std::pair(true, false), std::pair(false, false)}) {
    const std::filesystem::path second = dir.path() / L"rows (2).csv";
    ASSERT_TRUE(free
                    ? std::filesystem::remove(second)
                    : std::filesystem::exists(second) || std::filesystem::create_directory(second));
    Result<ReplacingFile> file = ReplacingFile::Create(path.wstring());
    ASSERT_TRUE(file);
    EXPECT_TRUE(file->Write(Bytes("new")));
    std::stop_source stop;
    if (canceled) {
      stop.request_stop();
    }
    const Result<PlacedFile> kept = file->CommitOrKeep(stop.get_token());
    EXPECT_EQ(kept.has_value(), !canceled);
    if (kept) {
      EXPECT_TRUE(kept->held);
      EXPECT_TRUE(kept->path.starts_with(path.wstring() + L'.')) << kept->path;
      EXPECT_TRUE(kept->path.ends_with(L".tmp")) << kept->path;
      EXPECT_EQ(TextOf(ReadFileCapped(kept->path, 100)), "new");
    } else {
      EXPECT_EQ(kept.error().code(), DWORD{ERROR_CANCELLED});
    }
    const Result<std::vector<DirectoryEntry>> entries = ListDirectory(dir.path().wstring());
    ASSERT_TRUE(entries);
    EXPECT_EQ(entries->size(), kNames - (free ? 1U : 0U) + (canceled ? 0U : 1U));
  }
}

TEST(ReplacingFileTest, ATargetThatCannotBeReplacedIsFoundBeforeTheWrite) {
  const ScopedTempDir dir;
  const std::wstring path = (dir.path() / L"rows.csv").wstring();
  const auto code = [&path] {
    const Result<void> checked = Check(path);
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

// Neither the handle nor the image takes part in the share check: the rename alone finds them. The
// file is in use, which a caller can wait out, and not refused. A mapped data view stops no rename.
TEST(ReplacingFileTest, ATargetOpenForItsAttributesOrMappedAsAnImageIsInUse) {
  const ScopedTempDir dir;
  const std::wstring path = (dir.path() / L"rows.csv").wstring();
  std::array<wchar_t, MAX_PATH> system{};
  ASSERT_NE(GetSystemDirectoryW(system.data(), MAX_PATH), 0U);
  const std::filesystem::path image = std::filesystem::path(system.data()) / L"version.dll";
  ASSERT_TRUE(std::filesystem::copy_file(image, path));
  const auto commit = [&path] {
    Result<ReplacingFile> file = ReplacingFile::Create(path);
    const Result<void> done = file ? file->Commit() : std::unexpected(file.error());
    return done ? DWORD{ERROR_SUCCESS} : DWORD{done.error().code()};
  };
  {
    const wil::unique_hfile attributes(CreateFileW(
        path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(attributes);
    EXPECT_EQ(commit(), DWORD{ERROR_SHARING_VIOLATION});
  }
  {
    wil::unique_hfile reader(CreateFileW(path.c_str(), GENERIC_READ,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(reader);
    const wil::unique_handle mapping(
        CreateFileMappingW(reader.get(), nullptr, PAGE_READONLY | SEC_IMAGE, 0, 0, nullptr));
    ASSERT_TRUE(mapping);
    const wil::unique_mapview_ptr<void> view(MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0));
    ASSERT_TRUE(view);
    reader.reset();
    EXPECT_EQ(commit(), DWORD{ERROR_SHARING_VIOLATION});
  }
  EXPECT_EQ(std::filesystem::file_size(path), std::filesystem::file_size(image));
  EXPECT_EQ(commit(), DWORD{ERROR_SUCCESS});
}

// A folder or a read-only file refuses the rename whoever has it open.
TEST(ReplacingFileTest, ATargetThatRefusesTheRenameIsNotInUse) {
  const ScopedTempDir dir;
  const std::filesystem::path folder = dir.path() / L"folder";
  ASSERT_TRUE(std::filesystem::create_directory(folder));
  const std::wstring read_only = (dir.path() / L"rows.csv").wstring();
  ASSERT_TRUE(WriteFileReplacing(read_only, Bytes("old")));
  ASSERT_NE(SetFileAttributesW(read_only.c_str(), FILE_ATTRIBUTE_READONLY), FALSE);
  for (const std::wstring& path : {folder.wstring(), read_only}) {
    Result<ReplacingFile> file = ReplacingFile::Create(path);
    ASSERT_TRUE(file) << path;
    const Result<void> done = file->Commit();
    ASSERT_FALSE(done) << path;
    EXPECT_EQ(done.error().code(), std::uint32_t{ERROR_ACCESS_DENIED}) << path;
  }
  ASSERT_NE(SetFileAttributesW(read_only.c_str(), FILE_ATTRIBUTE_NORMAL), FALSE);
}

TEST(ReplacingFileTest, ADeviceIsNoFileInAFolder) {
  for (const wchar_t* path : {L"NUL", LR"(C:\mock\NUL)", LR"(\\.\NUL)", LR"(\\.\pipe\mock)"}) {
    const Result<ReplacingFile> file = ReplacingFile::Create(path);
    ASSERT_FALSE(file) << path;
    EXPECT_EQ(file.error().code(), std::uint32_t{ERROR_INVALID_NAME}) << path;
  }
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
    const Result<void> checked = Check(path);
    ASSERT_FALSE(checked) << sharing;
    EXPECT_EQ(checked.error().code(), static_cast<std::uint32_t>(ERROR_SHARING_VIOLATION));
    Result<ReplacingFile> file = ReplacingFile::Create(path);
    ASSERT_TRUE(file);
    EXPECT_TRUE(file->Write(Bytes("new")));
    const Result<void> replaced = file->Commit();
    ASSERT_FALSE(replaced) << sharing;
    EXPECT_EQ(replaced.error().code(), static_cast<std::uint32_t>(ERROR_SHARING_VIOLATION));
  }
  EXPECT_TRUE(Check(path)) << "the readers are closed";
  EXPECT_EQ(TextOf(ReadFileCapped(path, 100)), "old");
}

}  // namespace
}  // namespace qi::native
