#include "catalog_search.h"

#include <expected>
#include <optional>
#include <utility>

namespace qi::native::detail {
namespace {

// The signature that decides among the catalogs of one search.
[[nodiscard]] Result<std::optional<SignatureFacts>> Decide(const NextCatalog& next) {
  std::optional<SignatureFacts> best;
  while (true) {
    Result<std::optional<SignatureFacts>> found = next();
    if (!found) {
      // The signer already found stands: the end can have another code than the one known for it.
      return best && best->has_signer ? Result<std::optional<SignatureFacts>>(best) : found;
    }
    if (!found->has_value()) {
      return best;
    }
    if ((*found)->code == 0) {
      return found;
    }
    if (!best || (!best->has_signer && (*found)->has_signer)) {
      best = *std::move(found);
    }
  }
}

// Whether the file's own signature leads to no root this system trusts, and none of its
// certificates is revoked or distrusted.
[[nodiscard]] bool OnlyLacksATrustedRoot(const SignatureFacts& embedded) noexcept {
  return (embedded.code == kTrustUntrustedRoot || embedded.code == kTrustIncompleteChain) &&
         (embedded.chain_errors & (kChainRevoked | kChainExplicitDistrust)) == 0;
}

}  // namespace

Result<std::optional<SignatureFacts>> FindInCatalogs(const SearchCatalogs& search) {
  for (const CatalogHash hash : {CatalogHash::kSha256, CatalogHash::kSha1}) {
    const Result<NextCatalog> next = search(hash);
    if (!next) {
      return std::unexpected(next.error());
    }
    Result<std::optional<SignatureFacts>> found = Decide(*next);
    if (!found || found->has_value()) {
      return found;
    }
  }
  return std::nullopt;
}

Result<SignatureFacts> DecidingSignature(const SignatureFacts& embedded,
                                         const SearchCatalogs& search) {
  const bool undecoded =
      embedded.undecoded && (SaysNoSignature(embedded.code) || SaysUndecodable(embedded.code));
  const bool has_own = undecoded || OnlyLacksATrustedRoot(embedded);
  if (!has_own && (embedded.has_signer || !SaysNoSignature(embedded.code))) {
    return embedded;
  }
  Result<std::optional<SignatureFacts>> listed = FindInCatalogs(search);
  if (has_own) {
    const bool verifies = listed && listed->has_value() && (*listed)->code == 0;
    return verifies ? **std::move(listed) : embedded;
  }
  if (!listed) {
    return std::unexpected(listed.error());
  }
  return listed->has_value() ? **std::move(listed) : embedded;
}

}  // namespace qi::native::detail
