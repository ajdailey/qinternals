// Planted: a core test executable imports user32. The declaration bypasses NOUSER and the
// pragma adds the import library, so the build succeeds and only check-mvc.ps1 fails it.

#include <gtest/gtest.h>

#pragma comment(lib, "user32.lib")

extern "C" __declspec(dllimport) int __stdcall MessageBeep(unsigned int type);

namespace qi::planted {
namespace {

TEST(PlantedImportTest, CallsUser32) { EXPECT_NE(MessageBeep(0), 0); }

}  // namespace
}  // namespace qi::planted
