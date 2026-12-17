#include "qi/native/signatures.h"

// Each header needs those before it, and WIL declares its owners for trust states and catalogs only
// after them all, so no sorting.
// clang-format off
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <mscat.h>
#include <softpub.h>
#include <wil/resource.h>
// clang-format on

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "catalog_search.h"

namespace qi::native {
namespace {

constexpr std::size_t kMostHashBytes = 32;  // Of SHA-256.
using FileHash = std::array<BYTE, kMostHashBytes>;

static_assert(std::bit_cast<std::uint32_t>(TRUST_E_NOSIGNATURE) == kTrustNoSignature);
static_assert(std::bit_cast<std::uint32_t>(TRUST_E_SUBJECT_FORM_UNKNOWN) == kTrustUnknownFileType);
static_assert(std::bit_cast<std::uint32_t>(TRUST_E_PROVIDER_UNKNOWN) == kTrustUnknownProvider);
static_assert(std::bit_cast<std::uint32_t>(TRUST_E_BAD_DIGEST) == kTrustBadDigest);
static_assert(std::bit_cast<std::uint32_t>(TRUST_E_EXPLICIT_DISTRUST) == kTrustExplicitDistrust);
static_assert(std::bit_cast<std::uint32_t>(CERT_E_EXPIRED) == kTrustExpired);
static_assert(std::bit_cast<std::uint32_t>(CERT_E_UNTRUSTEDROOT) == kTrustUntrustedRoot);
static_assert(std::bit_cast<std::uint32_t>(CERT_E_CHAINING) == kTrustIncompleteChain);
static_assert(std::bit_cast<std::uint32_t>(CERT_E_REVOKED) == kTrustRevoked);
static_assert(std::bit_cast<std::uint32_t>(CERT_E_REVOCATION_FAILURE) == kTrustRevocationFailure);
static_assert(std::bit_cast<std::uint32_t>(CRYPT_E_REVOKED) == kCryptRevoked);
static_assert(std::bit_cast<std::uint32_t>(CRYPT_E_NO_REVOCATION_CHECK) == kCryptNoRevocationCheck);
static_assert(std::bit_cast<std::uint32_t>(CRYPT_E_REVOCATION_OFFLINE) == kCryptRevocationOffline);
static_assert(std::bit_cast<std::uint32_t>(CRYPT_E_FILE_ERROR) == kCryptFileError);
static_assert(std::bit_cast<std::uint32_t>(NTE_BAD_ALGID) == kTrustBadAlgorithm);
static_assert(std::bit_cast<std::uint32_t>(CRYPT_E_BAD_MSG) == kCryptBadMessage);
static_assert(std::bit_cast<std::uint32_t>(CRYPT_E_ASN1_ERROR) == kCryptAsn1First);
static_assert(std::bit_cast<std::uint32_t>(CRYPT_E_ASN1_MEMORY) == kCryptAsn1Memory);
static_assert(CERT_TRUST_IS_REVOKED == kChainRevoked &&
              CERT_TRUST_IS_NOT_TIME_VALID == kChainNotTimeValid &&
              CERT_TRUST_IS_NOT_SIGNATURE_VALID == kChainBadSignature &&
              CERT_TRUST_IS_UNTRUSTED_ROOT == kChainUntrustedRoot &&
              CERT_TRUST_REVOCATION_STATUS_UNKNOWN == kChainRevocationUnknown &&
              CERT_TRUST_IS_PARTIAL_CHAIN == kChainPartial &&
              CERT_TRUST_IS_OFFLINE_REVOCATION == kChainRevocationOffline &&
              CERT_TRUST_IS_EXPLICIT_DISTRUST == kChainExplicitDistrust);

[[nodiscard]] Error LastError(const std::wstring& operation) {
  const DWORD error = GetLastError();
  return Error::Win32(error, operation);
}

// The catalogs that list an open file by one hash, in the system's order. The file outlives it.
class SystemCatalogs {
 public:
  SystemCatalogs(const OpenFile& file, RevocationMode mode) noexcept : file_(&file), mode_(mode) {}
  SystemCatalogs(const SystemCatalogs&) = delete;
  SystemCatalogs& operator=(const SystemCatalogs&) = delete;
  SystemCatalogs(SystemCatalogs&&) = delete;
  SystemCatalogs& operator=(SystemCatalogs&&) = delete;
  // The context goes before the admin context that gave it.
  ~SystemCatalogs() {
    if (catalog_ != nullptr) {
      CryptCATAdminReleaseCatalogContext(admin_.get(), catalog_, 0);
    }
  }

  // Reads the whole file for its hash. Once, before Next.
  [[nodiscard]] Result<void> Start(detail::CatalogHash hash);
  // The signature of the next catalog; nullopt after the last one.
  [[nodiscard]] Result<std::optional<SignatureFacts>> Next();

 private:
  const OpenFile* file_;
  RevocationMode mode_;
  wil::unique_hcatadmin admin_;
  FileHash hash_{};
  DWORD hash_size_ = kMostHashBytes;
  std::wstring tag_;  // The hash in hex, the file's name in a catalog.
  HCATINFO catalog_ = nullptr;
};

[[nodiscard]] std::wstring DisplayName(const CERT_CONTEXT* certificate) {
  const DWORD size = CertGetNameStringW(certificate, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr,
                                        nullptr, 0);  // With the NUL; 1 for no name.
  if (size <= 1) {
    return {};
  }
  std::wstring name(size, L'\0');
  const DWORD written =
      CertGetNameStringW(certificate, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name.data(), size);
  name.resize(written == 0 ? 0 : written - 1);
  return name;
}

// Whether the certificate has a revocation answer. A root has none: the check leaves it out.
[[nodiscard]] bool RevocationKnown(const CERT_CHAIN_ELEMENT& element) noexcept {
  if ((element.TrustStatus.dwInfoStatus & CERT_TRUST_IS_SELF_SIGNED) != 0) {
    return true;
  }
  const CERT_REVOCATION_INFO* info = element.pRevocationInfo;
  return info != nullptr &&
         (info->dwRevocationResult == ERROR_SUCCESS || info->dwRevocationResult == kCryptRevoked);
}

// Adds a signer's chain to `facts`: the file's signer, or the signer of its time stamp.
void AddChain(const CRYPT_PROVIDER_SGNR& signer, SignatureFacts& facts) {
  const CERT_CHAIN_CONTEXT* context = signer.pChainContext;
  if (context == nullptr) {
    facts.revocation_known = false;
    return;
  }
  facts.chain_errors |= context->TrustStatus.dwErrorStatus;
  for (const CERT_SIMPLE_CHAIN* chain : std::span(context->rgpChain, context->cChain)) {
    for (const CERT_CHAIN_ELEMENT* element : std::span(chain->rgpElement, chain->cElement)) {
      facts.revocation_known = facts.revocation_known && RevocationKnown(*element);
    }
  }
}

// WinVerifyTrust over `data`, with what its state holds of the signer. Closes the state.
[[nodiscard]] SignatureFacts Verify(const WINTRUST_DATA& subject) {
  wil::unique_wintrust_data data(subject);  // Closes the state, also when nothing was verified.
  GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
  // INVALID_HANDLE_VALUE: no user to ask.
  SignatureFacts facts;
  SetLastError(ERROR_SUCCESS);
  const LONG code =
      WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, data.addressof());
  facts.last_error = GetLastError();  // Before any other call.
  facts.code = std::bit_cast<std::uint32_t>(code);
  CRYPT_PROVIDER_DATA* provider =
      data.hWVTStateData == nullptr ? nullptr : WTHelperProvDataFromStateData(data.hWVTStateData);
  const CRYPT_PROVIDER_SGNR* signer =
      provider == nullptr ? nullptr : WTHelperGetProvSignerFromChain(provider, 0, FALSE, 0);
  if (signer == nullptr) {
    return facts;
  }
  facts.has_signer = true;
  if (signer->csCertChain > 0 && signer->pasCertChain != nullptr &&
      signer->pasCertChain->pCert != nullptr) {
    facts.signer = DisplayName(signer->pasCertChain->pCert);
  }
  facts.revocation_known = true;
  AddChain(*signer, facts);
  if (signer->pasCounterSigners != nullptr) {
    for (const CRYPT_PROVIDER_SGNR& stamp :
         std::span(signer->pasCounterSigners, signer->csCounterSigners)) {
      AddChain(stamp, facts);
    }
  }
  return facts;
}

// Both modes ask for the status of every certificate below the root, and refuse an MD2 or MD4 hash
// (NTE_BAD_ALGID) whatever the system's defaults allow.
[[nodiscard]] DWORD ProviderFlags(RevocationMode mode) noexcept {
  constexpr DWORD kBoth = WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT | WTD_DISABLE_MD2_MD4;
  return mode == RevocationMode::kCacheOnly ? kBoth | WTD_CACHE_ONLY_URL_RETRIEVAL : kBoth;
}

// The check of the signature in a file, without any window.
[[nodiscard]] WINTRUST_DATA CheckOf(WINTRUST_FILE_INFO& file, RevocationMode mode) noexcept {
  return {.cbStruct = sizeof(WINTRUST_DATA),
          .pPolicyCallbackData = nullptr,
          .pSIPClientData = nullptr,
          .dwUIChoice = WTD_UI_NONE,
          .fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN,
          .dwUnionChoice = WTD_CHOICE_FILE,
          .pFile = &file,
          .dwStateAction = WTD_STATEACTION_VERIFY,
          .hWVTStateData = nullptr,
          .pwszURLReference = nullptr,
          .dwProvFlags = ProviderFlags(mode),
          .dwUIContext = WTD_UICONTEXT_EXECUTE,
          .pSignatureSettings = nullptr};
}

// The same for the signature of a catalog that lists the file.
[[nodiscard]] WINTRUST_DATA CheckOf(WINTRUST_CATALOG_INFO& member, RevocationMode mode) noexcept {
  return {.cbStruct = sizeof(WINTRUST_DATA),
          .pPolicyCallbackData = nullptr,
          .pSIPClientData = nullptr,
          .dwUIChoice = WTD_UI_NONE,
          .fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN,
          .dwUnionChoice = WTD_CHOICE_CATALOG,
          .pCatalog = &member,
          .dwStateAction = WTD_STATEACTION_VERIFY,
          .hWVTStateData = nullptr,
          .pwszURLReference = nullptr,
          .dwProvFlags = ProviderFlags(mode),
          .dwUIContext = WTD_UICONTEXT_EXECUTE,
          .pSignatureSettings = nullptr};
}

// Moves to the file's start, where a hash of it begins.
[[nodiscard]] Result<void> Rewind(const OpenFile& file) {
  if (SetFilePointerEx(file.handle(), LARGE_INTEGER{}, nullptr, FILE_BEGIN) == 0) {
    return std::unexpected(LastError(std::format(L"SetFilePointerEx({})", file.path())));
  }
  return {};
}

[[nodiscard]] Result<SignatureFacts> ReadEmbedded(const OpenFile& file, RevocationMode mode) {
  if (Result<void> start = Rewind(file); !start) {
    return std::unexpected(start.error());
  }
  WINTRUST_FILE_INFO subject{.cbStruct = sizeof(WINTRUST_FILE_INFO),
                             .pcwszFilePath = file.path().c_str(),
                             .hFile = file.handle(),
                             .pgKnownSubject = nullptr};
  return Verify(CheckOf(subject, mode));
}

Result<void> SystemCatalogs::Start(detail::CatalogHash hash) {
  GUID subsystem = DRIVER_ACTION_VERIFY;
  const wchar_t* algorithm =
      hash == detail::CatalogHash::kSha256 ? BCRYPT_SHA256_ALGORITHM : BCRYPT_SHA1_ALGORITHM;
  if (CryptCATAdminAcquireContext2(&admin_, &subsystem, algorithm, nullptr, 0) == FALSE) {
    return std::unexpected(LastError(std::format(L"CryptCATAdminAcquireContext2({})", algorithm)));
  }
  if (Result<void> start = Rewind(*file_); !start) {
    return start;
  }
  if (CryptCATAdminCalcHashFromFileHandle2(admin_.get(), file_->handle(), &hash_size_, hash_.data(),
                                           0) == FALSE) {
    return std::unexpected(
        LastError(std::format(L"CryptCATAdminCalcHashFromFileHandle2({})", file_->path())));
  }
  for (const BYTE value : std::span(hash_).first(hash_size_)) {
    std::format_to(std::back_inserter(tag_), L"{:02X}", value);
  }
  return {};
}

Result<std::optional<SignatureFacts>> SystemCatalogs::Next() {
  HCATINFO previous = std::exchange(catalog_, nullptr);
  SetLastError(ERROR_NOT_FOUND);
  // Releases `previous`.
  catalog_ = CryptCATAdminEnumCatalogFromHash(admin_.get(), hash_.data(), hash_size_, 0,
                                              previous == nullptr ? nullptr : &previous);
  if (catalog_ == nullptr) {
    const DWORD error = GetLastError();
    if (error == ERROR_NOT_FOUND) {
      return std::nullopt;
    }
    return std::unexpected(Error::Win32(error, L"CryptCATAdminEnumCatalogFromHash"));
  }
  CATALOG_INFO info{};
  info.cbStruct = sizeof(info);
  if (CryptCATCatalogInfoFromContext(catalog_, &info, 0) == FALSE) {
    return std::unexpected(LastError(L"CryptCATCatalogInfoFromContext"));
  }
  WINTRUST_CATALOG_INFO member{.cbStruct = sizeof(WINTRUST_CATALOG_INFO),
                               .dwCatalogVersion = 0,
                               .pcwszCatalogFilePath = std::data(info.wszCatalogFile),
                               .pcwszMemberTag = tag_.c_str(),
                               .pcwszMemberFilePath = file_->path().c_str(),
                               .hMemberFile = file_->handle(),
                               .pbCalculatedFileHash = hash_.data(),
                               .cbCalculatedFileHash = hash_size_,
                               .pcCatalogContext = nullptr,
                               .hCatAdmin = admin_.get()};
  SignatureFacts facts = Verify(CheckOf(member, mode_));
  facts.catalog = true;
  return facts;
}

}  // namespace

Result<SignatureFacts> ReadSignature(const OpenFile& file, RevocationMode mode,
                                     SignatureData data) {
  Result<SignatureFacts> embedded = ReadEmbedded(file, mode);
  if (!embedded) {
    return embedded;
  }
  embedded->undecoded = data == SignatureData::kPresent && !embedded->has_signer;
  return detail::DecidingSignature(
      *embedded, [&file, mode](detail::CatalogHash hash) -> Result<detail::NextCatalog> {
        const auto catalogs = std::make_shared<SystemCatalogs>(file, mode);
        return catalogs->Start(hash).transform(
            [&catalogs] { return detail::NextCatalog([catalogs] { return catalogs->Next(); }); });
      });
}

}  // namespace qi::native
