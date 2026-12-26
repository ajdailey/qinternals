// DotNetDetector through fakes: each loader module and export that is evidence, the 32-bit list, a
// process that refuses the read, one whose PID was reused, an unreadable image and the cache; and
// on this system, an image file's exports and this process, which runs no .NET.

#include "qi/snapshot/dotnet_detector.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "fake_sources.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/native/modules.h"
#include "qi/native/probes.h"
#include "qi/native/processes.h"
#include "qi/snapshot/dotnet.h"
#include "qi/workers/process_reads.h"

namespace qi::snapshot {
namespace {

constexpr std::uint32_t kErrorFileNotFound = 2;
constexpr std::uint32_t kErrorInvalidParameter = 87;
constexpr const wchar_t* kImage = L"C:\\mock\\a.exe";
constexpr ProcessKey kMock{.pid = kMockPid, .create_time = kFirstCreate};

[[nodiscard]] native::LoaderModuleList ListOf(
    const std::vector<std::wstring>& names,
    native::LoaderListEnd end = native::LoaderListEnd::kComplete) {
  native::LoaderModuleList list{.modules = {}, .end = end};
  for (const std::wstring& name : names) {
    native::LoaderModule module;
    module.name = name;
    list.modules.push_back(std::move(module));
  }
  return list;
}

// What the fakes answer.
struct FakeRuntime {
  native::LoaderLists lists{.native = ListOf({L"mock.exe", L"ntdll.dll"}), .wow64 = std::nullopt};
  native::FileStamp stamp{.size = 1, .last_write = 1};
  Result<std::vector<std::string>> exports = std::vector<std::string>();
  int walks = 0;
  std::stop_token stop;  // The last walk's.
  int reads = 0;
};

class FakeWalk final : public LoaderWalk {
 public:
  explicit FakeWalk(std::shared_ptr<FakeRuntime> runtime) : runtime_(std::move(runtime)) {}
  [[nodiscard]] native::LoaderLists Read(std::uint32_t /*pid*/,
                                         const std::stop_token& stop) override {
    ++runtime_->walks;
    runtime_->stop = stop;
    return runtime_->lists;
  }

 private:
  std::shared_ptr<FakeRuntime> runtime_;
};

class FakeExports final : public ImageExports {
 public:
  explicit FakeExports(std::shared_ptr<FakeRuntime> runtime) : runtime_(std::move(runtime)) {}
  [[nodiscard]] Result<native::FileStamp> Stamp(const std::wstring& /*path*/) override {
    return runtime_->stamp;
  }
  [[nodiscard]] Result<std::vector<std::string>> Names(const std::wstring& /*path*/) override {
    ++runtime_->reads;
    return runtime_->exports;
  }

 private:
  std::shared_ptr<FakeRuntime> runtime_;
};

// kMock alone.
[[nodiscard]] std::shared_ptr<FakeSystem> MockSystem() {
  auto mock = std::make_shared<FakeSystem>();
  mock->create_times = {{kMockPid, kFirstCreate}};
  return mock;
}

[[nodiscard]] DotNetDetector DetectorOver(const std::shared_ptr<FakeSystem>& processes,
                                          const std::shared_ptr<FakeRuntime>& answers) {
  return DotNetDetector({.opener = std::make_unique<FakeOpener>(processes),
                         .loader = std::make_unique<FakeWalk>(answers),
                         .exports = std::make_unique<FakeExports>(answers)});
}

class DotNetDetectorTest : public ::testing::Test {
 protected:
  [[nodiscard]] FakeRuntime& runtime() noexcept { return *runtime_; }
  [[nodiscard]] FakeSystem& system() noexcept { return *system_; }
  [[nodiscard]] Result<bool> Detect(const ProcessKey& process = kMock,
                                    const std::stop_token& stop = {}) {
    return detector_.Detect({.process = process, .image_path = kImage}, stop);
  }

 private:
  std::shared_ptr<FakeRuntime> runtime_ = std::make_shared<FakeRuntime>();
  std::shared_ptr<FakeSystem> system_ = MockSystem();
  DotNetDetector detector_ = DetectorOver(system_, runtime_);
};

TEST_F(DotNetDetectorTest, EachRuntimeModuleIsEvidence) {
  EXPECT_EQ(Detect(), Result<bool>(false));
  for (const wchar_t* name : {L"clr.dll", L"coreclr.dll", L"CoreCLR.DLL"}) {
    runtime().lists.native = ListOf({L"mock.exe", name});
    EXPECT_EQ(Detect(), Result<bool>(true)) << std::wstring(name);
  }
  for (const wchar_t* name : {L"clrjit.dll", L"myclr.dll", L"mscoree.dll"}) {
    runtime().lists.native = ListOf({L"mock.exe", name});
    EXPECT_EQ(Detect(), Result<bool>(false)) << std::wstring(name);
  }
  EXPECT_EQ(system().open_handles, 0U);
}

// A 32-bit process's runtime is in its PEB32 list alone.
TEST_F(DotNetDetectorTest, TheWow64ListCounts) {
  runtime().lists.wow64 = ListOf({L"mock.exe", L"clr.dll"});
  EXPECT_EQ(Detect(), Result<bool>(true));
  runtime().lists.wow64 = ListOf({L"mock.exe"});
  EXPECT_EQ(Detect(), Result<bool>(false));
  runtime().lists.wow64 = std::unexpected(Error::Win32(kErrorNotSupported, L"mock WOW64"));
  EXPECT_FALSE(Detect()) << "unknown without the 32-bit list";
}

TEST_F(DotNetDetectorTest, EachMarkerExportIsEvidence) {
  for (const char* name : {"DotNetRuntimeInfo", "DotNetRuntimeDebugHeader"}) {
    const auto marked = std::make_shared<FakeRuntime>();
    marked->exports = std::vector<std::string>{"MockExport", name};
    DotNetDetector detector = DetectorOver(MockSystem(), marked);
    EXPECT_EQ(detector.Detect({.process = kMock, .image_path = kImage}, std::stop_token()),
              Result<bool>(true))
        << name;
    EXPECT_FALSE(detector.Detect({.process = kMock, .image_path = {}}, std::stop_token()))
        << "unknown without the path";
  }
}

// The path's own error says why the image was not read; a runtime in a list needs no image.
TEST_F(DotNetDetectorTest, APathThatWasNotReadKeepsItsError) {
  const Error denied = Error::Win32(kErrorAccessDenied, L"mock path");
  DotNetDetector detector = DetectorOver(MockSystem(), std::make_shared<FakeRuntime>());
  const DotNetQuery query{.process = kMock, .image_path = std::unexpected(denied)};
  EXPECT_EQ(detector.Detect(query, std::stop_token()), Result<bool>(std::unexpected(denied)));
  const auto listed = std::make_shared<FakeRuntime>();
  listed->lists.native = ListOf({L"mock.exe", L"coreclr.dll"});
  DotNetDetector with_runtime = DetectorOver(MockSystem(), listed);
  EXPECT_EQ(with_runtime.Detect(query, std::stop_token()), Result<bool>(true));
}

// A process that refuses the read is unknown, unless its image is marked.
TEST_F(DotNetDetectorTest, ARefusedProcessIsUnknown) {
  runtime().lists.native = std::unexpected(Error::Win32(kErrorAccessDenied, L"mock VM_READ"));
  const Result<bool> refused = Detect();
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code(), kErrorAccessDenied);
  system().denied = {{kMockPid, kErrorAccessDenied}};
  EXPECT_FALSE(Detect()) << "the open itself refused";

  const auto marked = std::make_shared<FakeRuntime>();
  marked->lists.native = std::unexpected(Error::Win32(kErrorAccessDenied, L"mock VM_READ"));
  marked->exports = std::vector<std::string>{"DotNetRuntimeInfo"};
  DotNetDetector detector = DetectorOver(MockSystem(), marked);
  EXPECT_EQ(detector.Detect({.process = kMock, .image_path = kImage}, std::stop_token()),
            Result<bool>(true));
}

// A list that stopped early is evidence only of what it holds.
TEST_F(DotNetDetectorTest, AnIncompleteListIsUnknownUnlessItHoldsTheRuntime) {
  runtime().lists.native = ListOf({L"mock.exe"}, native::LoaderListEnd::kChanged);
  EXPECT_FALSE(Detect());
  runtime().lists.native = ListOf({L"mock.exe", L"clr.dll"}, native::LoaderListEnd::kChanged);
  EXPECT_EQ(Detect(), Result<bool>(true));
}

TEST_F(DotNetDetectorTest, AReusedPidIsNotRead) {
  const Result<bool> reused = Detect({.pid = kMockPid, .create_time = kSecondCreate});
  ASSERT_FALSE(reused);
  EXPECT_EQ(reused.error().code(), kErrorInvalidParameter);
  EXPECT_EQ(runtime().walks, 0);
}

TEST_F(DotNetDetectorTest, TheLoaderWalkIsGivenTheStopToken) {
  const std::stop_source stop;
  EXPECT_TRUE(Detect(kMock, stop.get_token()));
  EXPECT_EQ(runtime().stop, stop.get_token());
}

// A file changed in place is read again: an update can turn a program into a .NET one.
TEST_F(DotNetDetectorTest, AChangedImageIsReadAgain) {
  EXPECT_EQ(Detect(), Result<bool>(false));
  runtime().exports = std::vector<std::string>{"DotNetRuntimeDebugHeader"};
  EXPECT_EQ(Detect(), Result<bool>(false)) << "the same file";
  ++runtime().stamp.last_write;
  EXPECT_EQ(Detect(), Result<bool>(true)) << "written since";
  runtime().exports = std::vector<std::string>();
  ++runtime().stamp.size;
  EXPECT_EQ(Detect(), Result<bool>(false)) << "another size";
  EXPECT_EQ(runtime().reads, 3);
}

// An image is read once per path; a failed read is tried again.
TEST_F(DotNetDetectorTest, AnImageIsReadOnceUnlessTheReadFailed) {
  runtime().exports = std::unexpected(Error::Win32(kErrorFileNotFound, L"mock image"));
  const Result<bool> failed = Detect();
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error().code(), kErrorFileNotFound);
  runtime().exports = std::vector<std::string>{"MockExport"};
  EXPECT_EQ(Detect(), Result<bool>(false));
  EXPECT_EQ(Detect(), Result<bool>(false));
  EXPECT_EQ(runtime().reads, 2);
  EXPECT_EQ(runtime().walks, 3) << "the loader lists every time";
}

TEST(FileImageExportsTest, ReadsTheExportsOfASystemLibrary) {
  std::array<wchar_t, MAX_PATH> system{};
  ASSERT_GT(GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size())), 0U);
  const std::wstring folder(system.data());
  FileImageExports exports;
  const auto names = exports.Names(folder + L"\\kernel32.dll");
  ASSERT_TRUE(names) << names.error().ToString();
  EXPECT_TRUE(std::ranges::contains(*names, "CreateFileW"));
  const auto none = exports.Names(folder + L"\\cmd.exe");
  ASSERT_TRUE(none) << none.error().ToString();
  EXPECT_FALSE(std::ranges::contains(*none, "DotNetRuntimeInfo"));
  const auto share = exports.Names(L"\\\\mockserver\\share\\a.exe");
  ASSERT_FALSE(share);
  EXPECT_EQ(share.error().code(), kErrorNotSupported) << "unread";
}

TEST(DotNetDetectorSystemTest, ThisProcessRunsNoDotNet) {
  const std::unique_ptr<DotNetDetector> detector =
      MakeDotNetDetector(native::RunProbes(), std::make_shared<workers::DirectProcessReads>());
  const native::ProcessHandle self = native::ProcessHandle::Current();
  const auto times = self.Times();
  const auto path = self.ImagePath();
  ASSERT_TRUE(times && path);
  const Result<bool> result =
      detector->Detect({.process = {.pid = GetCurrentProcessId(), .create_time = times->create},
                        .image_path = *path},
                       std::stop_token());
  ASSERT_TRUE(result) << result.error().ToString();
  EXPECT_FALSE(*result);
}

}  // namespace
}  // namespace qi::snapshot
