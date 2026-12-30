// RemoveEmptyFolder: an empty folder goes, by its name in the held folder; one that holds anything,
// a junction, and one another program has open or locks stay.

#include <gtest/gtest.h>
#include <windows.h>
// winioctl.h needs windows.h first.
#include <wil/resource.h>
#include <winioctl.h>

#include <cstdint>
#include <filesystem>
#include <string>

#include "file_text.h"
#include "mount_point.h"
#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/native/folders.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

namespace fs = std::filesystem;
using test_support::ScopedTempDir;

[[nodiscard]] DWORD CodeOf(const Result<void>& result) {
  return result ? DWORD{ERROR_SUCCESS} : DWORD{result.error().code()};
}

[[nodiscard]] wil::unique_hfile OpenToList(const fs::path& folder, DWORD flags = 0) {
  return wil::unique_hfile(CreateFileW(
      folder.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | flags, nullptr));
}

// A read and handle opportunistic lock on a folder, never given back while the object lives.
class LockedFolder {
 public:
  explicit LockedFolder(const fs::path& path)
      : folder_(OpenToList(path, FILE_FLAG_OVERLAPPED)),
        granted_(folder_ && event_ &&
                 DeviceIoControl(folder_.get(), FSCTL_REQUEST_OPLOCK, &input_, sizeof(input_),
                                 &output_, sizeof(output_), nullptr, &request_) == FALSE &&
                 GetLastError() == ERROR_IO_PENDING) {}
  LockedFolder(const LockedFolder&) = delete;
  LockedFolder& operator=(const LockedFolder&) = delete;
  LockedFolder(LockedFolder&&) = delete;
  LockedFolder& operator=(LockedFolder&&) = delete;
  ~LockedFolder() {
    if (granted_) {
      // The request can have ended with the break; either way it no longer uses the buffers after.
      static_cast<void>(CancelIoEx(folder_.get(), &request_));
      DWORD bytes = 0;
      static_cast<void>(GetOverlappedResult(folder_.get(), &request_, &bytes, TRUE));
    }
  }

  [[nodiscard]] bool granted() const noexcept { return granted_; }

 private:
  [[nodiscard]] static OVERLAPPED Request(HANDLE event) noexcept {
    OVERLAPPED request{};
    request.hEvent = event;
    return request;
  }
  [[nodiscard]] static REQUEST_OPLOCK_OUTPUT_BUFFER Output() noexcept {
    REQUEST_OPLOCK_OUTPUT_BUFFER output{};
    output.StructureVersion = REQUEST_OPLOCK_CURRENT_VERSION;
    output.StructureLength = sizeof(output);
    return output;
  }

  wil::unique_hfile folder_;
  wil::unique_event_nothrow event_{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  OVERLAPPED request_ = Request(event_.get());
  REQUEST_OPLOCK_INPUT_BUFFER input_{
      .StructureVersion = REQUEST_OPLOCK_CURRENT_VERSION,
      .StructureLength = sizeof(REQUEST_OPLOCK_INPUT_BUFFER),
      .RequestedOplockLevel = OPLOCK_LEVEL_CACHE_READ | OPLOCK_LEVEL_CACHE_HANDLE,
      .Flags = REQUEST_OPLOCK_INPUT_FLAG_REQUEST};
  REQUEST_OPLOCK_OUTPUT_BUFFER output_ = Output();
  bool granted_;
};

TEST(EmptyFolderTest, OnlyAnEmptyFolderIsRemoved) {
  const ScopedTempDir dir;
  const fs::path outside = dir.path() / L"outside";
  ASSERT_TRUE(fs::create_directory(outside));
  ASSERT_TRUE(fs::create_directory(dir.path() / L"empty"));
  ASSERT_TRUE(fs::create_directory(dir.path() / L"full"));
  ASSERT_TRUE(fs::create_directory(dir.path() / L"mount"));
  ASSERT_TRUE(WriteFileReplacing((dir.path() / L"full" / L"mock.txt").wstring(), Bytes("mock")));
  ASSERT_TRUE(WriteFileReplacing((dir.path() / L"mock.txt").wstring(), Bytes("mock")));
  ASSERT_EQ(SetMountPoint({.folder = dir.path() / L"mount", .target = outside}),
            DWORD{ERROR_SUCCESS});
  {
    const Result<HeldDirectory> parent = HeldDirectory::Open(dir.path().wstring());
    ASSERT_TRUE(parent) << parent.error().ToString();
    EXPECT_EQ(CodeOf(RemoveEmptyFolder(*parent, L"empty")), DWORD{ERROR_SUCCESS});
    EXPECT_EQ(CodeOf(RemoveEmptyFolder(*parent, L"empty")), DWORD{ERROR_FILE_NOT_FOUND});
    EXPECT_EQ(CodeOf(RemoveEmptyFolder(*parent, L"full")), DWORD{ERROR_DIR_NOT_EMPTY});
    EXPECT_EQ(CodeOf(RemoveEmptyFolder(*parent, L"mount")), DWORD{ERROR_REPARSE_POINT_ENCOUNTERED});
    EXPECT_FALSE(RemoveEmptyFolder(*parent, L"mock.txt"));
    EXPECT_EQ(CodeOf(RemoveEmptyFolder(*parent, LR"(full\..)")), DWORD{ERROR_INVALID_NAME});
  }
  EXPECT_FALSE(fs::exists(dir.path() / L"empty"));
  EXPECT_TRUE(fs::exists(dir.path() / L"full" / L"mock.txt"));
  EXPECT_TRUE(fs::exists(dir.path() / L"mock.txt"));
  EXPECT_TRUE(fs::exists(outside));
  ClearMountPoint(dir.path() / L"mount");
}

// The held folder is made a mount point: the folder of that name in its target stays.
TEST(EmptyFolderTest, TheNameIsInTheHeldFolder) {
  const ScopedTempDir dir;
  const fs::path outside = dir.path() / L"outside";
  const fs::path cache = dir.path() / L"cache";
  ASSERT_TRUE(fs::create_directories(outside / L"theirs"));
  ASSERT_TRUE(fs::create_directory(cache));
  {
    const Result<HeldDirectory> held = HeldDirectory::Open(cache.wstring());
    ASSERT_TRUE(held) << held.error().ToString();
    ASSERT_EQ(SetMountPoint({.folder = cache, .target = outside}), DWORD{ERROR_SUCCESS});
    EXPECT_FALSE(RemoveEmptyFolder(*held, L"theirs"));
  }
  EXPECT_TRUE(fs::exists(outside / L"theirs"));
  ClearMountPoint(cache);
}

// The call ends although the holder of the lock never answers. If it waited, the test's hang
// watchdog would end the run.
TEST(EmptyFolderTest, AFolderAnotherProgramHasOpenStays) {
  const ScopedTempDir dir;
  const fs::path folder = dir.path() / L"mock.pdb";
  ASSERT_TRUE(fs::create_directory(folder));
  const Result<HeldDirectory> parent = HeldDirectory::Open(dir.path().wstring());
  ASSERT_TRUE(parent) << parent.error().ToString();
  {
    const wil::unique_hfile reader = OpenToList(folder);
    ASSERT_TRUE(reader);
    EXPECT_EQ(CodeOf(RemoveEmptyFolder(*parent, L"mock.pdb")), DWORD{ERROR_SHARING_VIOLATION});
  }
  {
    const LockedFolder lock(folder);
    ASSERT_TRUE(lock.granted()) << GetLastError();
    EXPECT_EQ(CodeOf(RemoveEmptyFolder(*parent, L"mock.pdb")), DWORD{ERROR_SHARING_VIOLATION});
  }
  EXPECT_TRUE(fs::exists(folder));
  EXPECT_EQ(CodeOf(RemoveEmptyFolder(*parent, L"mock.pdb")), DWORD{ERROR_SUCCESS});
  EXPECT_FALSE(fs::exists(folder));
}

}  // namespace
}  // namespace qi::native
