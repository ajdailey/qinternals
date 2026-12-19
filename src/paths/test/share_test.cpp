// OnShare over NT paths, \\?\GLOBALROOT paths and Win32 paths.

#include "qi/paths/share.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <chrono>
#include <string>
#include <vector>

#include "qi/native/devices.h"
#include "qi/paths/local_devices.h"
#include "qi/test_support/remote_spellings.h"
#include "qi/test_support/result_value.h"

namespace qi::paths {
namespace {

TEST(OnShareTest, TellsARedirectorsPathInEachForm) {
  for (const wchar_t* path :
       {LR"(\Device\Mup\mockserver\share\a.dll)", LR"(\device\mup\mockserver\share\a.dll)",
        LR"(\Device\LanmanRedirector\;Z:0\mockserver\share\a.dll)",
        LR"(\??\UNC\mockserver\share\a.sys)",
        LR"(\\?\GLOBALROOT\Device\Mup\mockserver\share\a.dll)",
        LR"(\\?\globalroot\??\UNC\mockserver\share\a.dll)", LR"(\\mockserver\share\a.dll)",
        LR"(\\?\UNC\mockserver\share\a.dll)"}) {
    EXPECT_TRUE(OnShare(path)) << path;
  }
}

TEST(OnShareTest, EverySpellingOfAServerOrAPipeIsOnOne) {
  for (const wchar_t* path : test_support::kRemoteSpellings) {
    EXPECT_TRUE(OnShare(path)) << path;
  }
  EXPECT_TRUE(OnShare(LR"(mock\a.dll)")) << "a form it does not know";
  EXPECT_TRUE(OnShare(LR"(\mock\a.dll)"));
}

TEST(GlobalDrivePathTest, OnlyADrivePathIsResolvedGlobally) {
  EXPECT_EQ(GlobalDrivePath(LR"(D:\mock\a.exe)"), LR"(\\?\GLOBALROOT\GLOBAL??\D:\mock\a.exe)");
  for (const wchar_t* path : {LR"(\\mockserver\share\a.exe)", LR"(\\?\Volume{mock}\a.exe)", L""}) {
    EXPECT_EQ(GlobalDrivePath(path), path);
  }
}

// A device under \Device\ is local only as a fixed, removable or CD-ROM volume's: a redirector of
// another vendor, unknown here, counts as a share.
TEST(OnShareTest, OnlyAVolumesDeviceIsLocal) {
  int reads = 0;
  LocalDevices devices(
      [&reads] {
        ++reads;
        return std::vector<native::VolumeDevice>{
            {.device = LR"(\Device\HarddiskVolume3)", .drive_type = DRIVE_FIXED},
            {.device = LR"(\Device\HarddiskVolume9)", .drive_type = DRIVE_REMOTE},
            {.device = LR"(\Device\RamDisk1)", .drive_type = DRIVE_RAMDISK}};
      },
      std::chrono::hours(1));
  EXPECT_FALSE(OnShare(LR"(\Device\HarddiskVolume3\mock\a.dll)", devices));
  EXPECT_FALSE(OnShare(LR"(\\?\GLOBALROOT\Device\harddiskvolume3\mock\a.dll)", devices));
  EXPECT_FALSE(OnShare(LR"(\Device\RamDisk1\a.dll)", devices));
  for (const wchar_t* path :
       {LR"(\Device\HarddiskVolume9\mock\a.dll)", LR"(\Device\Mup\mockserver\share\a.dll)",
        LR"(\Device\LanmanRedirector\;Z:0\mockserver\share\a.dll)",
        LR"(\Device\WebDavRedirector\mockserver\a.dll)", LR"(\Device\NamedPipe\mock)",
        LR"(\Device\Mailslot\mock)", LR"(\Device\VBoxMiniRdr\;E:\vboxsvr\s\a.dll)",
        LR"(\Device\hgfs\;Z:\host\a.dll)", LR"(\Device\RdpDr\;:1\tsclient\C\a.dll)",
        LR"(\Device\nfsrdr\srv\a.dll)", LR"(\Device\P9Rdr\wsl\a.dll)",
        LR"(\\?\GLOBALROOT\Device\VBoxMiniRdr\;E:\vboxsvr\s\a.dll)", LR"(\Device\MupMock\a.dll)",
        LR"(\Device\HarddiskVolume3)"}) {
    EXPECT_TRUE(OnShare(path, devices)) << path;
  }
  EXPECT_EQ(reads, 1) << "read again at most once per interval";
}

TEST(OnShareTest, AFileOfThisComputerIsNotOnOne) {
  const std::wstring windows =
      test_support::ValueOf(native::WindowsDirectory()).value_or(std::wstring());
  EXPECT_FALSE(OnShare(windows + LR"(\mock.dll)"));
  EXPECT_FALSE(OnShare(LR"(\\?\)" + windows + LR"(\mock.dll)"));
  EXPECT_FALSE(OnShare(LR"(\??\)" + windows + LR"(\mock.dll)"));
  EXPECT_FALSE(OnShare(GlobalDrivePath(windows + LR"(\mock.dll)")));
  EXPECT_FALSE(OnShare(LR"(\SystemRoot\system32\mock.sys)"));
}

}  // namespace
}  // namespace qi::paths
