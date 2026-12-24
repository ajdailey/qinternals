// The ProcessesController tests' fixture: the controller over a ManualDispatcher, fake services and
// a fake view.

#pragma once

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "counters_fakes.h"
#include "dotnet_fakes.h"
#include "fakes.h"
#include "files_fakes.h"
#include "qi/common/process_key.h"
#include "qi/controllers/processes_controller.h"
#include "qi/controllers/signatures_controller.h"
#include "qi/history/published.h"
#include "qi/services/settings_service.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/system_snapshot.h"
#include "qi/test_support/manual_dispatcher.h"
#include "shell_fakes.h"

namespace qi::controllers {

inline constexpr std::uint32_t kErrorAccessDenied = 5;
inline constexpr const wchar_t* kMockSid = L"S-1-5-21-0-0-0-2";
inline constexpr ProcessKey kMockProcess{.pid = 100, .create_time = 1000};
inline constexpr ProcessKey kOtherProcess{.pid = 200, .create_time = 2000};

// A pair at `ticks` whose process snapshot holds `keys`.
[[nodiscard]] inline history::Latest Pair(std::uint64_t ticks,
                                          const std::vector<ProcessKey>& keys = {}) {
  auto processes = std::make_shared<snapshot::ProcessSnapshot>();
  for (const ProcessKey& key : keys) {
    snapshot::ProcessRow row;
    row.key = key;
    processes->rows.push_back(row);
  }
  return history::Latest{.processes = processes,
                         .system = std::make_shared<const snapshot::SystemSnapshot>(),
                         .ticks = ticks};
}

class ProcessesControllerTest : public ::testing::Test {
 protected:
  void TearDown() override {
    EXPECT_EQ(check_.TakeViolations(), std::vector<std::string>{}) << "calls off the test thread";
  }

  [[nodiscard]] test_support::ManualDispatcher& dispatcher() noexcept { return dispatcher_; }
  [[nodiscard]] FakeProcessService& service() noexcept { return service_; }
  [[nodiscard]] FakeProcessesView& view() noexcept { return view_; }
  [[nodiscard]] FakeSettingsService& settings() noexcept { return settings_; }
  [[nodiscard]] FakeDotNetService& dot_net() noexcept { return dot_net_; }
  [[nodiscard]] FakeFileFactsService& files() noexcept { return files_; }
  [[nodiscard]] SignaturesController& signatures() noexcept { return signatures_; }
  [[nodiscard]] FakeNotices& notices() noexcept { return notices_; }
  [[nodiscard]] FakeCountersService& counters() noexcept { return counters_; }
  [[nodiscard]] FakeDiskCountersService& disk_counters() noexcept { return disk_counters_; }
  // The controller under test, made on the first call.
  [[nodiscard]] ProcessesController& controller() {
    if (!controller_) {
      controller_.emplace(service_, dot_net_, files_, counters_, disk_counters_, settings_,
                          signatures_, notices_, view_,
                          snapshot::PseudoRowNames{.idle = L"mock idle", .interrupts = L"mock dpc"},
                          kMockSid);
    }
    return *controller_;
  }
  void DestroyController() { controller_.reset(); }
  // Publishes `latest` and completes the arrangement it starts.
  void ShowPair(const history::Latest& latest) {
    service_.Publish(latest);
    dispatcher_.Drain();
    EXPECT_TRUE(service_.CompleteArrange());
    dispatcher_.Drain();
  }

 private:
  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  FakeProcessService service_{check_, dispatcher_};
  FakeDotNetService dot_net_{check_, dispatcher_};
  FakeSettingsService settings_{check_, services::ThemeChoice::kLight};
  FakeNotices notices_{check_};
  FakeFileFactsService files_{check_, dispatcher_};
  FakeCountersService counters_{check_, dispatcher_};
  FakeDiskCountersService disk_counters_{check_, dispatcher_};
  FakeSignaturesView signatures_view_{check_};
  SignaturesController signatures_{files_, settings_, notices_, signatures_view_,
                                   MockVerdictWords()};
  FakeProcessesView view_{check_};
  std::optional<ProcessesController> controller_;
};

}  // namespace qi::controllers
