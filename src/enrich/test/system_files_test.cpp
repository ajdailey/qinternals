// The Enricher over this system's files in cache-only mode, which makes no network request: a
// system program, the shipped dbghelp.dll and an unsigned image the test writes.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "enricher_fakes.h"
#include "image_compare.h"
#include "image_regions.h"
#include "pe_builder.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_facts.h"
#include "qi/enrich/file_source.h"
#include "qi/native/devices.h"
#include "qi/native/modules.h"
#include "qi/native/open_file.h"
#include "qi/native/process_image.h"
#include "qi/native/processes.h"
#include "qi/native/signatures.h"
#include "qi/native/symbols.h"
#include "qi/native/system_calls.h"
#include "qi/native/system_info.h"
#include "qi/native/testing/module_fixtures.h"
#include "qi/paths/file_identity.h"
#include "qi/pe/pe_image.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/result_value.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/test_support/suspended_child.h"
#include "qi/workers/process_reads.h"
#include "qi/workers/workers.h"

namespace qi::enrich {
namespace {

using test_support::ValueOf;

class SystemFilesTest : public ::testing::Test {
 protected:
  void TearDown() override { workers_.Shutdown(workers::Trigger::kRunEnd); }

  // The facts of the file at `path`; empty ones after a test failure.
  [[nodiscard]] FileFacts FactsOf(const std::filesystem::path& path) {
    return FactsOf(FileTarget{.path = path.wstring()});
  }
  [[nodiscard]] FileFacts FactsOf(const FileTarget& target) {
    const std::wstring& path = target.path;
    test::Answer answer;
    static_cast<void>(enricher_.Request({.file = target,
                                         .signature = true,
                                         .version = true,
                                         .mode = native::RevocationMode::kCacheOnly,
                                         .priority = workers::Priority::kNormal},
                                        answer.Done()));
    const std::shared_ptr<const FileFacts> facts = answer.Wait();
    if (!facts) {
      ADD_FAILURE() << "no facts of " << path;
      return {};
    }
    return *facts;
  }
  [[nodiscard]] workers::Workers& workers() noexcept { return workers_; }

 private:
  test_support::RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  Enricher enricher_{
      workers_, std::make_shared<SystemFiles>(std::make_shared<workers::DirectProcessReads>())};
};

void WriteUnsignedImage(const std::filesystem::path& path) {
  const pe::testing::Bytes image = pe::testing::BuildImage(pe::testing::MockImageSpec());
  std::string text(image.size(), '\0');
  std::ranges::transform(image, text.begin(), [](std::byte b) { return static_cast<char>(b); });
  std::ofstream(path, std::ios::binary) << text;
}

// Whether the verdict is one a good signature gets from the cache alone.
[[nodiscard]] bool IsGood(const Signature& signature) {
  return signature.verdict == Verdict::kVerified ||
         signature.verdict == Verdict::kRevocationUnknown;
}

TEST_F(SystemFilesTest, ASystemProgram) {
  const FileFacts facts =
      FactsOf(std::filesystem::path(ValueOf(native::WindowsDirectory()).value_or(std::wstring())) /
              L"System32" / L"cmd.exe");
  EXPECT_TRUE(IsGood(test::SignatureIn(facts))) << std::hex << test::SignatureIn(facts).code;
  EXPECT_TRUE(test::SignatureIn(facts).catalog);
  EXPECT_EQ(test::SignatureIn(facts).signer, L"Microsoft Windows");
  const VersionFacts version = test::VersionIn(facts);
  EXPECT_EQ(version.company, L"Microsoft Corporation");
  EXPECT_FALSE(version.description.empty());
  EXPECT_TRUE(version.file_version.starts_with(L"10.0.")) << version.file_version;
}

TEST_F(SystemFilesTest, AShippedDll) {
  const FileFacts facts =
      FactsOf(std::filesystem::path(ValueOf(native::ExecutableFolder()).value_or(std::wstring())) /
              native::kDbgHelpFile);
  EXPECT_TRUE(IsGood(test::SignatureIn(facts))) << std::hex << test::SignatureIn(facts).code;
  EXPECT_FALSE(test::SignatureIn(facts).catalog);
  EXPECT_EQ(test::VersionIn(facts).company, L"Microsoft Corporation");
}

// What Windows reports of a file with signature data.
[[nodiscard]] native::SignatureFacts RawFactsOf(const std::filesystem::path& path) {
  return ValueOf(native::OpenFile::Open(path.wstring()).and_then([](const native::OpenFile& file) {
           return native::ReadSignature(file, native::RevocationMode::kCacheOnly,
                                        native::SignatureData::kPresent);
         }))
      .value_or(native::SignatureFacts{});
}

[[nodiscard]] std::string BytesOf(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// A file signed in a catalog, with a certificate table that holds no signature put at its end: the
// catalog still lists it, since its hash leaves the table out.
TEST_F(SystemFilesTest, ACatalogDecidesForAFileWhoseCertificateTableDoesNotDecode) {
  std::string bytes =
      BytesOf(std::filesystem::path(ValueOf(native::WindowsDirectory()).value_or(std::wstring())) /
              L"System32" / L"cmd.exe");
  const Result<pe::ImageHeaders> headers = pe::ParseHeaders(std::as_bytes(std::span(bytes)));
  ASSERT_TRUE(headers) << headers.error().ToString();
  ASSERT_TRUE(headers->pe32_plus);
  ASSERT_EQ(headers->certificate_table.size, 0U);
  constexpr std::size_t kLfanewField = 0x3C;
  // Past the PE signature and the file header: entry 4 of a PE32+ image's data directories.
  constexpr std::size_t kCertificateEntry = 4 + 20 + 112 + (4 * 8);
  constexpr std::uint32_t kTableBytes = 0x100;
  const auto put = [&bytes](std::size_t at, std::uint32_t value) {
    std::memcpy(std::span(bytes).subspan(at, sizeof(value)).data(), &value, sizeof(value));
  };
  std::uint32_t lfanew = 0;
  std::memcpy(&lfanew, std::span(bytes).subspan(kLfanewField, sizeof(lfanew)).data(),
              sizeof(lfanew));
  const std::size_t table = bytes.size();
  ASSERT_EQ(table % 8, 0U);
  bytes.resize(table + kTableBytes);
  put(lfanew + kCertificateEntry, static_cast<std::uint32_t>(table));
  put(lfanew + kCertificateEntry + sizeof(std::uint32_t), kTableBytes);
  put(table, kTableBytes);
  constexpr std::uint32_t kPkcs7Revision2 = 0x00020200;  // wCertificateType 2, wRevision 0x200.
  put(table + sizeof(std::uint32_t), kPkcs7Revision2);
  const test_support::ScopedTempDir dir;
  const std::filesystem::path path = dir.path() / L"listed.exe";
  std::ofstream(path, std::ios::binary) << bytes;
  const Signature signature = test::SignatureIn(FactsOf(path));
  EXPECT_TRUE(IsGood(signature)) << std::hex << signature.code << " " << signature.error;
  EXPECT_TRUE(signature.catalog);
}

// A certificate table whose signature does not decode names no signer, as no signature does.
TEST_F(SystemFilesTest, ASignatureThatDoesNotDecodeIsDamaged) {
  const std::filesystem::path dll =
      std::filesystem::path(ValueOf(native::ExecutableFolder()).value_or(std::wstring())) /
      native::kDbgHelpFile;
  const std::string whole = BytesOf(dll);
  const Result<pe::ImageHeaders> headers = pe::ParseHeaders(std::as_bytes(std::span(whole)));
  ASSERT_TRUE(headers) << headers.error().ToString();
  const auto table = static_cast<std::size_t>(headers->certificate_table.offset);
  ASSERT_TRUE(table != 0 && table < whole.size());
  const test_support::ScopedTempDir dir;
  // After the table's own 8-byte header: the first bytes of the PKCS #7 message.
  constexpr std::size_t kTableHeader = 8;
  constexpr std::size_t kOverwritten = 16;
  std::string overwritten = whole;
  overwritten.replace(table + kTableHeader, kOverwritten, kOverwritten, '\0');
  for (const auto& [name, bytes] :
       {std::pair(L"overwritten.dll", overwritten),
        std::pair(L"short.dll", whole.substr(0, table + ((whole.size() - table) / 2)))}) {
    const std::filesystem::path path = dir.path() / name;
    std::ofstream(path, std::ios::binary) << bytes;
    const native::SignatureFacts raw = RawFactsOf(path);
    std::cout << std::filesystem::path(name).string() << ": code 0x" << std::hex << raw.code
              << ", last error 0x" << raw.last_error << std::dec << "\n";
    const Signature signature = test::SignatureIn(FactsOf(path));
    EXPECT_EQ(signature.verdict, Verdict::kDamagedSignature) << path << " " << signature.error;
    EXPECT_FALSE(signature.catalog) << path;
  }
}

// A running program renamed, and an unsigned file put at its path: the process's check reads the
// program it runs, through the drive letters of the whole computer.
TEST_F(SystemFilesTest, AProcessIsCheckedByTheFileItRuns) {
  const test_support::ScopedTempDir dir;
  const std::filesystem::path started = dir.path() / L"mockstarted.exe";
  const std::filesystem::path moved = dir.path() / L"mockmoved.exe";
  std::filesystem::copy_file(
      std::filesystem::path(ValueOf(native::WindowsDirectory()).value_or(std::wstring())) /
          L"System32" / L"cmd.exe",
      started);
  const test_support::SuspendedChild child(L"\"" + started.wstring() + L"\" /d /k");
  ASSERT_TRUE(child.started());
  const Result<native::ProcessHandle> handle =
      native::ProcessHandle::Open(child.id(), native::ProcessAccess::kQueryLimited);
  ASSERT_TRUE(handle);
  const Result<native::ProcessTimes> times = handle->Times();
  ASSERT_TRUE(times);
  std::filesystem::rename(started, moved);
  WriteUnsignedImage(started);
  const FileFacts facts =
      FactsOf(FileTarget{.path = started.wstring(),
                         .process = ProcessKey{.pid = child.id(), .create_time = times->create}});
  EXPECT_TRUE(IsGood(test::SignatureIn(facts)))
      << std::hex << test::SignatureIn(facts).code << " " << test::SignatureIn(facts).error;
  EXPECT_EQ(test::VersionIn(facts).company, L"Microsoft Corporation");
  EXPECT_EQ(test::SignatureIn(FactsOf(started)).verdict, Verdict::kUnsigned);
}

// A DLL this process maps is checked by the name mapped at its base; renamed, with an unsigned file
// put at its path, its row's check gives kChanged, never the unsigned file's verdict.
TEST_F(SystemFilesTest, AModuleIsCheckedByTheFileMappedAtItsBase) {
  const test_support::ScopedTempDir dir;
  const std::filesystem::path loaded = dir.path() / L"mockloaded.dll";
  const std::filesystem::path moved = dir.path() / L"mockmoved.dll";
  std::filesystem::copy_file(
      std::filesystem::path(ValueOf(native::ExecutableFolder()).value_or(std::wstring())) /
          native::kDbgHelpFile,
      loaded);
  {
    const Result<native::testing::LoadedModule> module = native::testing::LoadedModule::Load(
        loaded.wstring(), native::testing::LoadAs::kImageResource);
    ASSERT_TRUE(module) << module.error().ToString();
    const Result<native::ProcessTimes> times = native::ProcessHandle::Current().Times();
    ASSERT_TRUE(times);
    const Result<std::wstring> nt_path =
        native::QueryMappedFileName(native::ProcessHandle::Current().get(), module->base());
    ASSERT_TRUE(nt_path) << nt_path.error().ToString();
    const FileTarget row{
        .path = LR"(\\?\GLOBALROOT)" + *nt_path,
        .process = ProcessKey{.pid = GetCurrentProcessId(), .create_time = times->create},
        .base = module->base()};
    const FileFacts facts = FactsOf(row);
    EXPECT_TRUE(IsGood(test::SignatureIn(facts)))
        << std::hex << test::SignatureIn(facts).code << " " << test::SignatureIn(facts).error;
    std::filesystem::rename(loaded, moved);
    WriteUnsignedImage(loaded);
    EXPECT_EQ(test::SignatureIn(FactsOf(row)).verdict, Verdict::kChanged);
  }
  EXPECT_EQ(test::SignatureIn(FactsOf(loaded)).verdict, Verdict::kUnsigned);
}

// A program keeps swapping its running file with a signed copy while it is checked, as fast as it
// can: no check gives the copy's verdict.
TEST_F(SystemFilesTest, AProgramSwappingItsFileNeverGetsTheCopysVerdict) {
  const test_support::ScopedTempDir dir;
  const std::filesystem::path running = dir.path() / L"mockrunning.exe";
  const std::filesystem::path copy = dir.path() / L"mocksigned.exe";
  const std::filesystem::path parked = dir.path() / L"mockparked.exe";
  const std::filesystem::path cmd =
      std::filesystem::path(ValueOf(native::WindowsDirectory()).value_or(std::wstring())) /
      L"System32" / L"cmd.exe";
  std::filesystem::copy_file(cmd, copy);
  std::filesystem::copy_file(cmd, running);
  std::ofstream(running, std::ios::binary | std::ios::app) << "mock";  // Out of every catalog.
  const test_support::SuspendedChild child(L"\"" + running.wstring() + L"\" /d /k");
  ASSERT_TRUE(child.started());
  const Result<native::ProcessHandle> handle =
      native::ProcessHandle::Open(child.id(), native::ProcessAccess::kQueryLimited);
  ASSERT_TRUE(handle);
  const Result<native::ProcessTimes> times = handle->Times();
  ASSERT_TRUE(times);
  std::atomic<bool> stop{false};
  std::atomic<bool> ended{false};
  std::atomic<int> swaps{0};
  static_cast<void>(
      workers().Submit(workers::Pool::kCpu, L"mock swaps", [&](const std::stop_token&) {
        std::error_code ignored;
        while (!stop) {
          std::filesystem::rename(running, parked, ignored);
          std::filesystem::rename(copy, running, ignored);
          std::filesystem::rename(running, copy, ignored);
          std::filesystem::rename(parked, running, ignored);
          ++swaps;
        }
        ended = true;
      }));
  constexpr int kChecks = 40;
  int changed = 0;
  for (int i = 0; i < kChecks; ++i) {
    const Signature signature = test::SignatureIn(FactsOf(
        FileTarget{.path = running.wstring(),
                   .process = ProcessKey{.pid = child.id(), .create_time = times->create}}));
    EXPECT_FALSE(IsGood(signature)) << "check " << i << ": the copy's verdict";
    changed += signature.verdict == Verdict::kChanged ? 1 : 0;
  }
  stop = true;
  ASSERT_TRUE(test::WaitUntil([&ended] { return ended.load(); }));
  RecordProperty("swaps", swaps.load());
  RecordProperty("checks_changed", changed);
  EXPECT_GT(swaps.load(), 0) << "the files were swapped meanwhile";
}

// While held, the file at the path cannot be renamed: the lock's share mode.
TEST_F(SystemFilesTest, AFileHeldByTheLockCannotBeRenamed) {
  const test_support::ScopedTempDir dir;
  const std::filesystem::path path = dir.path() / L"mock.exe";
  WriteUnsignedImage(path);
  SystemFiles files(std::make_shared<workers::DirectProcessReads>());
  std::error_code renamed;
  std::wstring held_name;
  const Result<void> locked =
      files.WhileLocked(path.wstring(), [&](const FileSource::LockedFile& file) {
        held_name = file.name;
        std::filesystem::rename(path, dir.path() / L"mockmoved.exe", renamed);
      });
  ASSERT_TRUE(locked) << locked.error().ToString();
  EXPECT_EQ(renamed.value(), ERROR_SHARING_VIOLATION) << renamed.message();
  EXPECT_TRUE(held_name.ends_with(L"\\mock.exe")) << held_name;
}

// This process's image matches its file, relocated by ASLR. One byte written into the code of a
// suspended copy of cmd.exe is found.
TEST_F(SystemFilesTest, AProcessImageIsComparedWithItsFile) {
  SystemFiles files(std::make_shared<workers::DirectProcessReads>());
  const Result<native::ProcessTimes> times = native::ProcessHandle::Current().Times();
  ASSERT_TRUE(times);
  const ProcessKey self{.pid = GetCurrentProcessId(), .create_time = times->create};
  const FileFacts own = FactsOf(FileTarget{.process = self});
  // A debugger, the coverage tool among them, writes breakpoints into the code; the ASan runtime
  // patches the statically linked CRT functions it intercepts.
#ifdef __SANITIZE_ADDRESS__
  constexpr bool kAddressSanitizer = true;
#else
  constexpr bool kAddressSanitizer = false;
#endif
  if constexpr (!kAddressSanitizer) {
    if (IsDebuggerPresent() == FALSE) {
      EXPECT_TRUE(test::SignatureIn(own).image.empty()) << test::SignatureIn(own).image;
      EXPECT_NE(test::SignatureIn(own).verdict, Verdict::kImageDiffers);
    }
  }

  const test_support::ScopedTempDir dir;
  const std::filesystem::path copy = dir.path() / L"mockpatched.exe";
  std::filesystem::copy_file(
      std::filesystem::path(ValueOf(native::WindowsDirectory()).value_or(std::wstring())) /
          L"System32" / L"cmd.exe",
      copy);
  const test_support::SuspendedChild child(L"\"" + copy.wstring() + L"\" /d /k");
  ASSERT_TRUE(child.started());
  const wil::unique_handle process(OpenProcess(
      PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION,
      FALSE, child.id()));
  ASSERT_TRUE(process);
  const Result<std::uint64_t> base = native::QueryImageBase(process.get(), native::DirectCalls());
  ASSERT_TRUE(base) << base.error().ToString();
  FILETIME created{};
  FILETIME unused{};
  ASSERT_NE(GetProcessTimes(process.get(), &created, &unused, &unused, &unused), FALSE);
  const ProcessKey patched{
      .pid = child.id(),
      .create_time = (std::uint64_t{created.dwHighDateTime} << 32U) | created.dwLowDateTime};
  const FileFacts before = FactsOf(FileTarget{.process = patched});
  EXPECT_NE(test::SignatureIn(before).verdict, Verdict::kImageDiffers)
      << test::SignatureIn(before).image;
  // The entry point's first byte, in the code section.
  const std::string bytes = BytesOf(copy);
  const Result<pe::ImageHeaders> headers = pe::ParseHeaders(std::as_bytes(std::span(bytes)));
  ASSERT_TRUE(headers);
  auto* const entry =
      std::bit_cast<void*>(static_cast<std::uintptr_t>(*base + headers->entry_point));
  DWORD protection = 0;
  ASSERT_NE(VirtualProtectEx(process.get(), entry, 1, PAGE_EXECUTE_READWRITE, &protection), FALSE);
  const std::byte patch{0xCC};
  ASSERT_NE(WriteProcessMemory(process.get(), entry, &patch, 1, nullptr), FALSE);
  const Signature after = test::SignatureIn(FactsOf(FileTarget{.process = patched}));
  EXPECT_EQ(after.verdict, Verdict::kImageDiffers);
  EXPECT_TRUE(after.image.contains(L"RVA")) << after.image;
}

// A suspended copy of cmd.exe maps its image. Terminated, with its handle held so the PID stays its
// own, it reads "memory: not read, the process has exited". This process is not secure.
TEST_F(SystemFilesTest, AnEndedProcessImageIsNotRead) {
  SystemFiles files(std::make_shared<workers::DirectProcessReads>());
  const Result<native::ProcessTimes> own = native::ProcessHandle::Current().Times();
  ASSERT_TRUE(own);
  const Result<bool> secure =
      files.SecureProcess({.pid = GetCurrentProcessId(), .create_time = own->create});
  ASSERT_TRUE(secure) << secure.error().ToString();
  EXPECT_FALSE(*secure);

  const test_support::ScopedTempDir dir;
  const std::filesystem::path path = dir.path() / L"mockended.exe";
  std::filesystem::copy_file(
      std::filesystem::path(ValueOf(native::WindowsDirectory()).value_or(std::wstring())) /
          L"System32" / L"cmd.exe",
      path);
  const Result<paths::FileIdentity> file = paths::Identify(path.wstring());
  ASSERT_TRUE(file) << file.error().ToString();
  const test_support::SuspendedChild child(L"\"" + path.wstring() + L"\" /d /k");
  ASSERT_TRUE(child.started());
  const Result<native::ProcessHandle> handle =
      native::ProcessHandle::Open(child.id(), native::ProcessAccess::kQueryLimitedAndVmRead);
  ASSERT_TRUE(handle);
  const Result<native::ProcessTimes> times = handle->Times();
  ASSERT_TRUE(times);
  const ProcessKey key{.pid = child.id(), .create_time = times->create};
  const std::stop_token none;
  const Result<std::vector<ImageMemory>> live =
      files.ProcessImage(key, *file, L"mockended.exe", none);
  ASSERT_TRUE(live) << live.error().ToString();
  EXPECT_TRUE(std::ranges::contains(*live, true, &ImageMemory::mapped));

  ASSERT_NE(TerminateProcess(child.process(), 1), FALSE);
  constexpr DWORD kWaitMs = 10000;
  ASSERT_EQ(WaitForSingleObject(child.process(), kWaitMs), WAIT_OBJECT_0);
  // Which exit return answers: a failed walk, or a walk that finds no image.
  const Result<native::MappedRegionList> walk = native::ReadMappedRegions(handle->get(), none);
  std::cout << "region walk after the exit: Win32 error " << (walk ? 0U : walk.error().code())
            << "\n";
  const Result<std::vector<ImageMemory>> ended =
      files.ProcessImage(key, *file, L"mockended.exe", none);
  ASSERT_FALSE(ended);
  EXPECT_EQ(ended.error(), detail::ExitedError(L"memory")) << ended.error().ToString();
}

// This process maps its own file as an image more often than is compared: the last entry says so.
TEST_F(SystemFilesTest, OnlySomeOfManyMappingsAreGiven) {
  const Result<native::ProcessTimes> times = native::ProcessHandle::Current().Times();
  ASSERT_TRUE(times);
  const Result<std::wstring> path = native::ProcessHandle::Current().ImagePath();
  ASSERT_TRUE(path) << path.error().ToString();
  const wil::unique_hfile file(CreateFileW(path->c_str(), GENERIC_READ | GENERIC_EXECUTE,
                                           FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
  ASSERT_TRUE(file) << GetLastError();
  const wil::unique_handle section(
      CreateFileMappingW(file.get(), nullptr, PAGE_READONLY | SEC_IMAGE, 0, 0, nullptr));
  ASSERT_TRUE(section) << GetLastError();
  std::vector<wil::unique_mapview_ptr<void>> views;
  constexpr std::size_t kMostSmall = detail::kMostMappedBytes / detail::kLeastMappedBytes;
  for (std::size_t i = 0; i < kMostSmall; ++i) {  // Beside the one it runs.
    views.emplace_back(MapViewOfFile(section.get(), FILE_MAP_READ, 0, 0, 0));
    ASSERT_TRUE(views.back()) << GetLastError();
  }
  const Result<paths::FileIdentity> identity = paths::Identify(*path);
  ASSERT_TRUE(identity) << identity.error().ToString();
  SystemFiles files(std::make_shared<workers::DirectProcessReads>());
  const Result<std::vector<ImageMemory>> images =
      files.ProcessImage({.pid = GetCurrentProcessId(), .create_time = times->create}, *identity,
                         std::filesystem::path(*path).filename().wstring(), {});
  ASSERT_TRUE(images) << images.error().ToString();
  // Fewer than are mapped, for this file is larger than 1 MiB or has one mapping too many.
  EXPECT_GE(images->size(), 2U);
  EXPECT_LE(images->size(), kMostSmall + 2);
  EXPECT_TRUE(images->back().left_out);
  constexpr std::uint32_t kErrorNotEnoughQuota = 1816;
  const std::optional<Error>& left_out = images->back().not_read;
  EXPECT_EQ(left_out ? left_out->code() : 0U, kErrorNotEnoughQuota);
}

TEST_F(SystemFilesTest, AnUnsignedImage) {
  const test_support::ScopedTempDir dir;
  const std::filesystem::path path = dir.path() / L"mock.exe";
  WriteUnsignedImage(path);
  const FileFacts facts = FactsOf(path);
  EXPECT_EQ(test::SignatureIn(facts).verdict, Verdict::kUnsigned)
      << std::hex << test::SignatureIn(facts).code;
  EXPECT_EQ(test::VersionIn(facts).description, L"Mock tool");
  EXPECT_EQ(test::SignatureIn(FactsOf(dir.path() / L"missing.exe")).verdict, Verdict::kUnreadable);
}

}  // namespace
}  // namespace qi::enrich
