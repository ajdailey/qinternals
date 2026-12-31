// Admin lane: a FAT32 volume on a VHD that diskpart makes in a scoped temp directory, mounted at a
// folder there without a drive letter.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <iostream>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/devices.h"
#include "qi/native/files.h"
#include "qi/native/open_file.h"
#include "qi/native/replacing_file.h"
#include "qi/test_support/child_process.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

using test_support::ScopedTempDir;

constexpr std::chrono::milliseconds kDiskpartBound{120'000};
constexpr std::chrono::seconds kDetachBound{30};
constexpr DWORD kDetachPollMilliseconds = 20;

// Runs diskpart over `lines`, written to the script `script`. Fails on a path that is not ASCII,
// which a diskpart script cannot carry, and on a nonzero exit code, with diskpart's output.
[[nodiscard]] Result<void> Diskpart(const std::filesystem::path& script,
                                    const std::vector<std::wstring>& lines) {
  std::string text;
  for (const std::wstring& line : lines) {
    for (const wchar_t c : line) {
      if (c > L'\x7F') {
        return std::unexpected(Error::Win32(ERROR_INVALID_NAME, L"diskpart script: " + line));
      }
      text.push_back(static_cast<char>(c));
    }
    text += "\r\n";
  }
  if (Result<void> written = WriteFileReplacing(script.wstring(), std::as_bytes(std::span(text)));
      !written) {
    return written;
  }
  const Result<std::wstring> windows = WindowsDirectory();
  if (!windows) {
    return std::unexpected(windows.error());
  }
  const Result<test_support::ChildOutcome> run =
      test_support::RunExecutable(*windows + LR"(\System32\diskpart.exe)",
                                  std::format(LR"(/s "{}")", script.wstring()), kDiskpartBound);
  if (!run) {
    return std::unexpected(run.error());
  }
  if (run->exit_code != 0) {
    std::cout << run->output << '\n';
    return std::unexpected(Error::Win32(run->exit_code, L"diskpart " + script.wstring()));
  }
  return {};
}

// Whether `disk` is deleted within kDetachBound. An attached disk's file is in use.
[[nodiscard]] bool DeletedOnceDetached(const std::filesystem::path& disk) {
  const auto end = std::chrono::steady_clock::now() + kDetachBound;
  std::error_code error;
  while (!std::filesystem::remove(disk, error)) {
    if (!error) {
      return true;  // Not there.
    }
    if (std::chrono::steady_clock::now() >= end) {
      return false;
    }
    Sleep(kDetachPollMilliseconds);
  }
  return true;
}

// A FAT32 VHD at `folder`\fat.vhdx mounted at `folder`\fat. The destructor removes the mount point
// and detaches the disk, also after a creation that failed part way. The detach is judged by the
// disk's file: diskpart can detach the disk and then crash at its exit (0xC0000374, build 20348).
class FatVolume {
 public:
  explicit FatVolume(const std::filesystem::path& folder)
      : folder_(folder),
        root_(folder / L"fat"),
        disk_(folder / L"fat.vhdx"),
        mount_point_(root_.wstring() + L'\\'),
        select_(std::format(LR"(select vdisk file="{}")", disk_.wstring())) {
    std::filesystem::create_directory(root_);
    made_ = Diskpart(
        folder_ / L"create.txt",
        {std::format(LR"(create vdisk file="{}" maximum=256 type=expandable)", disk_.wstring()),
         select_, L"attach vdisk", L"convert mbr", L"create partition primary",
         L"format fs=fat32 quick label=QIMOCK",
         std::format(LR"(assign mount="{}")", root_.wstring())});
  }
  FatVolume(const FatVolume&) = delete;
  FatVolume& operator=(const FatVolume&) = delete;
  FatVolume(FatVolume&&) = delete;
  FatVolume& operator=(FatVolume&&) = delete;
  ~FatVolume() {
    static_cast<void>(DeleteVolumeMountPointW(mount_point_.c_str()));
    try {
      const Result<void> detached = Diskpart(folder_ / L"detach.txt", {select_, L"detach vdisk"});
      if (!DeletedOnceDetached(disk_) && made_) {
        ADD_FAILURE() << "still attached: "
                      << (detached ? std::wstring(L"diskpart exit code 0")
                                   : detached.error().ToString());
      }
    } catch (const std::exception& e) {
      static_cast<void>(std::fputs(e.what(), stderr));
    }
  }

  [[nodiscard]] const Result<void>& made() const noexcept { return made_; }
  [[nodiscard]] const std::filesystem::path& root() const noexcept { return root_; }

 private:
  std::filesystem::path folder_;
  std::filesystem::path root_;
  std::filesystem::path disk_;
  std::wstring mount_point_;
  std::wstring select_;
  Result<void> made_;
};

// FAT32 has no FileIdInfo (ERROR_INVALID_PARAMETER, Observed on 26100): a file's identity is the
// volume serial and file index, the same through its path and an open handle, and its IDs are
// places of directory entries.
TEST(FatVolumeTest, AFileOnFat32HasTheFileIndexAsItsId) {
  const ScopedTempDir folder;
  const FatVolume volume(folder.path());
  ASSERT_TRUE(volume.made()) << volume.made().error().ToString();
  const std::wstring path = (volume.root() / L"mock.bin").wstring();
  {
    const wil::unique_hfile created(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                                FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(created) << GetLastError();
  }
  const Result<FileIdentityFields> by_path = QueryFileIdentity(path);
  ASSERT_TRUE(by_path) << by_path.error().ToString();
  const Result<OpenFile> file = OpenFile::Open(path);
  ASSERT_TRUE(file) << file.error().ToString();
  const Result<FileIdentityFields> by_handle = file->Identity();
  ASSERT_TRUE(by_handle) << by_handle.error().ToString();
  EXPECT_EQ(by_handle->volume_serial, by_path->volume_serial);
  EXPECT_EQ(by_handle->file_id, by_path->file_id);
  EXPECT_TRUE(file->EntryPlaceIds().value_or(false));

  auto* const handle = static_cast<HANDLE>(file->handle());
  FILE_ID_INFO id{};
  if (GetFileInformationByHandleEx(handle, FileIdInfo, &id, sizeof(id)) != FALSE) {
    GTEST_SKIP() << "FileIdInfo reads on this FAT32 volume: the file index form is not tested";
  }
  EXPECT_EQ(GetLastError(), static_cast<DWORD>(ERROR_INVALID_PARAMETER));
  BY_HANDLE_FILE_INFORMATION info{};
  ASSERT_NE(GetFileInformationByHandle(handle, &info), FALSE);
  std::array<std::uint8_t, kFileIdBytes> index{};
  const std::uint64_t value = (std::uint64_t{info.nFileIndexHigh} << 32U) | info.nFileIndexLow;
  std::memcpy(index.data(), &value, sizeof(value));
  EXPECT_EQ(by_path->volume_serial, info.dwVolumeSerialNumber);
  EXPECT_EQ(by_path->file_id, index);
}

// The volume keeps no access lists: a file asked for with one is written without it.
TEST(FatVolumeTest, AFileForTheUserAndAdministratorsIsWrittenOnFat32) {
  const ScopedTempDir folder;
  const FatVolume volume(folder.path());
  ASSERT_TRUE(volume.made()) << volume.made().error().ToString();
  const std::wstring path = (volume.root() / L"mock.csv").wstring();
  for (const std::string text : {"first", "second"}) {
    Result<ReplacingFile> file =
        ReplacingFile::Create(path, {.readers = Readers::kUserAndAdministrators});
    ASSERT_TRUE(file) << file.error().ToString();
    EXPECT_TRUE(file->Write(std::as_bytes(std::span(text))));
    const Result<PlacedFile> placed = file->CommitOrKeep();
    ASSERT_TRUE(placed) << placed.error().ToString();
    EXPECT_EQ(placed->path, path);
    EXPECT_EQ(std::filesystem::file_size(path), text.size());
  }
}

}  // namespace
}  // namespace qi::native
