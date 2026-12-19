#include "qi/enrich/verdict.h"

#include <bit>
#include <cstdint>

#include "one_line.h"
#include "qi/common/error.h"

namespace qi::enrich {
namespace {

using native::RevocationMode;
using native::SignatureFacts;

// The failure to read that Windows reports, as its code or beside its code of no signature; 0
// without one.
[[nodiscard]] std::uint32_t ReadFailure(const SignatureFacts& facts) noexcept {
  if (facts.code == native::kCryptFileError || facts.code == native::kCryptAsn1Memory) {
    return facts.code;
  }
  return facts.code == native::kTrustNoSignature && !native::SaysNoSignature(facts.last_error) &&
                 !native::SaysUndecodable(facts.last_error)
             ? facts.last_error
             : 0;
}

// Whether there is a signature that cannot be read whole, in the file or in a catalog that lists
// it.
[[nodiscard]] bool IsDamaged(const SignatureFacts& facts) noexcept {
  return native::SaysUndecodable(facts.code) ||
         (native::SaysNoSignature(facts.code) &&
          (facts.has_signer || facts.undecoded || facts.catalog ||
           native::SaysUndecodable(facts.last_error)));
}

void SetUnreadable(Signature& signature, std::uint32_t code) {
  constexpr std::uint32_t kFailureBit = 0x80000000U;  // Of an HRESULT.
  signature.verdict = Verdict::kUnreadable;
  signature.error = ((code & kFailureBit) != 0
                         ? Error::HResult(std::bit_cast<std::int32_t>(code), L"WinVerifyTrust")
                         : Error::Win32(code, L"WinVerifyTrust"))
                        .ToString();
}

// Codes of a check whose one problem is the missing revocation status, under a policy that does not
// allow that.
[[nodiscard]] bool SaysRevocationUnknown(std::uint32_t code) noexcept {
  return code == native::kTrustRevocationFailure || code == native::kCryptNoRevocationCheck ||
         code == native::kCryptRevocationOffline;
}

[[nodiscard]] TrustProblem ProblemOf(std::uint32_t code) noexcept {
  switch (code) {
    case native::kTrustBadDigest:
      return TrustProblem::kContentChanged;
    case native::kTrustUntrustedRoot:
      return TrustProblem::kUntrustedRoot;
    case native::kTrustIncompleteChain:
      return TrustProblem::kIncompleteChain;
    case native::kTrustExpired:
      return TrustProblem::kExpired;
    case native::kTrustExplicitDistrust:
      return TrustProblem::kDistrusted;
    default:
      return TrustProblem::kOther;
  }
}

void SetNotTrusted(Signature& signature, TrustProblem problem) noexcept {
  signature.verdict = Verdict::kNotTrusted;
  signature.problem = problem;
}

// The verdict when Windows' code names no problem but the revocation status at most. A chain can
// report another one all the same: the user's policy settings make Windows accept, for one, an
// expired certificate.
void JudgeChains(const SignatureFacts& facts, Signature& signature) noexcept {
  constexpr std::uint32_t kRevocation =
      native::kChainRevocationUnknown | native::kChainRevocationOffline;
  const std::uint32_t errors = facts.chain_errors;
  if ((errors & native::kChainExplicitDistrust) != 0) {
    SetNotTrusted(signature, TrustProblem::kDistrusted);
  } else if ((errors & native::kChainUntrustedRoot) != 0) {
    SetNotTrusted(signature, TrustProblem::kUntrustedRoot);
  } else if ((errors & native::kChainPartial) != 0) {
    SetNotTrusted(signature, TrustProblem::kIncompleteChain);
  } else if ((errors & native::kChainNotTimeValid) != 0) {
    SetNotTrusted(signature, TrustProblem::kExpired);
  } else if ((errors & ~kRevocation) != 0 || !facts.has_signer) {
    SetNotTrusted(signature, TrustProblem::kOther);
  } else if (facts.code != 0 || !facts.revocation_known || errors != 0) {
    signature.verdict = Verdict::kRevocationUnknown;
  } else {
    signature.verdict = Verdict::kVerified;
  }
  if (signature.verdict == Verdict::kNotTrusted) {
    signature.chain_errors = errors;
  }
}

}  // namespace

Signature Judge(const SignatureFacts& facts, RevocationMode mode) {
  Signature signature{.mode = mode,
                      .code = facts.code,
                      .signer = detail::OneLine(facts.signer),
                      .catalog = facts.catalog};
  // A failed read first: what it left out looks like a damaged signature.
  if (const std::uint32_t failure = ReadFailure(facts); failure != 0) {
    SetUnreadable(signature, failure);
  } else if (IsDamaged(facts)) {
    signature.verdict = Verdict::kDamagedSignature;
  } else if (native::SaysNoSignature(facts.code)) {
    signature.verdict = Verdict::kUnsigned;
  } else if (facts.code == native::kTrustBadDigest) {
    SetNotTrusted(signature, TrustProblem::kContentChanged);
  } else if (facts.code == native::kTrustRevoked || facts.code == native::kCryptRevoked ||
             (facts.chain_errors & native::kChainRevoked) != 0) {
    signature.verdict = Verdict::kRevoked;
  } else if (facts.code == 0 || SaysRevocationUnknown(facts.code)) {
    JudgeChains(facts, signature);
  } else {
    SetNotTrusted(signature, ProblemOf(facts.code));
  }
  return signature;
}

bool CanKeep(const Signature& signature) noexcept {
  const bool online = signature.mode == RevocationMode::kOnline;
  switch (signature.verdict) {
    case Verdict::kVerified:
    case Verdict::kUnsigned:
    case Verdict::kDamagedSignature:
    case Verdict::kRevoked:
      return true;
    case Verdict::kRevocationUnknown:
      return !online;
    case Verdict::kNotTrusted:
      // kOther holds the failures of the check itself, such as no memory.
      return signature.problem != TrustProblem::kOther &&
             (!online || (signature.problem != TrustProblem::kUntrustedRoot &&
                          signature.problem != TrustProblem::kIncompleteChain));
    case Verdict::kUnreadable:
    case Verdict::kChanged:
    case Verdict::kNotChecked:
    case Verdict::kImageDiffers:
      return false;
  }
  return false;
}

}  // namespace qi::enrich
