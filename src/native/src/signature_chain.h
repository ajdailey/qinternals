#pragma once

// clang-format off
#include <windows.h>  // First: the others need its types.
#include <wincrypt.h>
#include <wintrust.h>
// clang-format on

#include "qi/native/signatures.h"
#include "qi/native/values.h"

namespace qi::native::detail {

// Adds a signer's chain to `facts`: the file's signer, or the signer of its time stamp.
//
// Windows checks a signature with the roots of the current user, a store any program of the user
// can write. A chain that ends in a root only that store trusts gets kChainUntrustedRoot, and a
// code of 0 becomes kTrustUntrustedRoot. The roots of a domain's policy and of an enterprise are in
// the machine's stores and stay trusted. With kOnline Windows can ask its update server for a root.
void AddChain(const CRYPT_PROVIDER_SGNR& signer, RevocationMode mode, SignatureFacts& facts);

}  // namespace qi::native::detail
