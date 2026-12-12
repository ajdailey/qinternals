#include "qi/test_support/emulation.h"

#include <gtest/gtest.h>

#include "qi/native/system_info.h"

namespace qi::test_support {

bool RunsEmulated() {
#if defined(_M_X64)
  const Result<native::Machine> host = native::QueryOsMachine();
  if (!host) {
    ADD_FAILURE() << "host machine: " << ::testing::PrintToString(host.error().ToString());
    return false;
  }
  return *host == native::Machine::kArm64;
#else
  return false;
#endif
}

}  // namespace qi::test_support
