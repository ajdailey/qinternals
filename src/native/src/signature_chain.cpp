#include "signature_chain.h"

#include <wil/resource.h>

#include <algorithm>
#include <span>

namespace qi::native::detail {
namespace {

// The chain's root is not one Windows trusts, whatever the reason.
constexpr DWORD kNoTrustedRoot =
    CERT_TRUST_IS_UNTRUSTED_ROOT | CERT_TRUST_IS_PARTIAL_CHAIN | CERT_TRUST_IS_EXPLICIT_DISTRUST;

// Whether the certificate has a revocation answer. A root has none: the check leaves it out.
[[nodiscard]] bool RevocationKnown(const CERT_CHAIN_ELEMENT& element) noexcept {
  if ((element.TrustStatus.dwInfoStatus & CERT_TRUST_IS_SELF_SIGNED) != 0) {
    return true;
  }
  const CERT_REVOCATION_INFO* info = element.pRevocationInfo;
  return info != nullptr &&
         (info->dwRevocationResult == ERROR_SUCCESS || info->dwRevocationResult == kCryptRevoked);
}

}  // namespace

DWORD RootErrors(HCERTCHAINENGINE engine, const CERT_CONTEXT* root,
                 const CRYPT_PROVIDER_SGNR& signer, RevocationMode mode) noexcept {
  CERT_CHAIN_PARA parameters{};
  parameters.cbSize = sizeof(parameters);
  const DWORD flags =
      mode == RevocationMode::kCacheOnly ? DWORD{CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL} : DWORD{0};
  FILETIME as_of = signer.sftVerifyAsOf;
  const bool has_time = as_of.dwLowDateTime != 0 || as_of.dwHighDateTime != 0;
  wil::unique_cert_chain_context chain;
  if (CertGetCertificateChain(engine, root, has_time ? &as_of : nullptr, nullptr, &parameters,
                              flags, nullptr, &chain) == FALSE) {
    return CERT_TRUST_IS_UNTRUSTED_ROOT;
  }
  return chain.get()->TrustStatus.dwErrorStatus;
}

void AddChain(const CRYPT_PROVIDER_SGNR& signer, RevocationMode mode, SignatureFacts& facts) {
  const CERT_CHAIN_CONTEXT* context = signer.pChainContext;
  if (context == nullptr) {
    facts.revocation_known = false;
    return;
  }
  const std::span chains(context->rgpChain, context->cChain);
  for (const CERT_SIMPLE_CHAIN* chain : chains) {
    for (const CERT_CHAIN_ELEMENT* element : std::span(chain->rgpElement, chain->cElement)) {
      facts.revocation_known = facts.revocation_known && RevocationKnown(*element);
    }
  }
  facts.chain_errors |= context->TrustStatus.dwErrorStatus;
  if ((context->TrustStatus.dwErrorStatus & kNoTrustedRoot) != 0) {
    return;  // Without the current user's roots it is no better.
  }
  const bool trusted = std::ranges::all_of(chains, [&signer, mode](const CERT_SIMPLE_CHAIN* chain) {
    const std::span elements(chain->rgpElement, chain->cElement);
    return !elements.empty() &&
           (RootErrors(HCCE_LOCAL_MACHINE, elements.back()->pCertContext, signer, mode) &
            kNoTrustedRoot) == 0;
  });
  if (!trusted) {
    facts.chain_errors |= kChainUntrustedRoot;
    facts.code = facts.code == 0 ? kTrustUntrustedRoot : facts.code;
  }
}

}  // namespace qi::native::detail
