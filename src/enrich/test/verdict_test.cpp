// Judge over what Windows reports, the codes and chain states measured on build 26300 among them,
// and which verdicts are kept.

#include "qi/enrich/verdict.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "enricher_fakes.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/signatures.h"

namespace qi::enrich {
namespace {

using native::RevocationMode;
using native::SignatureFacts;
using test::GoodFacts;
using test::OfflineFacts;

constexpr std::uint32_t kUnlistedCode = 0x800B0110;  // CERT_E_WRONG_USAGE

[[nodiscard]] SignatureFacts With(std::uint32_t code) {
  SignatureFacts facts = GoodFacts();
  facts.code = code;
  return facts;
}
[[nodiscard]] SignatureFacts WithChain(SignatureFacts facts, std::uint32_t chain_errors) {
  facts.chain_errors = chain_errors;
  return facts;
}

[[nodiscard]] Verdict VerdictOf(const SignatureFacts& facts) {
  return Judge(facts, RevocationMode::kCacheOnly).verdict;
}

TEST(JudgeTest, CodeZeroAloneIsNotVerified) {
  EXPECT_EQ(VerdictOf(GoodFacts()), Verdict::kVerified);
  EXPECT_EQ(VerdictOf(OfflineFacts()), Verdict::kRevocationUnknown);
  SignatureFacts no_answer = GoodFacts();  // A certificate without a revocation result.
  no_answer.revocation_known = false;
  EXPECT_EQ(VerdictOf(no_answer), Verdict::kRevocationUnknown);
  EXPECT_EQ(VerdictOf(WithChain(GoodFacts(), native::kChainRevoked)), Verdict::kRevoked)
      << "a policy that ignores it";
  EXPECT_EQ(VerdictOf(WithChain(GoodFacts(), native::kChainUntrustedRoot)), Verdict::kNotTrusted);
  EXPECT_EQ(VerdictOf(SignatureFacts{}), Verdict::kNotTrusted) << "no signer";
}

// Whatever the code says, a chain that reports more than a missing revocation status is not
// trusted.
TEST(JudgeTest, OnlyTheRevocationBitsStandBesideAGoodVerdict) {
  constexpr std::uint32_t kRevocation =
      native::kChainRevocationUnknown | native::kChainRevocationOffline;
  constexpr unsigned kBits = 32;
  for (unsigned bit = 0; bit < kBits; ++bit) {
    const std::uint32_t error = std::uint32_t{1} << bit;
    for (const std::uint32_t code : {std::uint32_t{0}, native::kTrustRevocationFailure}) {
      const Signature signature =
          Judge(WithChain(With(code), error | kRevocation), RevocationMode::kOnline);
      if ((error & kRevocation) != 0) {
        EXPECT_EQ(signature.verdict, Verdict::kRevocationUnknown) << bit;
      } else if (error == native::kChainRevoked) {
        EXPECT_EQ(signature.verdict, Verdict::kRevoked);
      } else {
        EXPECT_EQ(signature.verdict, Verdict::kNotTrusted) << bit;
        EXPECT_EQ(signature.chain_errors, error | kRevocation);
      }
    }
  }
  EXPECT_EQ(Judge(With(kUnlistedCode), RevocationMode::kOnline).chain_errors, 0U);
  EXPECT_EQ(
      Judge(WithChain(With(kUnlistedCode), native::kChainNotTimeValid), RevocationMode::kOnline)
          .chain_errors,
      0U)
      << "the code is the reason";
  EXPECT_EQ(
      Judge(WithChain(GoodFacts(), native::kChainNotTimeValid), RevocationMode::kOnline).problem,
      TrustProblem::kExpired);
}

TEST(JudgeTest, APolicyThatNeedsTheStatusGivesTheSameVerdict) {
  for (const std::uint32_t code : {native::kTrustRevocationFailure, native::kCryptNoRevocationCheck,
                                   native::kCryptRevocationOffline}) {
    SignatureFacts facts = OfflineFacts();
    facts.code = code;
    EXPECT_EQ(VerdictOf(facts), Verdict::kRevocationUnknown) << code;
    EXPECT_EQ(VerdictOf(With(code)), Verdict::kRevocationUnknown) << "the code says it: " << code;
    EXPECT_EQ(VerdictOf(WithChain(With(code), native::kChainPartial)), Verdict::kNotTrusted)
        << code;
  }
}

TEST(JudgeTest, ASignerTellsADamagedSignatureFromNone) {
  for (const std::uint32_t code :
       {native::kTrustNoSignature, native::kTrustUnknownFileType, native::kTrustUnknownProvider}) {
    SignatureFacts none;
    none.code = code;
    EXPECT_EQ(VerdictOf(none), Verdict::kUnsigned);
    EXPECT_EQ(VerdictOf(With(code)), Verdict::kDamagedSignature);
  }
}

TEST(JudgeTest, OnlyAFileWindowsFoundNoSignatureInIsUnsigned) {
  SignatureFacts facts;
  facts.code = native::kTrustNoSignature;
  for (const std::uint32_t said : {std::uint32_t{0}, native::kTrustNoSignature,
                                   native::kTrustUnknownFileType, native::kTrustUnknownProvider}) {
    facts.last_error = said;
    EXPECT_EQ(VerdictOf(facts), Verdict::kUnsigned) << said;
  }
  facts.last_error = native::kCryptFileError;
  const Signature failed = Judge(facts, RevocationMode::kOnline);
  EXPECT_EQ(failed.verdict, Verdict::kUnreadable);
  EXPECT_EQ(failed.error, L"WinVerifyTrust: HRESULT 0x80092003");
  constexpr std::uint32_t kNoMemory = 8;  // ERROR_NOT_ENOUGH_MEMORY
  facts.last_error = kNoMemory;
  EXPECT_EQ(Judge(facts, RevocationMode::kOnline).error,
            L"WinVerifyTrust: Win32 error 8 (0x00000008)");
  facts.last_error = native::kTrustNoSignature;
  facts.undecoded = true;
  EXPECT_EQ(VerdictOf(facts), Verdict::kDamagedSignature) << "the file has signature data";
  facts.undecoded = false;
  facts.catalog = true;
  EXPECT_EQ(VerdictOf(facts), Verdict::kDamagedSignature) << "a catalog lists the file";
}

// A read that fails part way leaves the marks of a damaged signature, and the next one can succeed.
TEST(JudgeTest, AFailedReadIsNoDamagedSignature) {
  constexpr std::uint32_t kNoMemory = 8;  // ERROR_NOT_ENOUGH_MEMORY
  SignatureFacts table;
  table.undecoded = true;
  SignatureFacts listed;
  listed.catalog = true;
  for (SignatureFacts facts : {table, listed, GoodFacts()}) {
    facts.code = native::kTrustNoSignature;
    for (const std::uint32_t failure :
         {kNoMemory, native::kCryptFileError, native::kCryptAsn1Memory}) {
      facts.last_error = failure;
      const Signature signature = Judge(facts, RevocationMode::kOnline);
      EXPECT_EQ(signature.verdict, Verdict::kUnreadable) << failure;
      EXPECT_FALSE(CanKeep(signature)) << failure;
    }
  }
  EXPECT_EQ(VerdictOf(With(native::kCryptAsn1Memory)), Verdict::kUnreadable);
}

TEST(JudgeTest, ACodeForBytesThatDoNotDecodeIsADamagedSignature) {
  constexpr std::uint32_t kBadTag = 0x8009310B;  // CRYPT_E_ASN1_BADTAG
  for (const std::uint32_t code : {native::kCryptBadMessage, kBadTag}) {
    SignatureFacts facts;
    facts.code = code;
    EXPECT_EQ(VerdictOf(facts), Verdict::kDamagedSignature) << code;
    facts.code = native::kTrustNoSignature;
    facts.last_error = code;
    EXPECT_EQ(VerdictOf(facts), Verdict::kDamagedSignature) << "the last error: " << code;
  }
}

TEST(JudgeTest, EveryOtherCodeIsNotTrustedWithItsReason) {
  const auto problem = [](std::uint32_t code) {
    const Signature signature = Judge(With(code), RevocationMode::kOnline);
    EXPECT_EQ(signature.verdict, Verdict::kNotTrusted) << code;
    EXPECT_EQ(signature.code, code);
    return signature.problem;
  };
  EXPECT_EQ(problem(native::kTrustBadDigest), TrustProblem::kContentChanged);
  EXPECT_EQ(problem(native::kTrustUntrustedRoot), TrustProblem::kUntrustedRoot);
  EXPECT_EQ(problem(native::kTrustIncompleteChain), TrustProblem::kIncompleteChain);
  EXPECT_EQ(problem(native::kTrustExpired), TrustProblem::kExpired);
  EXPECT_EQ(problem(native::kTrustExplicitDistrust), TrustProblem::kDistrusted);
  EXPECT_EQ(problem(kUnlistedCode), TrustProblem::kOther);
  EXPECT_EQ(problem(native::kTrustBadAlgorithm), TrustProblem::kOther);
}

TEST(JudgeTest, RevokedAndUnreadable) {
  EXPECT_EQ(VerdictOf(With(native::kTrustRevoked)), Verdict::kRevoked);
  EXPECT_EQ(VerdictOf(With(native::kCryptRevoked)), Verdict::kRevoked);
  const Signature unreadable = Judge(With(native::kCryptFileError), RevocationMode::kOnline);
  EXPECT_EQ(unreadable.verdict, Verdict::kUnreadable);
  EXPECT_EQ(unreadable.error, L"WinVerifyTrust: HRESULT 0x80092003");
}

TEST(JudgeTest, TheSignersNameIsOneLine) {
  SignatureFacts facts = GoodFacts();
  facts.signer = L"Mock\r\n\x1B[31mSigner";
  facts.catalog = true;
  const Signature signature = Judge(facts, RevocationMode::kOnline);
  EXPECT_EQ(signature.signer, L"Mock   [31mSigner");
  for (const wchar_t control : {L'\x7F', L'\x80', L'\x9B', L'\x9F'}) {
    facts.signer = std::wstring(1, control) + L"31mMock";
    EXPECT_EQ(Judge(facts, RevocationMode::kOnline).signer, L" 31mMock");
  }
  facts.signer = L"Mock\xA0Signer";
  EXPECT_EQ(Judge(facts, RevocationMode::kOnline).signer, facts.signer);
  EXPECT_TRUE(signature.catalog);
  EXPECT_EQ(signature.mode, RevocationMode::kOnline);
}

TEST(CanKeepTest, NotWhatAServerCanChangeNorAFailedCheck) {
  const auto keep = [](Verdict verdict, RevocationMode mode,
                       TrustProblem problem = TrustProblem::kContentChanged) {
    return CanKeep(Signature{.verdict = verdict, .mode = mode, .problem = problem});
  };
  for (const RevocationMode mode : {RevocationMode::kOnline, RevocationMode::kCacheOnly}) {
    EXPECT_TRUE(keep(Verdict::kVerified, mode));
    EXPECT_TRUE(keep(Verdict::kUnsigned, mode));
    EXPECT_TRUE(keep(Verdict::kDamagedSignature, mode));
    EXPECT_TRUE(keep(Verdict::kRevoked, mode));
    EXPECT_TRUE(keep(Verdict::kNotTrusted, mode, TrustProblem::kContentChanged));
    EXPECT_FALSE(keep(Verdict::kNotTrusted, mode, TrustProblem::kOther));
    EXPECT_FALSE(keep(Verdict::kUnreadable, mode));
    EXPECT_FALSE(keep(Verdict::kChanged, mode));
    EXPECT_FALSE(keep(Verdict::kNotChecked, mode));
    const bool cache_only = mode == RevocationMode::kCacheOnly;
    EXPECT_EQ(keep(Verdict::kRevocationUnknown, mode), cache_only);
    EXPECT_EQ(keep(Verdict::kNotTrusted, mode, TrustProblem::kIncompleteChain), cache_only);
    EXPECT_EQ(keep(Verdict::kNotTrusted, mode, TrustProblem::kUntrustedRoot), cache_only);
  }
}

}  // namespace
}  // namespace qi::enrich
