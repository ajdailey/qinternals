// OnShare over NT paths, \\?\GLOBALROOT paths and Win32 paths.

#include "qi/paths/share.h"

#include <gtest/gtest.h>

#include <string>

#include "qi/native/devices.h"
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

TEST(OnShareTest, AFileOfThisComputerIsNotOnOne) {
  const std::wstring windows =
      test_support::ValueOf(native::WindowsDirectory()).value_or(std::wstring());
  EXPECT_FALSE(OnShare(windows + LR"(\mock.dll)"));
  EXPECT_FALSE(OnShare(LR"(\\?\)" + windows + LR"(\mock.dll)"));
  EXPECT_FALSE(OnShare(LR"(\??\)" + windows + LR"(\mock.dll)"));
  EXPECT_FALSE(OnShare(LR"(\Device\HarddiskVolume3\mock\a.dll)"));
  EXPECT_FALSE(OnShare(LR"(\Device\MupMock\a.dll)")) << "another device";
  EXPECT_FALSE(OnShare(LR"(\\?\GLOBALROOT\Device\HarddiskVolume3\mock\a.dll)"));
  EXPECT_FALSE(OnShare(LR"(\SystemRoot\system32\mock.sys)"));
}

}  // namespace
}  // namespace qi::paths
