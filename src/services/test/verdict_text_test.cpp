// The words of a verdict, loaded from the fragment both programs include.

#include "qi/services/verdict_text.h"

#include <gtest/gtest.h>

#include <string>

#include "qi/common/expected.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/values.h"
#include "qi/services/module_service.h"

namespace qi::services {
namespace {

using enrich::Signature;
using enrich::Verdict;

class VerdictTextTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Result<VerdictWords> words = LoadVerdictWords();
    ASSERT_TRUE(words) << words.error().ToString();
    words_ = *words;
  }
  [[nodiscard]] const VerdictWords& words() const noexcept { return words_; }

 private:
  VerdictWords words_;
};

TEST_F(VerdictTextTest, EveryWordIsThere) {
  for (const std::wstring& verdict : words().verdicts) {
    EXPECT_FALSE(verdict.empty());
  }
  for (const std::wstring& problem : words().trust_problems) {
    EXPECT_FALSE(problem.empty());
  }
  EXPECT_EQ(words().no_file, L"(no file)");
}

// An image in memory that differs from its file is said in place of the verdict; one that was not
// compared, beside it.
TEST_F(VerdictTextTest, TheImageComparisonIsNamed) {
  Signature signature{.verdict = Verdict::kImageDiffers, .image = L".text at RVA 0x1050"};
  EXPECT_EQ(VerdictText(signature, words()),
            L"image in memory differs from its file (.text at RVA 0x1050)");
  signature = {.verdict = Verdict::kVerified, .signer = L"Mock Signer", .image = L"mock denied"};
  EXPECT_EQ(SignerText(signature, words()),
            L"verified (image not compared: mock denied): Mock Signer");
  signature = {.verdict = Verdict::kPartlyCompared, .signer = L"Mock Signer"};
  EXPECT_EQ(SignerText(signature, words()), L"image in memory not fully compared: Mock Signer");
  signature.revocation_known = false;
  EXPECT_EQ(VerdictText(signature, words()),
            L"image in memory not fully compared, revocation unknown");
  signature.image = L"mock error";
  EXPECT_EQ(SignerText(signature, words()),
            L"image in memory not fully compared, revocation unknown (mock error): Mock Signer");
}

// The name stands only beside a verdict that trusts it, and a missing revocation status is said.
TEST_F(VerdictTextTest, TheSignerIsNamedOnlyWhereItIsKnown) {
  Signature signature{.verdict = Verdict::kVerified, .signer = L"Mock Signer"};
  EXPECT_EQ(SignerText(signature, words()), L"verified: Mock Signer");
  signature.verdict = Verdict::kRevocationUnknown;
  EXPECT_EQ(SignerText(signature, words()),
            L"verified, revocation not checked online: Mock Signer");
  signature.mode = native::RevocationMode::kOnline;
  EXPECT_EQ(SignerText(signature, words()),
            L"verified, revocation unknown: no answer from the servers: Mock Signer");
  signature.verdict = Verdict::kRevoked;
  EXPECT_EQ(SignerText(signature, words()), L"revoked");
  signature = {.verdict = Verdict::kVerified};
  EXPECT_EQ(SignerText(signature, words()), L"verified") << "a certificate without a name";
}

TEST_F(VerdictTextTest, ThePathNamesTheMappedFileWhenItIsAnotherOne) {
  FoundModule module;
  module.path = L"C:\\mock\\a.dll";
  module.row.nt_path = L"\\Device\\MockVolume\\b.dll";
  EXPECT_EQ(ModulePathText(module, false, words()), module.path);
  module.mapped_file = L"C:\\mock\\b.dll";
  EXPECT_EQ(ModulePathText(module, false, words()),
            L"C:\\mock\\a.dll (mapped file: C:\\mock\\b.dll)");
  EXPECT_EQ(ModulePathText(module, true, words()), module.row.nt_path);
}

}  // namespace
}  // namespace qi::services
