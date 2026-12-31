// The symbol helper: its token and what it may do to this process, its environment, the command
// line that asks for it, lookups through a real one, and a helper that ends, is late or gets a
// request out of range.

#include "qi/native/symbol_helper.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "helper_process.h"
#include "helper_start.h"
#include "low_rights.h"
#include "low_token.h"
#include "process_shield.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/elevation.h"
#include "qi/native/symbol_messages.h"
#include "qi/native/symbols.h"
#include "qi/native/system_info.h"
#include "qi/test_support/child_process.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/result_value.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "symbol_helper_mode.h"

// The function a lookup names, outside the anonymous namespace so its name is plain.
namespace qi::native::symbol_target {

// The constants keep the linker from folding it into an identical function.
__declspec(noinline) int HelperTarget(int value) {
  constexpr int kFactor = 6007;
  constexpr int kOffset = 102929;
  volatile int kept = value;
  kept = (kept * kFactor) + kOffset;
  return kept;
}

}  // namespace qi::native::symbol_target

namespace qi::native {
namespace {

namespace fs = std::filesystem;
using test_support::ValueOf;

constexpr std::chrono::milliseconds kBound{60000};
constexpr std::uint32_t kIntoFunction = 2;

[[nodiscard]] std::wstring OwnPath() { return ValueOf(ExecutablePath()).value_or(std::wstring()); }

[[nodiscard]] std::uint32_t TargetRva() {
  EXPECT_NE(symbol_target::HelperTarget(1), 0);
  return static_cast<std::uint32_t>(std::bit_cast<std::uintptr_t>(&symbol_target::HelperTarget) -
                                    std::bit_cast<std::uintptr_t>(GetModuleHandleW(nullptr))) +
         kIntoFunction;
}

[[nodiscard]] std::unique_ptr<SymbolHelper> StartedHelper() {
  return ValueOf(SymbolHelper::Start(HelperProgram::kNoWindows)).value_or(nullptr);
}

// The end of a helper that answered nothing usable; nullopt after a reply.
[[nodiscard]] std::optional<HelperEnd> EndOf(
    const std::expected<SymbolReply, HelperFailure>& reply) {
  return reply ? std::nullopt : std::optional(reply.error().end);
}

[[nodiscard]] std::optional<DWORD> ExitCodeOf(const HelperProcess& helper) {
  DWORD code = 0;
  if (WaitForSingleObject(helper.process(), static_cast<DWORD>(kBound.count())) != WAIT_OBJECT_0 ||
      GetExitCodeProcess(helper.process(), &code) == FALSE) {
    return std::nullopt;
  }
  return code;
}

TEST(SymbolHelperTest, TheTokenHasLowIntegrityAndOnePrivilege) {
  const auto token = MakeLowToken();
  ASSERT_TRUE(token) << token.error().ToString();
  EXPECT_EQ(ValueOf(IntegrityOf(token->get())), DWORD{SECURITY_MANDATORY_LOW_RID});
  TOKEN_PRIVILEGES privileges{};
  DWORD size = 0;
  EXPECT_NE(
      GetTokenInformation(token->get(), TokenPrivileges, &privileges, sizeof(privileges), &size),
      FALSE)
      << "room for one privilege";
  EXPECT_LE(privileges.PrivilegeCount, 1U);
  wil::unique_handle impersonation;
  ASSERT_NE(DuplicateToken(token->get(), SecurityIdentification, impersonation.put()), FALSE);
  SID_IDENTIFIER_AUTHORITY authority = SECURITY_NT_AUTHORITY;
  wil::unique_sid administrators;
  ASSERT_NE(
      AllocateAndInitializeSid(&authority, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
                               0, 0, 0, 0, 0, 0, administrators.put()),
      FALSE);
  BOOL member = TRUE;
  ASSERT_NE(CheckTokenMembership(impersonation.get(), administrators.get(), &member), FALSE);
  EXPECT_EQ(member, FALSE);
}

// The elevated case is in the admin lane.
TEST(SymbolHelperTest, AHelperHasNoRightOverAnUnelevatedProcessButItsThreadsBasics) {
  const auto elevation = QueryElevation();
  ASSERT_TRUE(elevation) << elevation.error().ToString();
  if (elevation->elevated) {
    GTEST_SKIP() << "elevated: ShieldAdminTest covers it";
  }
  ASSERT_TRUE(ShieldThisProcess());
  EXPECT_EQ(RightsOfAHelperBeyond(ThreadBasics()), std::set<std::wstring>{});
  EXPECT_EQ(RightsOfThisThread().size(), AllRights()) << "this process keeps its own";
}

// An environment block: each string and its end, then the block's.
[[nodiscard]] std::wstring Block(const std::vector<std::wstring>& strings) {
  std::wstring block;
  for (const std::wstring& string : strings) {
    block += string;
    block.push_back(L'\0');
  }
  if (strings.empty()) {
    block.push_back(L'\0');
  }
  block.push_back(L'\0');
  return block;
}

TEST(SymbolHelperTest, TheEnvironmentKeepsWhatTheSystemsDllsNeed) {
  const std::wstring block =
      Block({L"=C:=C:\\mock", L"_NT_SYMBOL_PATH=srv*", L"MOCK_TOKEN=x", L"SYSTEMDRIVE=C:",
             L"SystemRoot=C:\\mock", L"SystemRootOld=x", L"TEMP=C:\\mock", L"windir=C:\\mock"});
  EXPECT_EQ(KeptEnvironment(block.c_str()),
            Block({L"SYSTEMDRIVE=C:", L"SystemRoot=C:\\mock", L"windir=C:\\mock"}));
  EXPECT_EQ(KeptEnvironment(Block({L"MOCK_TOKEN=x"}).c_str()), Block({}));
}

TEST(SymbolHelperTest, OnlyTheWholeCommandLineAsksForAHelper) {
  for (const std::wstring_view asks :
       {LR"("C:\mock folder\qi.exe" --symbol-helper)", L"qi.exe  --symbol-helper ",
        LR"("C:\qi.exe" --symbol-helper)"}) {
    EXPECT_TRUE(AsksForSymbolHelper(asks)) << fs::path(asks);
  }
  for (const std::wstring_view other :
       {L"", L"qi.exe", L"--symbol-helper", L"qi.exe --symbol-helper --version",
        L"qi.exe --version --symbol-helper", LR"("C:\--symbol-helper" --version)",
        LR"("C:\qi.exe --symbol-helper)", L"qi.exe --symbol-helpers"}) {
    EXPECT_FALSE(AsksForSymbolHelper(other)) << fs::path(other);
  }
}

// By hand: stdout is the test's pipe, but the process has this one's rights.
TEST(SymbolHelperTest, StartedByHandItEndsWithTheUsageExitCode) {
  const Result<test_support::ChildOutcome> child =
      test_support::RunThisExecutable(kSymbolHelperArgument, kBound);
  ASSERT_TRUE(child) << child.error().ToString();
  EXPECT_EQ(child->exit_code, static_cast<std::uint32_t>(kHelperUsageExitCode));
  EXPECT_EQ(child->output, "");
}

// The form for a program that imports user32.dll.
TEST(SymbolHelperTest, AHelperWithWindowCallsNamesAnAddressToo) {
  const auto helper = SymbolHelper::Start(HelperProgram::kWindows);
  ASSERT_TRUE(helper) << helper.error().ToString();
  const auto image = SymbolImage::Open(OwnPath());
  ASSERT_TRUE(image) << image.error().ToString();
  const auto reply = (*helper)->Ask({.image = &*image, .rva = TargetRva()}, kBound);
  ASSERT_TRUE(reply) << reply.error().error.ToString();
  EXPECT_TRUE(std::holds_alternative<FoundSymbol>(*reply));
}

TEST(SymbolHelperTest, NamesAnAddressFromThisProgramsPdb) {
  const std::unique_ptr<SymbolHelper> helper = StartedHelper();
  ASSERT_TRUE(helper);
  const auto image = SymbolImage::Open(OwnPath());
  ASSERT_TRUE(image) << image.error().ToString();
  // Twice: the second in the running session, and the same handle's file read again.
  for (int round = 0; round < 2; ++round) {
    const auto reply = helper->Ask({.image = &*image, .rva = TargetRva()}, kBound);
    ASSERT_TRUE(reply) << reply.error().error.ToString();
    const auto* found = std::get_if<FoundSymbol>(&*reply);
    ASSERT_TRUE(found) << std::get<SymbolFailure>(*reply).error.ToString();
    EXPECT_EQ(found->source, SymbolSource::kPdb) << found->name;
    EXPECT_EQ(found->name, L"qi::native::symbol_target::HelperTarget");
    EXPECT_EQ(found->offset, kIntoFunction);
  }
  // No symbol there: a reply, and the helper goes on.
  constexpr std::uint32_t kPastTheImage = 0x7FFF0000;
  const auto none = helper->Ask({.image = &*image, .rva = kPastTheImage}, kBound);
  ASSERT_TRUE(none) << none.error().error.ToString();
  const auto* failure = std::get_if<SymbolFailure>(&*none);
  ASSERT_TRUE(failure);
  EXPECT_FALSE(failure->no_session);
  EXPECT_TRUE(failure->error.operation().contains(L"symbol type ")) << failure->error.ToString();
}

TEST(SymbolHelperTest, AFolderWithASemicolonIsRefusedAndTheHelperGoesOn) {
  const std::unique_ptr<SymbolHelper> helper = StartedHelper();
  ASSERT_TRUE(helper);
  const auto image = SymbolImage::Open(OwnPath());
  ASSERT_TRUE(image) << image.error().ToString();
  const auto refused = helper->Ask({.image = &*image, .pdb_folder = L"C:\\a;b"}, kBound);
  ASSERT_TRUE(refused) << refused.error().error.ToString();
  ASSERT_TRUE(std::holds_alternative<SymbolFailure>(*refused));
  EXPECT_EQ(std::get<SymbolFailure>(*refused).error.code(),
            static_cast<std::uint32_t>(ERROR_BAD_PATHNAME));
  EXPECT_TRUE(helper->Ask({.image = &*image, .rva = TargetRva()}, kBound));
}

TEST(SymbolHelperTest, ALateReplyEndsTheHelper) {
  const std::unique_ptr<SymbolHelper> helper = StartedHelper();
  ASSERT_TRUE(helper);
  const auto image = SymbolImage::Open(OwnPath());
  ASSERT_TRUE(image) << image.error().ToString();
  EXPECT_EQ(EndOf(helper->Ask({.image = &*image, .rva = TargetRva()}, {})), HelperEnd::kTimedOut);
  EXPECT_NE(EndOf(helper->Ask({.image = &*image, .rva = TargetRva()}, kBound)), std::nullopt);
}

TEST(SymbolHelperTest, AStoppedHelperAnswersNothing) {
  const std::unique_ptr<SymbolHelper> helper = StartedHelper();
  ASSERT_TRUE(helper);
  const auto image = SymbolImage::Open(OwnPath());
  ASSERT_TRUE(image) << image.error().ToString();
  helper->Stop();
  // Windows ends the process a moment later, and until then it takes a request.
  EXPECT_NE(EndOf(helper->Ask({.image = &*image, .rva = TargetRva()}, kBound)), std::nullopt);
  EXPECT_EQ(EndOf(helper->Ask({.image = &*image, .rva = TargetRva()}, kBound)),
            HelperEnd::kNoRequest);
}

[[nodiscard]] bool Send(const HelperProcess& helper, std::span<const std::byte> bytes) {
  DWORD written = 0;
  return WriteFile(helper.requests(), bytes.data(), static_cast<DWORD>(bytes.size()), &written,
                   nullptr) != FALSE &&
         written == bytes.size();
}

TEST(SymbolHelperTest, ARequestOutOfRangeEndsTheHelper) {
  const auto helper = HelperProcess::Start(RealHelper());
  ASSERT_TRUE(helper) << helper.error().ToString();
  const std::vector<std::byte> garbage(kMessageHeaderBytes, std::byte{1});
  EXPECT_TRUE(Send(*helper, garbage));
  EXPECT_EQ(ExitCodeOf(*helper), DWORD{kHelperBadRequestExitCode});
}

// A handle that is none is an exception under the strict handle policy: a crash without a dialog,
// which the parent sees as an exit code.
TEST(SymbolHelperTest, ACrashEndsTheHelperQuietly) {
  const auto helper = HelperProcess::Start(RealHelper());
  ASSERT_TRUE(helper) << helper.error().ToString();
  constexpr std::uint64_t kNoHandle = 0xDEAD0;
  const Result<std::vector<std::byte>> request =
      EncodeRequest({.id = 1, .image = kNoHandle, .replied = kNoHandle, .image_path = OwnPath()});
  ASSERT_TRUE(request) << request.error().ToString();
  EXPECT_TRUE(Send(*helper, *request));
  const std::optional<DWORD> code = ExitCodeOf(*helper);
  ASSERT_TRUE(code) << "still running";
  EXPECT_GE(*code, 0xC0000000U) << "not an exception code";
}

// Handles, and a job whose last handle closes, end the process.
TEST(SymbolHelperTest, HandlesReturnToTheirStartAndTheProcessEnds) {
  const auto use = [] {
    wil::unique_handle process;
    {
      const auto helper = HelperProcess::Start(RealHelper());
      ASSERT_TRUE(helper) << helper.error().ToString();
      ASSERT_NE(DuplicateHandle(GetCurrentProcess(), helper->process(), GetCurrentProcess(),
                                process.put(), SYNCHRONIZE, FALSE, 0),
                FALSE);
      EXPECT_EQ(WaitForSingleObject(process.get(), 0), DWORD{WAIT_TIMEOUT});
    }
    EXPECT_EQ(WaitForSingleObject(process.get(), static_cast<DWORD>(kBound.count())),
              DWORD{WAIT_OBJECT_0});
  };
  use();  // Caches of the system fill once.
  const test_support::HandleCountGuard handles;
  constexpr int kUses = 4;
  for (int i = 0; i < kUses; ++i) {
    use();
  }
  EXPECT_EQ(handles.Delta(), std::optional<std::int64_t>(0));
}

// The parent opens the file with its own rights, so it hands over program images only.
TEST(SymbolHelperTest, OnlyALocalImageIsOpened) {
  const Result<SymbolImage> shared = SymbolImage::Open(L"\\\\qi-mock-host\\share\\mock.exe");
  ASSERT_FALSE(shared);
  EXPECT_EQ(shared.error().code(), static_cast<std::uint32_t>(ERROR_NOT_SUPPORTED));
  const test_support::ScopedTempDir dir;
  for (const std::string_view text : {std::string_view(), std::string_view("mock secret"),
                                      std::string_view("MZ and nothing of a header behind it, "
                                                       "though long enough for one to be read")}) {
    const fs::path file = dir.path() / L"mock.dll";
    std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
    const Result<SymbolImage> refused = SymbolImage::Open(file.wstring());
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().code(), static_cast<std::uint32_t>(ERROR_BAD_EXE_FORMAT));
  }
}

TEST(SymbolHelperTest, AFileKeepsItsKeyUnderAnotherName) {
  const test_support::ScopedTempDir dir;
  const fs::path first = dir.path() / L"first.exe";
  const fs::path second = dir.path() / L"second.exe";
  fs::copy_file(OwnPath(), first);
  fs::create_hard_link(first, second);
  const auto one = SymbolImage::Open(first.wstring());
  const auto same = SymbolImage::Open(second.wstring());
  const auto other = SymbolImage::Open(OwnPath());
  ASSERT_TRUE(one && same && other);
  EXPECT_EQ(one->key(), same->key());
  EXPECT_NE(one->key(), other->key());
}

TEST(SymbolHelperTest, TheVersionsAreReadWithoutLoadingTheDlls) {
  const std::wstring folder = ValueOf(ExecutableFolder()).value_or(std::wstring());
  const HMODULE before = GetModuleHandleW(L"msdia140.dll");
  const auto dlls = ReadSymbolDlls(folder);
  ASSERT_TRUE(dlls) << dlls.error().ToString();
  EXPECT_FALSE(dlls->dbghelp_version.empty());
  EXPECT_FALSE(dlls->msdia_version.empty());
  EXPECT_EQ(GetModuleHandleW(L"msdia140.dll"), before);
}

}  // namespace
}  // namespace qi::native
