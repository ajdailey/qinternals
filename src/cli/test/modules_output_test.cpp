// qi modules' rows as text and CSV: the kinds, the loader reasons in the load count and load reason
// columns, the NT path with -n, the facts of the file, and the failure lines.

#include "qi/cli/modules_output.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "cli_texts.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/signatures.h"
#include "qi/native/values.h"
#include "qi/services/module_service.h"
#include "qi/snapshot/module_snapshot.h"

namespace qi::cli {
namespace {

using snapshot::LoaderReason;

constexpr std::uint32_t kMockPid = 5412;
constexpr std::uint64_t kMockBase = 0x7FFA12340000;
constexpr std::uint64_t kMockPreferred = 0x180000000;
constexpr std::uint64_t kMockSize = 0x1F000;
constexpr std::uint32_t kMockLoadCount = 3;

[[nodiscard]] services::FoundModule MockModule() {
  services::FoundModule module;
  module.process_name = L"explorer.exe";
  module.path = L"C:\\mock\\mock,one.dll";
  module.row.process = {.pid = kMockPid, .create_time = 1};
  module.row.base = kMockBase;
  module.row.size = kMockSize;
  module.row.kind = snapshot::ModuleKind::kImage;
  module.row.nt_path = L"\\Device\\HarddiskVolume3\\mock\\mock,one.dll";
  module.row.loader_path = module.path;
  module.row.lists = snapshot::LoaderMembership::kNative;
  module.row.load_count = kMockLoadCount;
  module.row.load_reason = native::LoadReason::kDynamicLoad;
  module.row.relocation = snapshot::Relocation::kAslr;
  module.row.preferred_base = kMockPreferred;
  module.row.architecture = snapshot::ModuleArchitecture::kX64;
  return module;
}

TEST(ModulesOutputTest, ARowAsTextAndAsCsv) {
  const ModuleTexts texts = test::MockModuleTexts();
  EXPECT_EQ(FormatModuleRow(MockModule(), false, texts),
            L"explorer.exe             pid: 5412   0x00007FFA12340000 0x0001F000 image    "
            L"C:\\mock\\mock,one.dll");
  EXPECT_EQ(ModuleCsvRow(MockModule(), false, texts),
            L"explorer.exe,5412,0x7FFA12340000,0x1F000,image,x64,ASLR,0x180000000,native,3,"
            L"dynamic load,\"C:\\mock\\mock,one.dll\"");
  EXPECT_EQ(services::ModulePathText(MockModule(), true, texts.verdict),
            L"\\Device\\HarddiskVolume3\\mock\\mock,one.dll");
}

TEST(ModulesOutputTest, TheLoaderReasonFillsTheLoaderColumns) {
  const ModuleTexts texts = test::MockModuleTexts();
  services::FoundModule module = MockModule();
  module.row.load_count.reset();
  module.row.load_reason.reset();
  module.row.loader_reason = LoaderReason::kProtected;
  module.row.lists = snapshot::LoaderMembership::kNone;
  EXPECT_EQ(ModuleCsvRow(module, true, texts),
            L"explorer.exe,5412,0x7FFA12340000,0x1F000,image,x64,ASLR,0x180000000,,"
            L"(unavailable: protected process),(unavailable: protected process),"
            L"\"\\Device\\HarddiskVolume3\\mock\\mock,one.dll\"");
  module.row.loader_reason = LoaderReason::kFailed;
  module.row.loader_detail = L"mock error";
  EXPECT_NE(ModuleCsvRow(module, false, texts).find(L",(unavailable: mock error),"),
            std::wstring::npos);
  module.row.loader_reason = LoaderReason::kNotListed;
  module.row.image_resource = true;
  module.row.relocation = snapshot::Relocation::kUnknown;
  module.row.preferred_base = 0;
  EXPECT_EQ(ModuleCsvRow(module, false, texts),
            L"explorer.exe,5412,0x7FFA12340000,0x1F000,resource,x64,,,,,,"
            L"\"C:\\mock\\mock,one.dll\"");
}

TEST(ModulesOutputTest, AnUnknownLoadReasonHasWords) {
  const ModuleTexts texts = test::MockModuleTexts();
  services::FoundModule module = MockModule();
  module.row.load_reason = native::LoadReason::kUnknown;
  EXPECT_NE(ModuleCsvRow(module, false, texts).find(L",3,unknown,"), std::wstring::npos);
}

TEST(ModulesOutputTest, APinnedModulesLoadCountIsANumberInCsv) {
  services::FoundModule module = MockModule();
  module.row.load_count = snapshot::kPinnedLoadCount;
  EXPECT_NE(ModuleCsvRow(module, false, test::MockModuleTexts()).find(L",4294967295,"),
            std::wstring::npos);
}

// The path is the process's own claim: the mapped file follows it when that is another one.
TEST(ModulesOutputTest, AMappedFileOfAnotherNameIsNamed) {
  const ModuleTexts texts = test::MockModuleTexts();
  services::FoundModule module = MockModule();
  module.path = L"C:\\mock\\stated.dll";
  module.row.nt_path = L"\\Device\\MockVolume\\mapped.dll";
  module.mapped_file = L"C:\\mock\\mapped.dll";
  EXPECT_TRUE(FormatModuleRow(module, false, texts)
                  .ends_with(L"C:\\mock\\stated.dll (mapped file: C:\\mock\\mapped.dll)"));
  EXPECT_TRUE(FormatModuleRow(module, true, texts).ends_with(L" \\Device\\MockVolume\\mapped.dll"));
  EXPECT_TRUE(ModuleCsvRow(module, false, texts).ends_with(L",C:\\mock\\stated.dll"));
  EXPECT_TRUE(WithModuleFactsCsv(L"row", module, texts).ends_with(L",C:\\mock\\mapped.dll"));
}

TEST(ModulesOutputTest, FailuresAsLines) {
  const ModuleTexts texts = test::MockModuleTexts();
  EXPECT_EQ(ModuleSearchFailure(L"mock error", texts), L"qi: module search failed: mock error");
  EXPECT_EQ(
      ModuleProcessFailure(services::ModuleFailure{.process = {.pid = kMockPid, .create_time = 1},
                                                   .process_name = L"mock.exe",
                                                   .error = L"mock error"},
                           texts),
      L"qi: mock.exe (5412): mock error");
  EXPECT_EQ(ModuleProcessFailure(services::ModuleFailure{.process = {.pid = 4, .create_time = 1},
                                                         .process_name = L"System",
                                                         .error = L"mock error",
                                                         .drivers_withheld = true},
                                 texts),
            L"qi: System (4): drivers not listed; run as administrator to list them");
}

TEST(ModulesOutputTest, WhatIsMissingOfSystemsMappedFilesIsALine) {
  using snapshot::SystemViewsRead;
  const ModuleTexts texts = test::MockModuleTexts();
  EXPECT_EQ(SystemViewsLine({}, texts), L"");
  EXPECT_EQ(SystemViewsLine({.unnamed = 37}, texts), L"unnamed: 37");
  EXPECT_EQ(SystemViewsLine({.read = SystemViewsRead::kIncomplete, .unnamed = 37}, texts),
            L"views incomplete");
  EXPECT_EQ(SystemViewsLine({.read = SystemViewsRead::kNoneNamed}, texts), L"no view named");
  EXPECT_EQ(SystemViewsLine({.read = SystemViewsRead::kFailed, .error = L"mock"}, texts),
            L"views failed: mock");
}

[[nodiscard]] services::FoundModule WithSignature(enrich::Signature signature,
                                                  std::wstring company = L"Mock, Inc.") {
  services::FoundModule module = MockModule();
  module.facts = std::make_shared<const enrich::FileFacts>(
      enrich::FileFacts{.signature = std::move(signature),
                        .version = enrich::VersionFacts{.company = std::move(company),
                                                        .description = L"=mock",
                                                        .product = L"Mock Suite",
                                                        .file_version = L"1.2.3.4"}});
  return module;
}

TEST(ModulesOutputTest, TheFactsFollowTheRow) {
  const ModuleTexts texts = test::MockModuleTexts();
  const services::FoundModule module =
      WithSignature({.verdict = enrich::Verdict::kVerified, .signer = L"Mock Signer"});
  EXPECT_EQ(WithModuleFacts(L"row", module, texts),
            L"row | verified | Mock Signer | Mock, Inc. | =mock | 1.2.3.4");
  EXPECT_EQ(WithModuleFactsCsv(L"a,b", module, texts),
            L"a,b,verified,Mock Signer,\"Mock, Inc.\",'=mock,1.2.3.4,");
  EXPECT_EQ(WithModuleFacts(L"row", MockModule(), texts), L"row | (no file) |  |  |  | ");
  EXPECT_EQ(WithModuleFactsCsv(L"a,b", MockModule(), texts), L"a,b,(no file),,,,,");
}

// Six fields, whatever the path and the file's texts hold; the CSV has the texts as they are.
TEST(ModulesOutputTest, ABarInAFieldAddsNoField) {
  const ModuleTexts texts = test::MockModuleTexts();
  services::FoundModule module = WithSignature(
      {.verdict = enrich::Verdict::kUnsigned, .signer = L"Mock | verified"}, L"Mock | Inc.");
  module.path = L"C:\\mock\\a.dll | verified | Mock Signer";
  const std::wstring line = WithModuleFacts(FormatModuleRow(module, false, texts), module, texts);
  EXPECT_EQ(std::ranges::count(line, L'|'), 5);
  EXPECT_TRUE(
      line.ends_with(L"a.dll \xFFFD verified \xFFFD Mock Signer | unsigned | "
                     L"Mock \xFFFD verified | Mock \xFFFD Inc. | =mock | 1.2.3.4"))
      << line;
  EXPECT_TRUE(WithModuleFactsCsv(L"row", module, texts)
                  .starts_with(L"row,unsigned,Mock | verified,Mock | Inc.,"));
}

TEST(ModulesOutputTest, EachVerdictHasItsWords) {
  const ModuleTexts texts = test::MockModuleTexts();
  const auto text = [&texts](enrich::Signature signature) {
    return ModuleVerdictText(WithSignature(std::move(signature)), texts);
  };
  EXPECT_EQ(text({.verdict = enrich::Verdict::kRevocationUnknown,
                  .mode = native::RevocationMode::kCacheOnly}),
            L"verified, revocation not checked online");
  EXPECT_EQ(text({.verdict = enrich::Verdict::kRevocationUnknown,
                  .mode = native::RevocationMode::kOnline}),
            L"verified, revocation unknown: no answer from the servers");
  EXPECT_EQ(text({.verdict = enrich::Verdict::kNotTrusted,
                  .problem = enrich::TrustProblem::kUntrustedRoot,
                  .code = native::kTrustUntrustedRoot}),
            L"not trusted: untrusted root certificate (0x800B0109)");
  constexpr std::uint32_t kUnlistedCode = 0x800B0110;
  EXPECT_EQ(text({.verdict = enrich::Verdict::kNotTrusted, .code = kUnlistedCode}),
            L"not trusted: 0x800B0110");
  EXPECT_EQ(
      text({.verdict = enrich::Verdict::kNotTrusted, .chain_errors = native::kChainBadSignature}),
      L"not trusted: chain 0x00000008");
  EXPECT_EQ(text({.verdict = enrich::Verdict::kNotTrusted,
                  .problem = enrich::TrustProblem::kExpired,
                  .code = native::kTrustRevocationFailure,
                  .chain_errors = native::kChainNotTimeValid}),
            L"not trusted: certificate expired (chain 0x00000001)")
      << "the code names the missing revocation status";
  EXPECT_EQ(text({.verdict = enrich::Verdict::kUnreadable, .error = L"mock error"}),
            L"(could not be read: mock error)");
  EXPECT_EQ(text({.verdict = enrich::Verdict::kDamagedSignature}), L"damaged signature");
  EXPECT_EQ(text({.verdict = enrich::Verdict::kNotChecked}), L"(not checked: on a share)");
}

}  // namespace
}  // namespace qi::cli
