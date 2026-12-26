// AddChain: a chain whose root only a store beside the machine's trusts. ReadSignature's tests
// cover the roots the machine trusts.

#include "signature_chain.h"

#include <gtest/gtest.h>
#include <wil/resource.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "qi/native/signatures.h"

namespace qi::native::detail {
namespace {

using unique_chain_engine =
    wil::unique_any<HCERTCHAINENGINE, decltype(&CertFreeCertificateChainEngine),
                    CertFreeCertificateChainEngine>;

// A self-signed certificate, "Mock Root", valid from 2020 to 2120. Its key is not kept.
constexpr std::string_view kMockRoot =
    "MIIBSjCB8aADAgECAgEBMAoGCCqGSM49BAMCMBQxEjAQBgNVBAMMCU1vY2sgUm9vdDAgFw0yMDAxMDEw"
    "MDAwMDBaGA8yMTIwMDEwMTAwMDAwMFowFDESMBAGA1UEAwwJTW9jayBSb290MFkwEwYHKoZIzj0CAQYI"
    "KoZIzj0DAQcDQgAEbFmzvNjYOTOGZ/w3WOz4l7IX8Q4or3/gsn/eIL7x0xsOeX0bdiXlJOisnvq7lVHY"
    "gU45AC2IsCkU37k1u7Tx2aMyMDAwDwYDVR0TAQH/BAUwAwEB/zAdBgNVHQ4EFgQUTsWds4kwpLkB282U"
    "JQ/DuZQ4TqgwCgYIKoZIzj0EAwIDSAAwRQIhAKK+tnjCbe+hI/WmJvEowgjPe9tpK973nF8Wlq+llQGD"
    "AiA/W0M9v+KYzeNmRCV10Ye1dXGWNcCcQ7Xw5AQFLF9Nlw==";

[[nodiscard]] wil::unique_cert_context MockRoot() {
  const std::string text(kMockRoot);
  DWORD size = 0;
  if (CryptStringToBinaryA(text.c_str(), 0, CRYPT_STRING_BASE64, nullptr, &size, nullptr,
                           nullptr) == FALSE) {
    ADD_FAILURE() << "CryptStringToBinaryA: " << GetLastError();
    return {};
  }
  std::vector<BYTE> bytes(size);
  if (CryptStringToBinaryA(text.c_str(), 0, CRYPT_STRING_BASE64, bytes.data(), &size, nullptr,
                           nullptr) == FALSE) {
    ADD_FAILURE() << "CryptStringToBinaryA: " << GetLastError();
    return {};
  }
  return wil::unique_cert_context(
      CertCreateCertificateContext(X509_ASN_ENCODING, bytes.data(), size));
}

// The chain of `certificate` where only the certificate itself is a trusted root, as a store of the
// current user can make it. The user's own store is left alone: Windows asks before it adds a root.
[[nodiscard]] wil::unique_cert_chain_context ChainTrustingOnly(const CERT_CONTEXT* certificate) {
  const wil::unique_hcertstore roots(
      CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, CERT_STORE_CREATE_NEW_FLAG, nullptr));
  EXPECT_NE(
      CertAddCertificateContextToStore(roots.get(), certificate, CERT_STORE_ADD_ALWAYS, nullptr),
      FALSE);
  CERT_CHAIN_ENGINE_CONFIG config{};
  config.cbSize = sizeof(config);
  config.hExclusiveRoot = roots.get();
  unique_chain_engine engine;
  EXPECT_NE(CertCreateCertificateChainEngine(&config, &engine), FALSE) << GetLastError();
  CERT_CHAIN_PARA parameters{};
  parameters.cbSize = sizeof(parameters);
  wil::unique_cert_chain_context chain;
  EXPECT_NE(CertGetCertificateChain(engine.get(), certificate, nullptr, nullptr, &parameters,
                                    CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL, nullptr, &chain),
            FALSE)
      << GetLastError();
  return chain;
}

TEST(SignatureChainTest, ARootTheMachineDoesNotTrustIsUntrusted) {
  const wil::unique_cert_context root = MockRoot();
  ASSERT_TRUE(root);
  const wil::unique_cert_chain_context chain = ChainTrustingOnly(root.get());
  ASSERT_TRUE(chain);
  ASSERT_EQ(chain.get()->TrustStatus.dwErrorStatus, 0U);
  CRYPT_PROVIDER_SGNR signer{};
  signer.cbStruct = sizeof(signer);
  signer.pChainContext = chain.get();
  SignatureFacts facts;
  facts.revocation_known = true;
  AddChain(signer, RevocationMode::kCacheOnly, facts);
  EXPECT_EQ(facts.code, kTrustUntrustedRoot);
  EXPECT_EQ(facts.chain_errors, kChainUntrustedRoot);
  EXPECT_TRUE(facts.revocation_known);
}

TEST(SignatureChainTest, AnotherProblemKeepsItsCode) {
  const wil::unique_cert_context root = MockRoot();
  ASSERT_TRUE(root);
  const wil::unique_cert_chain_context chain = ChainTrustingOnly(root.get());
  ASSERT_TRUE(chain);
  CRYPT_PROVIDER_SGNR signer{};
  signer.cbStruct = sizeof(signer);
  signer.pChainContext = chain.get();
  SignatureFacts facts;
  facts.code = kTrustBadDigest;
  AddChain(signer, RevocationMode::kCacheOnly, facts);
  EXPECT_EQ(facts.code, kTrustBadDigest);
  EXPECT_EQ(facts.chain_errors, kChainUntrustedRoot);
}

}  // namespace
}  // namespace qi::native::detail
