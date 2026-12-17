// FindInCatalogs and DecidingSignature over searches set by the test: the two hashes, the catalog
// that decides, and which results of the file itself are searched for.

#include "catalog_search.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/signatures.h"

namespace qi::native::detail {
namespace {

using Found = Result<std::optional<SignatureFacts>>;

constexpr std::uint32_t kErrorCrc = 23;

// What a catalog with this signature reports; without a name, one that names no signer.
[[nodiscard]] SignatureFacts Catalog(std::uint32_t code, const std::wstring& signer = {}) {
  SignatureFacts facts;
  facts.code = code;
  facts.catalog = true;
  facts.has_signer = !signer.empty();
  facts.signer = signer;
  return facts;
}

// A search that gives `found` one after the other, then its end.
[[nodiscard]] NextCatalog SearchOver(std::vector<Found> found) {
  return [found = std::move(found), next = std::size_t{0}]() mutable -> Found {
    return next < found.size() ? found.at(next++) : Found(std::nullopt);
  };
}

// The result when SHA-256 finds `catalogs`, and SHA-1 none.
[[nodiscard]] Found Find(const std::vector<Found>& catalogs) {
  return FindInCatalogs([&catalogs](CatalogHash hash) -> Result<NextCatalog> {
    return SearchOver(hash == CatalogHash::kSha256 ? catalogs : std::vector<Found>{});
  });
}

// The signer that decides; empty after a failure or without a catalog.
[[nodiscard]] std::wstring SignerAmong(const std::vector<Found>& catalogs) {
  return Find(catalogs).value_or(std::nullopt).value_or(SignatureFacts{}).signer;
}

TEST(CatalogSearchTest, Sha1IsSearchedWhenNoCatalogListsTheFileBySha256) {
  std::vector<CatalogHash> searched;
  const auto find = [&searched](CatalogHash listed) {
    searched.clear();
    return FindInCatalogs([&searched, listed](CatalogHash hash) -> Result<NextCatalog> {
      searched.push_back(hash);
      return SearchOver(hash == listed ? std::vector<Found>{Catalog(kTrustRevoked, L"Mock")}
                                       : std::vector<Found>{});
    });
  };
  const Found by_sha1 = find(CatalogHash::kSha1);
  ASSERT_TRUE(by_sha1 && by_sha1->has_value());
  EXPECT_EQ(searched, (std::vector<CatalogHash>{CatalogHash::kSha256, CatalogHash::kSha1}));
  const Found by_sha256 = find(CatalogHash::kSha256);
  ASSERT_TRUE(by_sha256 && by_sha256->has_value());
  EXPECT_EQ(searched, std::vector<CatalogHash>{CatalogHash::kSha256})
      << "a catalog that does not verify is an answer too";
}

TEST(CatalogSearchTest, AFileInNoCatalogHasNoSignature) {
  const Found none = Find({});
  ASSERT_TRUE(none);
  EXPECT_FALSE(none->has_value());
}

TEST(CatalogSearchTest, TheFirstThatVerifiesElseTheFirstWithASignerDecides) {
  EXPECT_EQ(SignerAmong({Catalog(kTrustRevoked, L"Revoked"), Catalog(0, L"Good"),
                         Catalog(0, L"Not reached")}),
            L"Good");
  EXPECT_EQ(SignerAmong({Catalog(kTrustNoSignature), Catalog(kTrustRevoked, L"Revoked"),
                         Catalog(kTrustUntrustedRoot, L"Other"), Catalog(kTrustNoSignature)}),
            L"Revoked");
  const Found unreadable = Find({Catalog(kCryptFileError), Catalog(kTrustNoSignature)});
  ASSERT_TRUE(unreadable && unreadable->has_value());
  EXPECT_EQ(unreadable->value_or(SignatureFacts{}).code, kCryptFileError);
}

TEST(CatalogSearchTest, ASearchThatDoesNotReachItsEndFailsWithoutASigner) {
  const Found failed = std::unexpected(Error::Win32(kErrorCrc, L"mock search"));
  EXPECT_EQ(SignerAmong({Catalog(kTrustRevoked, L"Revoked"), failed}), L"Revoked")
      << "a signer already found stands";
  for (const std::vector<Found>& catalogs :
       {std::vector<Found>{failed}, std::vector<Found>{Catalog(kTrustNoSignature), failed}}) {
    const Found found = Find(catalogs);
    ASSERT_FALSE(found);
    EXPECT_EQ(found.error().code(), kErrorCrc);
  }
  EXPECT_FALSE(FindInCatalogs([](CatalogHash /*hash*/) -> Result<NextCatalog> {
    return std::unexpected(Error::Win32(kErrorCrc, L"mock start"));
  }));
}

// The signature that decides beside `embedded` when SHA-256 finds `catalogs`; `searched` says
// whether they were looked at.
[[nodiscard]] Result<SignatureFacts> Deciding(const SignatureFacts& embedded,
                                              const std::vector<Found>& catalogs, bool& searched) {
  searched = false;
  return DecidingSignature(embedded, [&](CatalogHash hash) -> Result<NextCatalog> {
    searched = true;
    return SearchOver(hash == CatalogHash::kSha256 ? catalogs : std::vector<Found>{});
  });
}

// The hash a catalog lists a file by leaves its certificate table out, so one that does not decode
// takes nothing from a good catalog, and a bad catalog does not hide it.
TEST(DecidingSignatureTest, OnlyACatalogThatVerifiesReplacesUndecodedData) {
  const Found failed = std::unexpected(Error::Win32(kErrorCrc, L"mock search"));
  bool searched = false;
  for (const std::uint32_t code : {kTrustNoSignature, kTrustUnknownFileType, kCryptBadMessage}) {
    SignatureFacts undecoded;
    undecoded.code = code;
    undecoded.undecoded = true;
    const Result<SignatureFacts> good = Deciding(undecoded, {Catalog(0, L"Good")}, searched);
    ASSERT_TRUE(good);
    EXPECT_EQ(good->signer, L"Good") << code;
    for (const std::vector<Found>& catalogs :
         {std::vector<Found>{}, std::vector<Found>{Catalog(kTrustRevoked, L"Revoked")},
          std::vector<Found>{failed}}) {
      const Result<SignatureFacts> kept = Deciding(undecoded, catalogs, searched);
      ASSERT_TRUE(kept);
      EXPECT_TRUE(searched);
      EXPECT_TRUE(kept->undecoded);
      EXPECT_FALSE(kept->catalog);
    }
  }
}

// What a file whose own signature names a signer reports.
[[nodiscard]] SignatureFacts Own(std::uint32_t code) {
  SignatureFacts facts;
  facts.code = code;
  facts.has_signer = true;
  facts.signer = L"Own";
  return facts;
}
[[nodiscard]] SignatureFacts WithChain(SignatureFacts facts, std::uint32_t chain_errors) {
  facts.chain_errors = chain_errors;
  return facts;
}

// A DLL of a Windows system app has a signature under a root the system does not trust, and a good
// catalog.
TEST(DecidingSignatureTest, OnlyACatalogThatVerifiesReplacesASignatureWithoutATrustedRoot) {
  const Found failed = std::unexpected(Error::Win32(kErrorCrc, L"mock search"));
  bool searched = false;
  for (const SignatureFacts& own :
       {WithChain(Own(kTrustUntrustedRoot), kChainUntrustedRoot | kChainRevocationUnknown),
        WithChain(Own(kTrustIncompleteChain), kChainPartial)}) {
    const Result<SignatureFacts> good =
        Deciding(own, {Catalog(kTrustUntrustedRoot, L"Other"), Catalog(0, L"Good")}, searched);
    ASSERT_TRUE(good);
    EXPECT_EQ(good->signer, L"Good") << own.code;
    EXPECT_TRUE(good->catalog);
    for (const std::vector<Found>& catalogs :
         {std::vector<Found>{}, std::vector<Found>{Catalog(kTrustRevoked, L"Revoked")},
          std::vector<Found>{Catalog(kTrustNoSignature)}, std::vector<Found>{failed}}) {
      const Result<SignatureFacts> kept = Deciding(own, catalogs, searched);
      ASSERT_TRUE(kept);
      EXPECT_TRUE(searched);
      EXPECT_EQ(kept->signer, L"Own");
      EXPECT_EQ(kept->code, own.code);
    }
  }
}

TEST(DecidingSignatureTest, NoOtherResultOfTheFileItselfIsSearchedFor) {
  constexpr std::uint32_t kWrongUsage = 0x800B0110;  // CERT_E_WRONG_USAGE
  std::vector<SignatureFacts> settled;
  for (const std::uint32_t code :
       {std::uint32_t{0}, kTrustRevoked, kCryptRevoked, kTrustExplicitDistrust, kTrustExpired,
        kTrustBadDigest, kTrustNoSignature, kTrustBadAlgorithm, kTrustRevocationFailure,
        kCryptFileError, kWrongUsage}) {
    settled.push_back(WithChain(Own(code), kChainUntrustedRoot));
  }
  for (const std::uint32_t code : {kTrustUntrustedRoot, kTrustIncompleteChain}) {
    settled.push_back(WithChain(Own(code), kChainUntrustedRoot | kChainRevoked));
    settled.push_back(WithChain(Own(code), kChainPartial | kChainExplicitDistrust));
  }
  for (const SignatureFacts& own : settled) {
    bool searched = false;
    const Result<SignatureFacts> kept = Deciding(own, {Catalog(0, L"Good")}, searched);
    ASSERT_TRUE(kept);
    EXPECT_FALSE(searched) << std::hex << own.code << " " << own.chain_errors;
    EXPECT_EQ(kept->signer, L"Own");
  }
}

TEST(DecidingSignatureTest, AFileWithASignatureOfItsOwnIsNotSearchedFor) {
  bool searched = false;
  SignatureFacts own;
  own.code = kTrustNoSignature;  // As a damaged signature value gives.
  own.has_signer = true;
  EXPECT_TRUE(Deciding(own, {Catalog(0, L"Good")}, searched));
  EXPECT_FALSE(searched);
  SignatureFacts none;
  none.code = kTrustNoSignature;
  const Result<SignatureFacts> revoked =
      Deciding(none, {Catalog(kTrustRevoked, L"Revoked")}, searched);
  ASSERT_TRUE(revoked);
  EXPECT_EQ(revoked->signer, L"Revoked") << "any catalog decides for a file without a signature";
  EXPECT_FALSE(
      Deciding(none, {std::unexpected(Error::Win32(kErrorCrc, L"mock search"))}, searched));
}

}  // namespace
}  // namespace qi::native::detail
