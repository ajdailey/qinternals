#pragma once

// clang-format off
#include <windows.h>  // First: the others need its types.
#include <wincrypt.h>
#include <wintrust.h>
// clang-format on

#include "qi/native/signatures.h"
#include "qi/native/values.h"

namespace qi::native::detail {

// The CERT_TRUST_* errors of `root` for `engine` at the time WinVerifyTrust checked `signer`
// (sftVerifyAsOf): the time stamp's, or the time of the check without one. Windows distrusts some
// roots only from a date on, so a root judged at another time can get another answer. The time does
// not make a root trusted that is not in the engine's stores. A time of zero, which Windows does
// not document, counts as now. A failed call is CERT_TRUST_IS_UNTRUSTED_ROOT.
[[nodiscard]] DWORD RootErrors(HCERTCHAINENGINE engine, const CERT_CONTEXT* root,
                               const CRYPT_PROVIDER_SGNR& signer, RevocationMode mode) noexcept;

// Adds a signer's chain to `facts`: the file's signer, or the signer of its time stamp.
//
// Windows checks a signature with the roots of the current user, a store any program of the user
// can write. A chain that ends in a root only that store trusts gets kChainUntrustedRoot, and a
// code of 0 becomes kTrustUntrustedRoot. The roots of a domain's policy and of an enterprise are in
// the machine's stores and stay trusted. With kOnline Windows can ask its update server for a root.
void AddChain(const CRYPT_PROVIDER_SGNR& signer, RevocationMode mode, SignatureFacts& facts);

}  // namespace qi::native::detail
