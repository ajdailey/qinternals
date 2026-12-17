#pragma once

#include <cstdint>
#include <functional>
#include <optional>

#include "qi/common/expected.h"
#include "qi/native/signatures.h"

namespace qi::native::detail {

// The hashes a catalog can list its files by. A search finds only the catalogs that use its hash.
enum class CatalogHash : std::uint8_t { kSha256, kSha1 };

// The signature of the next catalog that lists the file; nullopt after the last one.
using NextCatalog = std::function<Result<std::optional<SignatureFacts>>()>;
// Starts a search for the catalogs that list the file by `hash`.
using SearchCatalogs = std::function<Result<NextCatalog>(CatalogHash hash)>;

// The signature that a catalog gives the file; nullopt when no catalog lists it. Catalogs that use
// SHA-1 are searched only when none lists the file by SHA-256. The first catalog that verifies
// decides, else the first whose signature names a signer, else the first. Fails when a search does
// not reach its end and has found no signer.
[[nodiscard]] Result<std::optional<SignatureFacts>> FindInCatalogs(const SearchCatalogs& search);

// The signature that decides for a file whose own gave `embedded`. The catalogs are searched when
// the file has none. They are searched too when its signature data does not decode, and when its
// code is kTrustUntrustedRoot or kTrustIncompleteChain and no chain has a revoked or distrusted
// certificate: then only a catalog that verifies (code 0) takes the place of `embedded`, and a
// failed search leaves it.
[[nodiscard]] Result<SignatureFacts> DecidingSignature(const SignatureFacts& embedded,
                                                       const SearchCatalogs& search);

}  // namespace qi::native::detail
