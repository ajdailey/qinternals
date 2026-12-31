// Names in a held folder: what is opened, written, renamed or deleted in it stays in it when a path
// to it changes meanwhile, a new file's access list, and files that another program locks.

#include <gtest/gtest.h>
#include <windows.h>
// aclapi.h, sddl.h and winioctl.h need windows.h first.
#include <aclapi.h>
#include <sddl.h>
#include <wil/resource.h>
#include <winioctl.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <iostream>
#include <string>
#include <system_error>
#include <vector>

#include "bounded_open.h"
#include "file_text.h"
#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/native/folders.h"
#include "qi/native/open_file.h"
#include "qi/native/private_folder.h"
#include "qi/native/processes.h"
#include "qi/native/replacing_file.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

namespace fs = std::filesystem;
using test_support::ScopedTempDir;

void MakeJunction(const fs::path& link, const fs::path& target) {
  // mklink /J needs no elevation.
  const std::wstring command =
      std::format(L"cmd.exe /d /c mklink /J \"{}\" \"{}\" >nul", link.wstring(), target.wstring());
  ASSERT_EQ(_wsystem(command.c_str()), 0);
}

// The start of a mount point's reparse data, which the two names follow, each with its NUL.
struct MountPointHeader {
  std::uint32_t tag = IO_REPARSE_TAG_MOUNT_POINT;
  std::uint16_t data_bytes = 0;  // What follows `reserved`.
  std::uint16_t reserved = 0;
  std::uint16_t substitute_offset = 0;  // From the end of the header, as `print_offset`.
  std::uint16_t substitute_bytes = 0;
  std::uint16_t print_offset = 0;
  std::uint16_t print_bytes = 0;
};
constexpr std::size_t kHeaderBytes = 16;
static_assert(sizeof(MountPointHeader) == kHeaderBytes);

struct MountPoint {
  fs::path folder;  // Empty; it may be open.
  fs::path target;
};

// Makes the folder a mount point to the target; the error.
[[nodiscard]] DWORD SetMountPoint(const MountPoint& mount) {
  const std::wstring print = mount.target.wstring();
  const std::wstring substitute = LR"(\??\)" + print;
  const std::size_t substitute_size = (substitute.size() + 1) * sizeof(wchar_t);
  const std::size_t print_size = (print.size() + 1) * sizeof(wchar_t);
  std::vector<std::byte> buffer(sizeof(MountPointHeader) + substitute_size + print_size);
  const MountPointHeader header{
      .data_bytes =
          static_cast<std::uint16_t>(buffer.size() - offsetof(MountPointHeader, substitute_offset)),
      .substitute_bytes = static_cast<std::uint16_t>(substitute_size - sizeof(wchar_t)),
      .print_offset = static_cast<std::uint16_t>(substitute_size),
      .print_bytes = static_cast<std::uint16_t>(print_size - sizeof(wchar_t))};
  std::memcpy(buffer.data(), &header, sizeof(header));
  std::memcpy(&buffer.at(sizeof(header)), substitute.c_str(), substitute_size);
  std::memcpy(&buffer.at(sizeof(header) + substitute_size), print.c_str(), print_size);
  const wil::unique_hfile handle(
      CreateFileW(mount.folder.c_str(), FILE_WRITE_ATTRIBUTES,
                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                  FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (!handle) {
    return GetLastError();
  }
  DWORD returned = 0;
  return DeviceIoControl(handle.get(), FSCTL_SET_REPARSE_POINT, buffer.data(),
                         static_cast<DWORD>(buffer.size()), nullptr, 0, &returned, nullptr) != FALSE
             ? ERROR_SUCCESS
             : GetLastError();
}

// Makes `folder` a plain folder again, so that what is in it can be deleted.
void ClearMountPoint(const fs::path& folder) {
  constexpr std::size_t kHeader = 8;
  std::vector<std::byte> buffer(kHeader);
  const std::uint32_t tag = IO_REPARSE_TAG_MOUNT_POINT;
  std::memcpy(buffer.data(), &tag, sizeof(tag));
  const wil::unique_hfile handle(CreateFileW(
      folder.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
      nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  DWORD returned = 0;
  EXPECT_NE(DeviceIoControl(handle.get(), FSCTL_DELETE_REPARSE_POINT, buffer.data(),
                            static_cast<DWORD>(buffer.size()), nullptr, 0, &returned, nullptr),
            FALSE)
      << GetLastError();
}

[[nodiscard]] std::wstring TextOfDacl(PSECURITY_DESCRIPTOR descriptor) {
  wil::unique_hlocal_string text;
  return ConvertSecurityDescriptorToStringSecurityDescriptorW(
             descriptor, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, text.put(), nullptr) != 0
             ? std::wstring(text.get())
             : L"not converted";
}

[[nodiscard]] std::wstring DaclOf(const fs::path& path) {
  wil::unique_hlocal_security_descriptor descriptor;
  return GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                               nullptr, nullptr, nullptr, descriptor.put()) == ERROR_SUCCESS
             ? TextOfDacl(descriptor.get())
             : L"not read";
}

[[nodiscard]] wil::unique_hlocal_security_descriptor DescriptorOf(const std::wstring& sddl) {
  wil::unique_hlocal_security_descriptor descriptor;
  EXPECT_NE(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                                 descriptor.put(), nullptr),
            FALSE)
      << sddl;
  return descriptor;
}

// `sddl` as Windows writes it: an account can have an alias.
[[nodiscard]] std::wstring Spelled(const std::wstring& sddl) {
  return TextOfDacl(DescriptorOf(sddl).get());
}

void SetDacl(const fs::path& path, const std::wstring& sddl) {
  ASSERT_NE(SetFileSecurityW(path.c_str(), DACL_SECURITY_INFORMATION, DescriptorOf(sddl).get()),
            FALSE)
      << GetLastError();
}

[[nodiscard]] std::wstring UserSid() {
  const auto user = ProcessHandle::Current().User();
  EXPECT_TRUE(user);
  return user ? user->text : std::wstring();
}

// The list of a new file for this user, administrators and SYSTEM.
[[nodiscard]] std::wstring Restricted() {
  return Spelled(std::format(L"D:P(A;;FA;;;{})(A;;FA;;;BA)(A;;FA;;;SY)", UserSid()));
}

// A batch opportunistic lock on `path`, never given back while the object lives.
class LockedFile {
 public:
  explicit LockedFile(const std::wstring& path)
      : file_(CreateFileW(path.c_str(), GENERIC_READ,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                          OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr)),
        granted_(file_ && event_ &&
                 DeviceIoControl(file_.get(), FSCTL_REQUEST_BATCH_OPLOCK, nullptr, 0, nullptr, 0,
                                 nullptr, &request_) == FALSE &&
                 GetLastError() == ERROR_IO_PENDING) {}
  LockedFile(const LockedFile&) = delete;
  LockedFile& operator=(const LockedFile&) = delete;
  LockedFile(LockedFile&&) = delete;
  LockedFile& operator=(LockedFile&&) = delete;
  ~LockedFile() {
    if (granted_) {
      // The request can have ended with the break; either way it no longer uses request_ after.
      static_cast<void>(CancelIoEx(file_.get(), &request_));
      DWORD bytes = 0;
      static_cast<void>(GetOverlappedResult(file_.get(), &request_, &bytes, TRUE));
    }
  }

  [[nodiscard]] bool granted() const noexcept { return granted_; }

 private:
  [[nodiscard]] static OVERLAPPED Request(HANDLE event) noexcept {
    OVERLAPPED request{};
    request.hEvent = event;
    return request;
  }

  wil::unique_hfile file_;
  wil::unique_event_nothrow event_{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  OVERLAPPED request_ = Request(event_.get());
  bool granted_;
};

// For a call that may work or fail: a failure is a line of the test's output.
void Tell(const wchar_t* call, const auto& result) {
  if (!result) {
    std::wcout << call << L": " << result.error().ToString() << L'\n';
  }
}

// Every call that takes a held folder and a name, with the folder made a mount point after it was
// opened: nothing outside it is made, read, renamed or deleted.
TEST(HeldNamesTest, ANameInAHeldFolderStaysInIt) {
  const ScopedTempDir dir;
  const fs::path outside = dir.path() / L"outside";
  const fs::path folder = dir.path() / L"logs";
  ASSERT_TRUE(fs::create_directory(outside));
  ASSERT_TRUE(WriteFileReplacing((outside / L"theirs.log").wstring(), Bytes("theirs")));
  {
    const Result<HeldDirectory> parent = HeldDirectory::Open(dir.path().wstring());
    ASSERT_TRUE(parent) << parent.error().ToString();
    const Result<HeldDirectory> logs = HeldDirectory::CreateOwnerOnly(*parent, L"logs");
    ASSERT_TRUE(logs) << logs.error().ToString();
    ASSERT_EQ(SetMountPoint({.folder = folder, .target = outside}), DWORD{ERROR_SUCCESS});
    // Each call works in the folder itself or fails.
    Tell(L"append", AppendFile::Open(*logs, L"mock.log"));
    Tell(L"append to theirs", AppendFile::Open(*logs, L"theirs.log"));
    Tell(L"replace", WriteFileReplacing(*logs, L"mock.conf", Bytes("ours")));
    Tell(L"rename", RenameReplacing(*logs, {.from = L"theirs.log", .to = L"theirs.log.1"}));
    const Result<std::vector<std::byte>> read = ReadFileCapped(*logs, L"theirs.log", 100);
    EXPECT_NE(read ? Text(*read) : std::string(), "theirs");
    Tell(L"remove", RemoveFile(*logs, L"theirs.log"));
  }
  ClearMountPoint(folder);
  const Result<std::vector<DirectoryEntry>> entries = ListDirectory(outside.wstring());
  ASSERT_TRUE(entries);
  ASSERT_EQ(entries->size(), 1U);
  EXPECT_EQ(TextOf(ReadFileCapped((outside / L"theirs.log").wstring(), 100)), "theirs");
}

TEST(HeldNamesTest, APrivateFolderMadeAMountPointKeepsItsNames) {
  const ScopedTempDir dir;
  const fs::path outside = dir.path() / L"outside";
  const fs::path root = dir.path() / L"Symbols";
  ASSERT_TRUE(fs::create_directory(outside));
  {
    const Result<PrivateFolder> cache = PrivateFolder::Open(
        root.wstring(), PrivateFolder::Create::kIfMissing, PrivateFolder::Ancestors::kTrusted);
    ASSERT_TRUE(cache) << cache.error().ToString();
    ASSERT_EQ(SetMountPoint({.folder = root, .target = outside}), DWORD{ERROR_SUCCESS});
    Tell(L"new file", cache->NewFile(L"mock.partial"));
    Tell(L"subfolder", cache->Child(L"mock.pdb", PrivateFolder::Create::kIfMissing));
    EXPECT_TRUE(fs::is_empty(outside));
  }
  ClearMountPoint(root);
}

TEST(HeldNamesTest, OnlyAPlainNameIsTaken) {
  const ScopedTempDir dir;
  const Result<HeldDirectory> folder = HeldDirectory::Open(dir.path().wstring());
  ASSERT_TRUE(folder);
  for (const wchar_t* name : {L"", L".", L"..", LR"(..\mock.log)", L"sub/mock.log",
                              L"mock.log:stream", LR"(C:\mock.log)"}) {
    const Result<AppendFile> file = AppendFile::Open(*folder, name);
    ASSERT_FALSE(file) << name;
    EXPECT_EQ(file.error().code(), static_cast<std::uint32_t>(ERROR_INVALID_NAME)) << name;
    EXPECT_FALSE(WriteFileReplacing(*folder, name, Bytes("mock"))) << name;
    EXPECT_FALSE(RemoveFile(*folder, name)) << name;
  }
  EXPECT_TRUE(fs::is_empty(dir.path()));
}

// The folder's name cannot be given to another folder while a file is being written in it.
TEST(HeldNamesTest, AFolderKeepsItsNameWhileAFileIsWritten) {
  const ScopedTempDir dir;
  const fs::path folder = dir.path() / L"captures";
  ASSERT_TRUE(fs::create_directory(folder));
  const fs::path target = folder / L"mock.csv";
  Result<ReplacingFile> file = ReplacingFile::Create(target.wstring());
  ASSERT_TRUE(file) << file.error().ToString();
  std::error_code moved;
  fs::rename(folder, dir.path() / L"moved", moved);
  EXPECT_TRUE(moved);
  EXPECT_TRUE(file->Write(Bytes("rows")));
  EXPECT_TRUE(file->Commit());
  EXPECT_EQ(TextOf(ReadFileCapped(target.wstring(), 100)), "rows");
}

// A folder the user can add files to but not list takes a file, and keeps its name meanwhile.
TEST(HeldNamesTest, AFolderThatCannotBeListedTakesAFile) {
  const ScopedTempDir dir;
  const fs::path folder = dir.path() / L"drop";
  ASSERT_TRUE(fs::create_directory(folder));
  const fs::path target = folder / L"mock.csv";
  // Everything but FILE_LIST_DIRECTORY, for the folder; full access for the files in it.
  ASSERT_NO_FATAL_FAILURE(
      SetDacl(folder, std::format(L"D:P(A;;0x1f01fe;;;{0})(A;OICIIO;FA;;;{0})", UserSid())));
  ASSERT_FALSE(ListDirectory(folder.wstring()));
  Result<ReplacingFile> file =
      ReplacingFile::Create(target.wstring(), {.readers = Readers::kUserAndAdministrators});
  ASSERT_TRUE(file) << file.error().ToString();
  std::error_code moved;
  fs::rename(folder, dir.path() / L"moved", moved);
  EXPECT_TRUE(moved);
  EXPECT_TRUE(file->CheckTarget());
  EXPECT_TRUE(file->Write(Bytes("rows")));
  EXPECT_TRUE(file->Commit());
  EXPECT_EQ(TextOf(ReadFileCapped(target.wstring(), 100)), "rows");
  ASSERT_NO_FATAL_FAILURE(SetDacl(folder, std::format(L"D:P(A;OICI;FA;;;{})", UserSid())));
}

// The repair of a folder's list reaches neither what the folder holds nor what a link in it names.
TEST(HeldNamesTest, TheOwnerOnlyRepairChangesTheFolderAlone) {
  const ScopedTempDir dir;
  const fs::path logs = dir.path() / L"logs";
  const fs::path outside = dir.path() / L"outside";
  const fs::path linked = dir.path() / L"linked.txt";
  ASSERT_TRUE(fs::create_directory(logs));
  ASSERT_TRUE(fs::create_directory(outside));
  ASSERT_TRUE(WriteFileReplacing((outside / L"below.txt").wstring(), Bytes("mock")));
  ASSERT_TRUE(WriteFileReplacing(linked.wstring(), Bytes("mock")));
  ASSERT_NO_FATAL_FAILURE(MakeJunction(logs / L"junction", outside));
  ASSERT_NE(CreateHardLinkW((logs / L"link.txt").c_str(), linked.c_str(), nullptr), FALSE);
  const std::wstring folder_before = DaclOf(outside);
  const std::wstring below_before = DaclOf(outside / L"below.txt");
  const std::wstring linked_before = DaclOf(linked);
  {
    const Result<HeldDirectory> parent = HeldDirectory::Open(dir.path().wstring());
    ASSERT_TRUE(parent);
    const Result<HeldDirectory> repaired = HeldDirectory::CreateOwnerOnly(*parent, L"logs");
    ASSERT_TRUE(repaired) << repaired.error().ToString();
  }
  EXPECT_EQ(DaclOf(logs), Spelled(std::format(L"D:P(A;OICI;FA;;;{})", UserSid())));
  EXPECT_EQ(DaclOf(outside), folder_before);
  EXPECT_EQ(DaclOf(outside / L"below.txt"), below_before);
  EXPECT_EQ(DaclOf(linked), linked_before);
  fs::remove(logs / L"junction");  // The junction, not its target.
}

// In a folder everyone can read: a new file has the short list, a file that replaces one with a
// wider list too, and one that replaces a file with a narrower list keeps that.
TEST(HeldNamesTest, ARestrictedFileIsReadByTheUserAndAdministrators) {
  const ScopedTempDir dir;
  ASSERT_NO_FATAL_FAILURE(SetDacl(dir.path(), L"D:P(A;OICI;FA;;;WD)"));
  const fs::path path = dir.path() / L"mock.csv";
  const auto write = [&path] {
    Result<ReplacingFile> file =
        ReplacingFile::Create(path.wstring(), {.readers = Readers::kUserAndAdministrators});
    ASSERT_TRUE(file) << file.error().ToString();
    EXPECT_TRUE(file->Write(Bytes("rows")));
    // The temporary file has the list from its creation.
    const Result<std::vector<DirectoryEntry>> entries = ListDirectory(path.parent_path().wstring());
    ASSERT_TRUE(entries);
    for (const DirectoryEntry& entry : *entries) {
      if (entry.name != L"mock.csv") {
        EXPECT_FALSE(DaclOf(path.parent_path() / entry.name).contains(L";;;WD)"));
      }
    }
    const Result<void> committed = file->Commit();
    EXPECT_TRUE(committed) << committed.error().ToString();
  };
  ASSERT_NO_FATAL_FAILURE(write());
  EXPECT_EQ(DaclOf(path), Restricted());

  ASSERT_NO_FATAL_FAILURE(SetDacl(path, L"D:P(A;;FA;;;WD)"));
  ASSERT_NO_FATAL_FAILURE(write());
  EXPECT_EQ(DaclOf(path), Restricted()) << "a wider list";

  const std::wstring narrow = std::format(L"D:P(A;;FA;;;{})", UserSid());
  ASSERT_NO_FATAL_FAILURE(SetDacl(path, narrow));
  ASSERT_NO_FATAL_FAILURE(write());
  EXPECT_EQ(DaclOf(path), Spelled(narrow));

  // Without the option a file has the folder's list.
  ASSERT_TRUE(WriteFileReplacing((dir.path() / L"plain.txt").wstring(), Bytes("mock")));
  EXPECT_TRUE(DaclOf(dir.path() / L"plain.txt").contains(L";;;WD)"));
}

// Each open ends with an error although the holder never answers. Without the bound it would never
// return, and the test's hang watchdog would end the run.
TEST(HeldNamesTest, AnOpenOfALockedFileEnds) {
  const ScopedTempDir dir;
  const std::wstring path = (dir.path() / L"mock.conf").wstring();
  ASSERT_TRUE(WriteFileReplacing(path, Bytes("mock")));
  const Result<HeldDirectory> folder = HeldDirectory::Open(dir.path().wstring());
  ASSERT_TRUE(folder);
  const auto code = [](const auto& result) {
    return result ? DWORD{ERROR_SUCCESS} : DWORD{result.error().code()};
  };
  constexpr DWORD kInUse = ERROR_SHARING_VIOLATION;
  {
    const LockedFile lock(path);
    ASSERT_TRUE(lock.granted()) << GetLastError();
    EXPECT_EQ(code(ReadFileCapped(path, 100)), kInUse);
    EXPECT_EQ(code(ReadFileCapped(*folder, L"mock.conf", 100)), kInUse);
    EXPECT_EQ(code(ReadFileTail(*folder, L"mock.conf", 100)), kInUse);
    EXPECT_EQ(code(OpenFile::Open(path)), kInUse);
    EXPECT_EQ(code(AppendFile::Open(*folder, L"mock.conf")), kInUse);
    EXPECT_EQ(code(RenameReplacing(*folder, {.from = L"mock.conf", .to = L"moved.conf"})), kInUse);
    EXPECT_EQ(code(RemoveFile(*folder, L"mock.conf")), kInUse);
    EXPECT_FALSE(WriteFileReplacing(*folder, L"mock.conf", Bytes("new")));
  }
  EXPECT_EQ(TextOf(ReadFileCapped(path, 100)), "mock") << "the holder is gone";
}

TEST(NtPathTest, EachKindOfFullPathHasItsNtPath) {
  EXPECT_EQ(detail::NtPathOf(LR"(C:\mock\a.csv)"), LR"(\??\C:\mock\a.csv)");
  EXPECT_EQ(detail::NtPathOf(LR"(\\mockserver\share\a.csv)"), LR"(\??\UNC\mockserver\share\a.csv)");
  EXPECT_EQ(detail::NtPathOf(LR"(\\?\C:\mock\a.csv)"), LR"(\??\C:\mock\a.csv)");
  EXPECT_EQ(detail::NtPathOf(LR"(\\?\UNC\mockserver\share)"), LR"(\??\UNC\mockserver\share)");
  EXPECT_EQ(detail::NtPathOf(LR"(\\.\pipe\mock)"), LR"(\??\pipe\mock)");
}

}  // namespace
}  // namespace qi::native
