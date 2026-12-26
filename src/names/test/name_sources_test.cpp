// TerminableNameQuery's device-name fallback, with a refused name query injected through
// ObjectNameCall and the real NtQueryInformationFile on this process's own handles.

#include "qi/names/name_sources.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <bit>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "qi/names/handle_name.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::names {
namespace {

using test_support::HandleCountGuard;
using test_support::RecordingLogSink;

constexpr std::optional<std::int64_t> kUnchanged = 0;
constexpr auto kStatusObjectPathInvalid = std::bit_cast<std::int32_t>(0xC0000039U);
constexpr std::wstring_view kNameOperation = L"NtQueryObject(ObjectNameInformation)";

// A name query that fails with STATUS_OBJECT_PATH_INVALID, refused by the driver or not.
class FailingNameCall final : public ObjectNameCall {
 public:
  explicit FailingNameCall(bool refused) : refused_(refused) {}
  void Run(void* /*handle*/) noexcept override {}
  [[nodiscard]] Result<std::wstring> Name() const override {
    return std::unexpected(Error::NtStatus(kStatusObjectPathInvalid, std::wstring(kNameOperation)));
  }
  [[nodiscard]] bool RefusedByDriver() const noexcept override { return refused_; }

 private:
  bool refused_;
};

// Counts its runs; Name fails.
class CountingDeviceNames final : public DeviceNameFallback {
 public:
  explicit CountingDeviceNames(int& runs) : runs_(&runs) {}
  void Run(void* /*file*/) noexcept override { ++*runs_; }
  [[nodiscard]] Result<std::wstring> Name() const override {
    return std::unexpected(Error::Win32(ERROR_INVALID_FUNCTION, L"mock device name"));
  }

 private:
  int* runs_;
};

// Waits for the event it is given, which nothing sets.
class HeldNameCall final : public ObjectNameCall {
 public:
  void Run(void* event) noexcept override { WaitForSingleObject(event, INFINITE); }
  [[nodiscard]] Result<std::wstring> Name() const override { return std::wstring(); }
  [[nodiscard]] bool RefusedByDriver() const noexcept override { return false; }
};

[[nodiscard]] wil::unique_hfile OpenDevice(const wchar_t* path) {
  return wil::unique_hfile(CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       nullptr, OPEN_EXISTING, 0, nullptr));
}

class NameSourcesTest : public ::testing::Test {
 protected:
  // One device query on the pipe root before each test's guard: a first use can keep a handle for
  // the process life (Delta 1 without it, 26100).
  void SetUp() override {
    const wil::unique_hfile pipes = OpenDevice(L"\\\\.\\pipe\\");
    ASSERT_TRUE(pipes);
    static_cast<void>(Query(true, std::make_unique<NtDeviceNameFallback>(), pipes.get()));
  }
  void TearDown() override { workers_.Shutdown(workers::Trigger::kRunEnd); }

  [[nodiscard]] HandleName Query(bool refused, std::unique_ptr<DeviceNameFallback> devices,
                                 void* handle) {
    TerminableNameQuery query(*worker_, [refused, &devices] {
      return TerminableNameQuery::Calls{.names = std::make_unique<FailingNameCall>(refused),
                                        .devices = std::move(devices)};
    });
    return query.Query(handle);
  }
  [[nodiscard]] workers::TerminableWorker& worker() noexcept { return *worker_; }
  [[nodiscard]] RecordingLogSink& log() noexcept { return log_; }

 private:
  RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  workers::TerminableWorker* worker_ = &workers_.Terminable(L"names");
};

TEST_F(NameSourcesTest, ARefusedFileIsNamedByItsDevice) {
  const HandleCountGuard guard;
  {
    const wil::unique_hfile pipes = OpenDevice(L"\\\\.\\pipe\\");
    const wil::unique_hfile null_device = OpenDevice(L"\\\\.\\NUL");
    ASSERT_TRUE(pipes && null_device);
    EXPECT_EQ(
        Query(true, std::make_unique<NtDeviceNameFallback>(), pipes.get()),
        (HandleName{.name = L"\\Device\\NamedPipe", .reason = NameReason::kNone, .detail = {}}));
    EXPECT_EQ(Query(true, std::make_unique<NtDeviceNameFallback>(), null_device.get()),
              (HandleName{.name = L"\\Device\\Null", .reason = NameReason::kNone, .detail = {}}));
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST_F(NameSourcesTest, ARefusalKeepsTheNameErrorWhenTheDeviceNameFails) {
  const HandleCountGuard guard;
  {
    const wil::unique_handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const wil::unique_hfile pipes = OpenDevice(L"\\\\.\\pipe\\");
    ASSERT_TRUE(event && pipes);
    // Not a file object: NtQueryInformationFile fails.
    const HandleName not_file = Query(true, std::make_unique<NtDeviceNameFallback>(), event.get());
    EXPECT_EQ(not_file.reason, NameReason::kFailed);
    EXPECT_TRUE(not_file.detail.contains(kNameOperation)) << not_file.detail;
    // The probe failed.
    const HandleName unavailable =
        Query(true, std::make_unique<UnavailableDeviceNameFallback>(L"mock reason"), pipes.get());
    EXPECT_EQ(unavailable.reason, NameReason::kFailed);
    EXPECT_TRUE(unavailable.detail.contains(kNameOperation)) << unavailable.detail;
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST_F(NameSourcesTest, AQueryWithADeadlineOfItsOwnEndsAtIt) {
  constexpr std::chrono::milliseconds kShort{20};
  const wil::unique_handle never(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  ASSERT_TRUE(never);
  TerminableNameQuery query(
      worker(),
      [] {
        return TerminableNameQuery::Calls{
            .names = std::make_unique<HeldNameCall>(),
            .devices = std::make_unique<UnavailableDeviceNameFallback>(L"mock")};
      },
      kShort);
  EXPECT_EQ(query.Query(never.get()).reason, NameReason::kPendingIo);
  EXPECT_EQ(log().Count(L"after 20 ms"), 1U);
}

TEST_F(NameSourcesTest, AFailureNotRefusedByTheDriverRunsNoDeviceQuery) {
  const HandleCountGuard guard;
  {
    const wil::unique_hfile pipes = OpenDevice(L"\\\\.\\pipe\\");
    ASSERT_TRUE(pipes);
    int runs = 0;
    const HandleName name = Query(false, std::make_unique<CountingDeviceNames>(runs), pipes.get());
    EXPECT_EQ(runs, 0);
    EXPECT_EQ(name.reason, NameReason::kFailed);
    EXPECT_EQ(Query(true, std::make_unique<CountingDeviceNames>(runs), pipes.get()).reason,
              NameReason::kFailed);
    EXPECT_EQ(runs, 1);
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

}  // namespace
}  // namespace qi::names
