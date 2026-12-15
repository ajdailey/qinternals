// File, folder and DACL calls against a scoped temp directory, with the handle count back at its
// start value.

#include "qi/native/files.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qi/test_support/handle_count_guard.h"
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
  EXPECT_TRUE(asked.empty());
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

}  // namespace
}  // namespace qi::native
