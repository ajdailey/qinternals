#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "qi/common/expected.h"
#include "qi/native/values.h"

namespace qi::enrich {

enum class Verdict : std::uint8_t {
  kVerified,  // A trusted signature, none of its certificates revoked.
  // As kVerified, but whether a certificate was revoked is not known: never show it as plain
  // "verified". With RevocationMode::kCacheOnly the servers were not asked; with kOnline they gave
  // no answer.
  kRevocationUnknown,
  kUnsigned,  // No signature in the file, and none in a catalog on this system.
  // The file has a signature that cannot be read whole, or a catalog that lists it has.
  kDamagedSignature,
  kNotTrusted,  // Signature::problem says why.
  kRevoked,     // A certificate of the signature was revoked.
  kUnreadable,  // The file, or the system's catalogs, could not be read: Signature::error.
  // The file changed during the check: its content, or only its name, its links or its attributes.
  kChanged,
  kNotChecked,  // On a share, and nobody asked for this file.
};
inline constexpr std::size_t kVerdictCount = 9;

// Why a signature is not trusted; Signature::chain_errors holds the reason unless it is 0, else
// Signature::code.
enum class TrustProblem : std::uint8_t {
  kContentChanged,   // The file differs from what was signed.
  kUntrustedRoot,    // Its certificates lead to a root this system does not trust.
  kIncompleteChain,  // An issuer certificate is missing.
  kExpired,          // A certificate has expired, with no time stamp from before.
  kDistrusted,       // An administrator or Windows blocked a certificate.
  kOther,            // Any other code, one of a check that failed itself among them.
};
inline constexpr std::size_t kTrustProblemCount = 6;

struct Signature {
  Verdict verdict = Verdict::kNotChecked;
  native::RevocationMode mode = native::RevocationMode::kCacheOnly;  // Of the check that gave it.
  TrustProblem problem = TrustProblem::kOther;                       // For kNotTrusted.
  std::uint32_t code = 0;  // WinVerifyTrust's return code, which alone gives no verdict.
  // CERT_TRUST_* error bits of the certificate chains, when they are the reason for kNotTrusted
  // although `code` names none; else 0.
  std::uint32_t chain_errors = 0;
  // The display name of the signer's certificate, on one line; empty without one. It says who
  // signed only under a verified verdict: anybody can put a name in a certificate.
  std::wstring signer{};
  bool catalog = false;  // The signature is in a catalog of this system, not in the file.
  std::wstring error{};  // For kUnreadable.

  friend bool operator==(const Signature&, const Signature&) = default;
};

// What a file's version resource says of it, each on one line. Empty where it says nothing, and all
// empty for a file that is no program or has no version resource.
struct VersionFacts {
  std::wstring company{};
  std::wstring description{};
  std::wstring product{};
  std::wstring file_version{};  // "a.b.c.d".

  friend bool operator==(const VersionFacts&, const VersionFacts&) = default;
};

// The facts of one file, all read through one open of it.
struct FileFacts {
  std::optional<Signature> signature{};           // nullopt: not asked for.
  std::optional<Result<VersionFacts>> version{};  // nullopt: not asked for.
};

}  // namespace qi::enrich
