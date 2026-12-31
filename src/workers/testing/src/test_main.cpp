// main() for QInternals test executables: GoogleTest with a HangWatchdog armed for each test.
// --qi_hang_seconds=<n> sets the limit (kDefaultHangLimit otherwise).

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

#include "qi/native/symbol_helper.h"
#include "qi/test_main/hang_watchdog.h"

namespace {

constexpr std::string_view kHangSecondsFlag = "--qi_hang_seconds=";
constexpr std::chrono::seconds kDefaultHangLimit{120};
constexpr std::size_t kMaxDigits = 6;
constexpr std::chrono::seconds::rep kBase = 10;

// Arms the watchdog for each test.
class WatchdogListener final : public ::testing::EmptyTestEventListener {
 public:
  explicit WatchdogListener(qi::test_main::HangWatchdog& watchdog) noexcept
      : watchdog_(&watchdog) {}

  void OnTestStart(const ::testing::TestInfo& info) override {
    watchdog_->Arm(std::string(info.test_suite_name()) + "." + info.name());
  }
  void OnTestEnd(const ::testing::TestInfo& /*info*/) override { watchdog_->Disarm(); }

 private:
  qi::test_main::HangWatchdog* watchdog_;
};

// The value of --qi_hang_seconds=<n>, or 120 s without a valid one.
[[nodiscard]] std::chrono::seconds HangLimit(std::span<char*> args) {
  std::chrono::seconds::rep seconds = kDefaultHangLimit.count();
  for (const char* arg : args) {
    const std::string_view text(arg);
    if (!text.starts_with(kHangSecondsFlag)) {
      continue;
    }
    const std::string_view value = text.substr(kHangSecondsFlag.size());
    std::chrono::seconds::rep parsed = 0;
    bool valid = !value.empty() && value.size() <= kMaxDigits;
    for (const char c : value) {
      valid = valid && c >= '0' && c <= '9';
      parsed = parsed * kBase + (c - '0');
    }
    if (valid && parsed > 0) {
      seconds = parsed;
    }
  }
  return std::chrono::seconds(seconds);
}

}  // namespace

int main(int argc, char** argv) {
  // As the programs do: a test's symbol engine starts this executable as its helper.
  if (const std::optional<int> helper = qi::native::RunSymbolHelperWhenAsked()) {
    return *helper;
  }
  ::testing::InitGoogleTest(&argc, argv);
  qi::test_main::HangWatchdog watchdog(HangLimit(std::span(argv, static_cast<std::size_t>(argc))));
  // GoogleTest owns and deletes the listener.
  ::testing::UnitTest::GetInstance()->listeners().Append(
      std::make_unique<WatchdogListener>(watchdog).release());
  return RUN_ALL_TESTS();
}
