// ReadSignature online: the certificates' servers are asked for revocation data, so this test needs
// the Internet and runs in the online lane only.

#include <gtest/gtest.h>

#include "qi/native/open_file.h"
#include "qi/native/signatures.h"
#include "qi/test_support/result_value.h"
#include "signature_fixtures.h"

namespace qi::native {
namespace {

TEST(SignaturesOnlineTest, TheServersGiveTheRevocationStatus) {
  const Result<OpenFile> file = OpenFile::Open(test::EmbeddedSignedFile().wstring());
  ASSERT_TRUE(file) << file.error().ToString();
  const SignatureFacts facts =
      test_support::ValueOf(ReadSignature(*file, RevocationMode::kOnline, SignatureData::kPresent))
          .value_or(SignatureFacts{});
  EXPECT_EQ(facts.code, 0U);
  EXPECT_TRUE(facts.has_signer);
  EXPECT_TRUE(facts.revocation_known) << "0x" << std::hex << facts.chain_errors;
}

}  // namespace
}  // namespace qi::native
