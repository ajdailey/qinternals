#pragma once

namespace qi::test_support {

// Whether this is an x64 build running emulated on ARM64 Windows, where native::MakeStackCapture
// returns the unavailable capture. Fails the test (ADD_FAILURE) and returns false when the host
// machine cannot be read.
[[nodiscard]] bool RunsEmulated();

}  // namespace qi::test_support
