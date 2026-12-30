#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "qi/common/expected.h"
#include "qi/native/values.h"
#include "qi/paths/file_identity.h"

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
  // A process's image in memory differs from its file (Signature::image says where): it runs code
  // the file does not hold, whatever the file's signature.
  kImageDiffers,
  // In place of kVerified and kRevocationUnknown: a process maps its file so often that not every
  // mapping was compared, and no difference was found in the others.
  kPartlyCompared,
};
inline constexpr std::size_t kVerdictCount = 11;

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
  // The display name of the signer's certificate, exact; empty without one. It says who
  // signed only under a verified verdict: anybody can put a name in a certificate.
  std::wstring signer{};
  bool catalog = false;  // The signature is in a catalog of this system, not in the file.
  std::wstring error{};  // For kUnreadable.
  // A process's image: where it differs from its file under kImageDiffers, else why it, or a
  // mapping of it, was not compared; empty when it matched, for no process, and under
  // kPartlyCompared when only the number of mappings was the reason.
  std::wstring image{};
  bool revocation_known = true;  // Under kPartlyCompared: false in place of kRevocationUnknown.

  friend bool operator==(const Signature&, const Signature&) = default;
};

// Whether the verdict trusts the file and, for a process, no part of its image was left out for the
// number of its mappings.
[[nodiscard]] inline bool TrustsFile(const Signature& signature) noexcept {
  return signature.verdict == Verdict::kVerified ||
         signature.verdict == Verdict::kRevocationUnknown;
}

// Whether the signer's name says who signed: anybody can put a name in a certificate, so only under
// a verdict that trusts it.
[[nodiscard]] inline bool SignerKnown(const Signature& signature) noexcept {
  return TrustsFile(signature) || signature.verdict == Verdict::kPartlyCompared;
}

// What a file's version resource says of it, exact but for the blanks around it. Empty where it
// says nothing, and all empty for a file that is no program or has no version resource.
struct VersionFacts {
  std::wstring company{};
  std::wstring description{};
  std::wstring product{};
  std::wstring file_version{};  // "a.b.c.d".

  friend bool operator==(const VersionFacts&, const VersionFacts&) = default;
};

// The rule of pe::FindPackedSign that matched, in its order.
enum class PackedRule : std::uint8_t {
  kSectionName,             // A section has the name of a packer's.
  kWritableEntryPoint,      // The entry point is in a section that is writable and executable.
  kEmptyExecutableSection,  // An executable section has no bytes in the file.
};
inline constexpr std::size_t kPackedRuleCount = 3;

// A sign, and no proof, that a program is packed: compressed or encrypted until it runs.
struct PackedSign {
  PackedRule rule = PackedRule::kSectionName;
  std::wstring section{};  // The name of the section that matched, exact.

  friend bool operator==(const PackedSign&, const PackedSign&) = default;
};

// The facts of one file, all read through one open of it. Each is nullopt when not asked for.
struct FileFacts {
  // The file they are of, in every answer; an error where it was not opened or changed meanwhile.
  std::optional<Result<paths::FileIdentity>> file{};
  // Its volume identifies a file by the place of its directory entry (FAT, exFAT, or not known):
  // another file moved there takes `file`'s identity.
  bool entry_place_ids = false;
  std::optional<Signature> signature{};
  std::optional<Result<VersionFacts>> version{};
  // No sign for a file that is no program.
  std::optional<Result<std::optional<PackedSign>>> packed{};

  friend bool operator==(const FileFacts&, const FileFacts&) = default;
};

}  // namespace qi::enrich
