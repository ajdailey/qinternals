#pragma once

#include <cstdint>
#include <string>

#include "qi/common/expected.h"
#include "qi/native/open_file.h"
#include "qi/native/values.h"

namespace qi::native {

// WinVerifyTrust's codes a caller tells apart.
inline constexpr std::uint32_t kTrustNoSignature = 0x800B0100;       // TRUST_E_NOSIGNATURE
inline constexpr std::uint32_t kTrustUnknownFileType = 0x800B0003;   // TRUST_E_SUBJECT_FORM_UNKNOWN
inline constexpr std::uint32_t kTrustUnknownProvider = 0x800B0001;   // TRUST_E_PROVIDER_UNKNOWN
inline constexpr std::uint32_t kTrustBadDigest = 0x80096010;         // TRUST_E_BAD_DIGEST
inline constexpr std::uint32_t kTrustExplicitDistrust = 0x800B0111;  // TRUST_E_EXPLICIT_DISTRUST
inline constexpr std::uint32_t kTrustExpired = 0x800B0101;           // CERT_E_EXPIRED
inline constexpr std::uint32_t kTrustUntrustedRoot = 0x800B0109;     // CERT_E_UNTRUSTEDROOT
inline constexpr std::uint32_t kTrustIncompleteChain = 0x800B010A;   // CERT_E_CHAINING
inline constexpr std::uint32_t kTrustRevoked = 0x800B010C;           // CERT_E_REVOKED
inline constexpr std::uint32_t kTrustRevocationFailure = 0x800B010E;  // CERT_E_REVOCATION_FAILURE
inline constexpr std::uint32_t kCryptRevoked = 0x80092010;            // CRYPT_E_REVOKED
inline constexpr std::uint32_t kCryptNoRevocationCheck = 0x80092012;  // CRYPT_E_NO_REVOCATION_CHECK
inline constexpr std::uint32_t kCryptRevocationOffline = 0x80092013;  // CRYPT_E_REVOCATION_OFFLINE
inline constexpr std::uint32_t kCryptFileError = 0x80092003;          // CRYPT_E_FILE_ERROR

inline constexpr std::uint32_t kCryptBadMessage = 0x8009200D;  // CRYPT_E_BAD_MSG
// The first and last of the codes for ASN.1 that cannot be decoded.
inline constexpr std::uint32_t kCryptAsn1First = 0x80093100;  // CRYPT_E_ASN1_ERROR
inline constexpr std::uint32_t kCryptAsn1Last = 0x800931FF;
inline constexpr std::uint32_t kCryptAsn1Memory = 0x80093106;    // CRYPT_E_ASN1_MEMORY
inline constexpr std::uint32_t kTrustBadAlgorithm = 0x80090008;  // NTE_BAD_ALGID

// The codes of WinVerifyTrust that say there is no signature.
[[nodiscard]] constexpr bool SaysNoSignature(std::uint32_t code) noexcept {
  return code == kTrustNoSignature || code == kTrustUnknownFileType ||
         code == kTrustUnknownProvider;
}

// The codes for bytes that are no signature message; kCryptAsn1Memory is a failure to read. A
// signature whose first bytes are overwritten gives kCryptBadMessage (measured on 20348 and 26100).
[[nodiscard]] constexpr bool SaysUndecodable(std::uint32_t code) noexcept {
  return code == kCryptBadMessage ||
         (code >= kCryptAsn1First && code <= kCryptAsn1Last && code != kCryptAsn1Memory);
}

// CERT_TRUST_* error bits of a certificate chain.
inline constexpr std::uint32_t kChainNotTimeValid = 0x00000001;
inline constexpr std::uint32_t kChainRevoked = 0x00000004;
inline constexpr std::uint32_t kChainBadSignature = 0x00000008;
inline constexpr std::uint32_t kChainUntrustedRoot = 0x00000020;
inline constexpr std::uint32_t kChainRevocationUnknown = 0x00000040;
inline constexpr std::uint32_t kChainPartial = 0x00010000;
inline constexpr std::uint32_t kChainRevocationOffline = 0x01000000;
inline constexpr std::uint32_t kChainExplicitDistrust = 0x04000000;

// What Windows reports of a file's signature, with no verdict. The code alone does not give one:
// it can be 0 although no revocation data was found, and a damaged signature has the code of no
// signature.
struct SignatureFacts {
  // WinVerifyTrust's return code: 0, or one of the HRESULTs above or another. kTrustUntrustedRoot
  // also stands for a 0 that rests on a root of the current user alone.
  std::uint32_t code = 0;
  // GetLastError after the call. With kTrustNoSignature, a code that neither SaysNoSignature nor
  // SaysUndecodable is a failure to read; 0 says nothing.
  std::uint32_t last_error = 0;
  bool catalog = false;  // The signature is in a catalog, not in the file.
  // The signature names a signer. With kTrustNoSignature it is then one that cannot be read whole.
  bool has_signer = false;
  bool undecoded = false;  // SignatureData::kPresent, and no signer could be read from it.
  std::wstring signer{};   // The display name of the signer's certificate.
  // The chains' error bits, the signer's and the time stamp's together.
  std::uint32_t chain_errors = 0;
  // Every certificate below a root has a revocation answer, good or revoked.
  bool revocation_known = false;
};

// Whether the file has a place for signatures that is not empty: a PE image's certificate table.
enum class SignatureData : std::uint8_t { kNone, kPresent };

// Reads the signature in the file, else the one a catalog on this system holds for the file's
// SHA-256 hash, else for its SHA-1 hash. Among several catalogs the first that verifies decides,
// else the first that names a signer. For a file whose signature data does not decode, or whose
// signature only lacks a trusted root or an issuer certificate, only a catalog that verifies takes
// the place of the file's own result: the hash leaves the signature data out.
// WinVerifyTrust under WINTRUST_ACTION_GENERIC_VERIFY_V2, without any window. A signature whose
// root only the current user trusts, not this machine, gets kTrustUntrustedRoot. Fails when the
// file cannot be read, or has no signature and the catalogs cannot be searched.
//
// Reads the whole file and cannot be interrupted. With kOnline Windows also asks the servers the
// certificates name for revocation data and for a missing issuer certificate, which can take 40 s
// or more when they do not answer: call it on an abandonable thread.
[[nodiscard]] Result<SignatureFacts> ReadSignature(const OpenFile& file, RevocationMode mode,
                                                   SignatureData data);

}  // namespace qi::native
