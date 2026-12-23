// File, folder and DACL calls against a scoped temp directory, with the handle count back at its
// start value.

#include "qi/native/files.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "file_handles.h"
#include "qi/common/expected.h"
#include "qi/native/devices.h"
#include "qi/native/open_file.h"
#include "qi/native/replacing_file.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/remote_spellings.h"
#include "qi/test_support/result_value.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

using test_support::HandleCountGuard;
using test_support::ScopedTempDir;

constexpr std::optional<std::int64_t> kUnchanged = 0;

[[nodiscard]] std::span<const std::byte> Bytes(std::string_view text) {
  return std::as_bytes(std::span(text.data(), text.size()));
}

[[nodiscard]] std::string Text(const std::vector<std::byte>& bytes) {
  std::string text(bytes.size(), '\0');
  std::ranges::transform(bytes, text.begin(), [](std::byte b) { return static_cast<char>(b); });
  return text;
}

// The text `read` holds; a failed read is a test failure with its error, and an empty text.
[[nodiscard]] std::string TextOf(Result<std::vector<std::byte>> read) {
  return Text(test_support::ValueOf(std::move(read)).value_or(std::vector<std::byte>{}));
}

TEST(FilesTest, AppendFileAppendsAndRefusesASecondWriter) {
  const ScopedTempDir dir;
  const std::wstring path = (dir.path() / L"a.log").wstring();
  const HandleCountGuard guard;
  {
    Result<AppendFile> file = AppendFile::Open(path);
    ASSERT_TRUE(file) << file.error().ToString();
    ASSERT_TRUE(file->Write(Bytes("one\n")));
    ASSERT_TRUE(file->Write(Bytes("two\n")));
    EXPECT_EQ(file->Size().value_or(0), 8U);

    const Result<AppendFile> second = AppendFile::Open(path);
    ASSERT_FALSE(second);
    EXPECT_EQ(second.error().code(), static_cast<std::uint32_t>(ERROR_SHARING_VIOLATION));

    // A reader shares write access, so the open file stays readable.
    const Result<std::vector<std::byte>> read = ReadFileCapped(path, 1024);
    ASSERT_TRUE(read) << read.error().ToString();
    EXPECT_EQ(Text(*read), "one\ntwo\n");
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(FilesTest, ReadFileCappedRefusesALargerFileAndTailReadsTheEnd) {
  const ScopedTempDir dir;
  const std::wstring path = (dir.path() / L"f.txt").wstring();
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("0123456789")));
  const Result<std::vector<std::byte>> capped = ReadFileCapped(path, 9);
  ASSERT_FALSE(capped);
  EXPECT_EQ(capped.error().code(), static_cast<std::uint32_t>(ERROR_FILE_TOO_LARGE));
  EXPECT_EQ(TextOf(ReadFileCapped(path, 10)), "0123456789");
  EXPECT_EQ(TextOf(ReadFileTail(path, 3)), "789");
  EXPECT_EQ(TextOf(ReadFileTail(path, 30)), "0123456789");
}

TEST(FilesTest, WriteFileReplacingReplacesAndLeavesNoTemporaryFile) {
  const ScopedTempDir dir;
  const std::wstring path = (dir.path() / L"s.conf").wstring();
  const HandleCountGuard guard;
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("first")));
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("second")));
  EXPECT_EQ(TextOf(ReadFileCapped(path, 100)), "second");
  const Result<std::vector<DirectoryEntry>> entries = ListDirectory(dir.path().wstring());
  ASSERT_TRUE(entries);
  ASSERT_EQ(entries->size(), 1U);
  EXPECT_EQ(entries->front().name, L"s.conf");
  EXPECT_FALSE(entries->front().directory);
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

// The target stays as it was until the commit, and a file that is not committed leaves nothing.
TEST(FilesTest, AFileWrittenInPartsReplacesAtItsCommitOnly) {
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

TEST(FilesTest, ACommitThatFailsLeavesTheTargetAndNoTemporaryFile) {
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
TEST(FilesTest, ACanceledCommitLeavesTheTargetAndNoTemporaryFile) {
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

TEST(FilesTest, ATargetThatCannotBeReplacedIsFoundBeforeTheWrite) {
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
TEST(FilesTest, TheCheckAndTheCommitAgreeOnATargetAnotherHandleReads) {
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

TEST(FilesTest, MoveFailsWhileAReaderLacksDeleteSharing) {
  const ScopedTempDir dir;
  const std::wstring from = (dir.path() / L"a").wstring();
  const std::wstring to = (dir.path() / L"b").wstring();
  ASSERT_TRUE(WriteFileReplacing(from, Bytes("x")));
  {
    const wil::unique_hfile reader(CreateFileW(from.c_str(), GENERIC_READ,
                                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(reader);
    const Result<void> moved = MoveFileReplacing(from, to);
    ASSERT_FALSE(moved);
    EXPECT_EQ(moved.error().code(), static_cast<std::uint32_t>(ERROR_SHARING_VIOLATION));
  }
  EXPECT_TRUE(MoveFileReplacing(from, to));
  EXPECT_EQ(test_support::ValueOf(QueryPathKind(from)), PathKind::kMissing);
  EXPECT_EQ(test_support::ValueOf(QueryPathKind(to)), PathKind::kFile);
  EXPECT_EQ(test_support::ValueOf(QueryPathKind(dir.path().wstring())), PathKind::kDirectory);
  EXPECT_EQ(test_support::ValueOf(QueryPathKind((dir.path() / L"none" / L"x").wstring())),
            PathKind::kMissing);
}

TEST(FilesTest, AppendFileRefusesASecondHardLink) {
  const ScopedTempDir dir;
  const std::wstring original = (dir.path() / L"elsewhere.txt").wstring();
  const std::wstring link = (dir.path() / L"qi.log").wstring();
  ASSERT_TRUE(WriteFileReplacing(original, Bytes("keep")));
  ASSERT_NE(CreateHardLinkW(link.c_str(), original.c_str(), nullptr), 0);
  const Result<AppendFile> file = AppendFile::Open(link);
  ASSERT_FALSE(file);
  EXPECT_EQ(file.error().code(), static_cast<std::uint32_t>(ERROR_REPARSE_POINT_ENCOUNTERED));
  // The original holds two links until the second is gone, and the reads refuse that too.
  ASSERT_NE(DeleteFileW(link.c_str()), 0);
  EXPECT_EQ(TextOf(ReadFileCapped(original, 100)), "keep");
}

TEST(FilesTest, ReadsRefuseASecondHardLink) {
  const ScopedTempDir dir;
  const std::wstring original = (dir.path() / L"elsewhere.txt").wstring();
  const std::wstring link = (dir.path() / L"qinternals.conf").wstring();
  ASSERT_TRUE(WriteFileReplacing(original, Bytes("secret")));
  ASSERT_NE(CreateHardLinkW(link.c_str(), original.c_str(), nullptr), 0);
  const Result<std::vector<std::byte>> read = ReadFileCapped(link, 100);
  ASSERT_FALSE(read);
  EXPECT_EQ(read.error().code(), static_cast<std::uint32_t>(ERROR_REPARSE_POINT_ENCOUNTERED));
  EXPECT_FALSE(ReadFileTail(link, 100));
}

TEST(FilesTest, AReplaceNeverWritesThroughALinkAtTheTemporaryName) {
  const ScopedTempDir dir;
  const std::wstring original = (dir.path() / L"elsewhere.txt").wstring();
  const std::wstring path = (dir.path() / L"qinternals.conf").wstring();
  const std::wstring temporary = std::format(L"{}.{}.tmp", path, GetCurrentProcessId());
  ASSERT_TRUE(WriteFileReplacing(original, Bytes("keep")));
  ASSERT_NE(CreateHardLinkW(temporary.c_str(), original.c_str(), nullptr), 0);
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("new")));
  EXPECT_EQ(TextOf(ReadFileCapped(original, 100)), "keep");
  EXPECT_EQ(TextOf(ReadFileCapped(path, 100)), "new");
}

// The root asked for and its answer decide; a share is refused without asking.
TEST(OnLocalDriveTest, OnlyADriveOfThisComputerIsRead) {
  std::vector<std::wstring> asked;
  const auto on_drive = [&asked](const wchar_t* path, UINT type) {
    return OnLocalDrive(path, [&asked, type](const std::wstring& root) {
      asked.push_back(root);
      return type;
    });
  };
  EXPECT_TRUE(on_drive(LR"(C:\mock\a.exe)", DRIVE_FIXED));
  EXPECT_TRUE(on_drive(LR"(\\?\D:\mock\a.exe)", DRIVE_REMOVABLE));
  EXPECT_TRUE(on_drive(LR"(\\?\Volume{mock}\a.exe)", DRIVE_FIXED));
  EXPECT_FALSE(on_drive(LR"(Z:\mock\a.exe)", DRIVE_REMOTE)) << "a mapped drive";
  EXPECT_EQ(asked, (std::vector<std::wstring>{L"C:\\", L"D:\\", LR"(\\?\Volume{mock}\)", L"Z:\\"}));
  asked.clear();
  EXPECT_FALSE(on_drive(LR"(\\mockserver\share\a.exe)", DRIVE_FIXED));
  EXPECT_FALSE(on_drive(LR"(\\?\UNC\mockserver\share\a.exe)", DRIVE_FIXED));
  EXPECT_FALSE(on_drive(LR"(\\?\unc\mockserver\share\a.exe)", DRIVE_FIXED));
  EXPECT_FALSE(on_drive(LR"(mock\a.exe)", DRIVE_FIXED)) << "no root";
  EXPECT_FALSE(on_drive(L"", DRIVE_FIXED));
  for (const wchar_t* path : test_support::kRemoteSpellings) {
    EXPECT_FALSE(on_drive(path, DRIVE_FIXED)) << path;
  }
  EXPECT_TRUE(asked.empty());
  EXPECT_FALSE(on_drive(LR"(Y:\mock)", DRIVE_UNKNOWN)) << "a letter for a pipe";
  EXPECT_FALSE(on_drive(LR"(Q:\mock)", DRIVE_NO_ROOT_DIR));
  EXPECT_TRUE(on_drive(LR"(R:\mock)", DRIVE_CDROM));
  EXPECT_TRUE(on_drive(LR"(S:\mock)", DRIVE_RAMDISK));
}

TEST(QueryFileStampTest, AWriteChangesTheStamp) {
  const ScopedTempDir folder;
  const std::wstring path = (folder.path() / L"mock.bin").wstring();
  EXPECT_FALSE(QueryFileStamp(path)) << "no file";
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("mock")));
  const FileStamp before = QueryFileStamp(path).value_or(FileStamp{});
  EXPECT_EQ(before.size, 4U);
  EXPECT_NE(before.last_write, 0U);
  EXPECT_EQ(QueryFileStamp(path).value_or(FileStamp{}), before);
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("mock2")));
  EXPECT_NE(QueryFileStamp(path).value_or(FileStamp{}), before);
}

TEST(ReadFileRangeTest, ReadsFromTheOffsetUpToTheEnd) {
  const test_support::ScopedTempDir folder;
  const std::wstring path = (folder.path() / L"mock.bin").wstring();
  const std::vector<std::byte> bytes{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
  ASSERT_TRUE(WriteFileReplacing(path, bytes));
  const auto read = [&path](std::uint64_t offset, std::uint64_t count) {
    const auto range = ReadFileRange(path, {.offset = offset, .count = count});
    EXPECT_TRUE(range) << offset;
    return range.value_or(std::vector<std::byte>());
  };
  EXPECT_EQ(read(1, 2), (std::vector<std::byte>{std::byte{2}, std::byte{3}}));
  EXPECT_EQ(read(3, 8), std::vector<std::byte>{std::byte{4}}) << "up to the end";
  EXPECT_TRUE(read(8, 1).empty()) << "past the end";
  EXPECT_EQ(ReadFileHead(path, 4).value_or(std::vector<std::byte>()), bytes);
}

// Opened with read sharing alone, a file cannot be renamed, written or deleted by others.
TEST(OpenFileTest, AReadOnlySharedFileIsLockedAgainstRename) {
  const ScopedTempDir folder;
  const std::wstring path = (folder.path() / L"mock.bin").wstring();
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("mock")));
  {
    const Result<OpenFile> locked = OpenFile::Open(path, OpenFile::Sharing::kRead);
    ASSERT_TRUE(locked) << locked.error().ToString();
    EXPECT_EQ(MoveFileExW(path.c_str(), (path + L".moved").c_str(), 0), FALSE);
    EXPECT_EQ(GetLastError(), static_cast<DWORD>(ERROR_SHARING_VIOLATION));
    EXPECT_TRUE(OpenFile::Open(path)) << "another reader opens it";
  }
  EXPECT_NE(MoveFileExW(path.c_str(), (path + L".moved").c_str(), 0), FALSE);
}

// The temp folder is on NTFS or ReFS, whose file IDs stay with the file.
TEST(OpenFileTest, AnNtfsFileHasItsOwnId) {
  const ScopedTempDir folder;
  const std::wstring path = (folder.path() / L"mock.bin").wstring();
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("mock")));
  const Result<OpenFile> file = OpenFile::Open(path);
  ASSERT_TRUE(file) << file.error().ToString();
  const Result<bool> entry_place = file->EntryPlaceIds();
  ASSERT_TRUE(entry_place) << entry_place.error().ToString();
  EXPECT_FALSE(*entry_place);
}

// Fails FileIdInfo with ERROR_INVALID_PARAMETER, as FAT32 does.
BOOL NoFileIdInfo(HANDLE /*file*/, FILE_ID_INFO* /*id*/) {
  SetLastError(ERROR_INVALID_PARAMETER);
  return FALSE;
}

// Writes `value` and its NUL to `name`, `chars` characters.
BOOL WriteName(std::wstring_view value, wchar_t* name, DWORD chars) {
  if (value.size() >= chars) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  std::ranges::copy(value, name);
  *std::next(name, static_cast<std::ptrdiff_t>(value.size())) = L'\0';
  return TRUE;
}

// FileIdInfo fails with ERROR_INVALID_PARAMETER on FAT32. On a FAT, FAT32 or exFAT volume the ID is
// then the volume serial and file index GetFileInformationByHandle reads. On another volume, after
// a failed file system read or a failed GetFileInformationByHandle, and on another FileIdInfo
// error, the identity is that error.
TEST(FileIdentityTest, WithoutFileIdInfoOnlyAFatVolumeIdIsTheFileIndex) {
  const ScopedTempDir folder;
  const std::wstring path = (folder.path() / L"mock.bin").wstring();
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("mock")));
  const wil::unique_hfile file(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                           nullptr, OPEN_EXISTING, 0, nullptr));
  ASSERT_TRUE(file);
  BY_HANDLE_FILE_INFORMATION expected{};
  ASSERT_NE(GetFileInformationByHandle(file.get(), &expected), FALSE);
  std::array<std::uint8_t, kFileIdBytes> index{};
  const std::uint64_t value =
      (std::uint64_t{expected.nFileIndexHigh} << 32U) | expected.nFileIndexLow;
  std::memcpy(index.data(), &value, sizeof(value));
  const IdentityReads& windows = WindowsIdentityReads();

  const IdentityReads fat{
      .file_id = NoFileIdInfo,
      .file_system = [](HANDLE /*file*/, wchar_t* name,
                        DWORD chars) { return WriteName(L"FAT32", name, chars); },
      .by_handle = windows.by_handle};
  const Result<FileIdentityFields> fallback = IdentityOfHandle(file.get(), fat);
  ASSERT_TRUE(fallback) << fallback.error().ToString();
  EXPECT_EQ(fallback->volume_serial, expected.dwVolumeSerialNumber);
  EXPECT_EQ(fallback->file_id, index);
  const FileIdentityFields id =
      test_support::ValueOf(IdentityOfHandle(file.get())).value_or(FileIdentityFields{});
  EXPECT_EQ(fallback->last_write, id.last_write);
  EXPECT_EQ(fallback->change_time, id.change_time);
  EXPECT_EQ(fallback->size, 4U);

  const auto fails = [&file](const IdentityReads& reads, DWORD code, const std::wstring& call) {
    const Result<FileIdentityFields> identity = IdentityOfHandle(file.get(), reads);
    ASSERT_FALSE(identity) << call;
    EXPECT_EQ(identity.error().code(), static_cast<std::uint32_t>(code)) << call;
    EXPECT_NE(identity.error().ToString().find(call), std::wstring::npos)
        << identity.error().ToString();
  };
  fails({.file_id = NoFileIdInfo,
         .file_system = [](HANDLE /*file*/, wchar_t* name,
                           DWORD chars) { return WriteName(L"NTFS", name, chars); },
         .by_handle = windows.by_handle},
        ERROR_INVALID_PARAMETER, L"FileIdInfo");
  fails({.file_id = NoFileIdInfo,
         .file_system = [](HANDLE /*file*/, wchar_t* /*name*/, DWORD /*chars*/) -> BOOL {
           SetLastError(ERROR_ACCESS_DENIED);
           return FALSE;
         },
         .by_handle = windows.by_handle},
        ERROR_ACCESS_DENIED, L"GetVolumeInformationByHandleW");
  fails({.file_id = NoFileIdInfo,
         .file_system = fat.file_system,
         .by_handle = [](HANDLE /*file*/, BY_HANDLE_FILE_INFORMATION* /*info*/) -> BOOL {
           SetLastError(ERROR_ACCESS_DENIED);
           return FALSE;
         }},
        ERROR_ACCESS_DENIED, L"GetFileInformationByHandle");
  fails({.file_id = [](HANDLE /*file*/, FILE_ID_INFO* /*id*/) -> BOOL {
           SetLastError(ERROR_ACCESS_DENIED);
           return FALSE;
         },
         .file_system = fat.file_system,
         .by_handle = windows.by_handle},
        ERROR_ACCESS_DENIED, L"FileIdInfo");
}

// A path another process names can be a pipe of that process: its server can identify this
// program and not act as it.
TEST(OpenFileTest, APipeServerCanOnlyIdentifyTheReader) {
  const std::wstring name = std::format(LR"(\\.\pipe\qi-mock-{})", GetCurrentProcessId());
  const wil::unique_hfile pipe(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX,
                                                PIPE_TYPE_BYTE | PIPE_WAIT, 1, 0, 0, 0, nullptr));
  ASSERT_TRUE(pipe);
  const Result<OpenFile> reader = OpenFile::Open(name);
  ASSERT_TRUE(reader) << reader.error().ToString();
  ASSERT_TRUE(ConnectNamedPipe(pipe.get(), nullptr) != FALSE ||
              GetLastError() == ERROR_PIPE_CONNECTED);
  ASSERT_NE(ImpersonateNamedPipeClient(pipe.get()), FALSE) << GetLastError();
  const auto revert = wil::scope_exit([]() noexcept { static_cast<void>(RevertToSelf()); });
  wil::unique_handle token;
  ASSERT_NE(OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, token.put()), FALSE);
  SECURITY_IMPERSONATION_LEVEL level = SecurityAnonymous;
  DWORD size = 0;
  ASSERT_NE(GetTokenInformation(token.get(), TokenImpersonationLevel, &level, sizeof(level), &size),
            FALSE);
  EXPECT_EQ(level, SecurityIdentification);
}

}  // namespace
}  // namespace qi::native
