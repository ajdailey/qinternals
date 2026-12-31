# Signatures

`signatures.h` of [`native`](../README.md): how a file's signature is read, and what a caller must
check.

`ReadSignature` runs `WinVerifyTrust` on an `OpenFile`: the signature in the file first, then, when
the table below says so, the one a catalog holds for the file's hash. Every call reads through the
one handle. It shows no window, and closes the trust state on every path. A certificate signed over
an MD2 or MD4 hash is refused (`WTD_DISABLE_MD2_MD4`).

- The caller says whether the file has signature data (`SignatureData`): `native` does not parse PE
  headers.
- The result of the file's own signature decides whether the catalogs are searched:

  | The file's own signature | Catalogs |
  |---|---|
  | None | Searched: any catalog that lists the file decides |
  | Signature data that does not decode | Searched: only a catalog that verifies (code 0) replaces the file's result, and a failed search leaves it. A catalog's hash leaves that data out |
  | `kTrustUntrustedRoot` or `kTrustIncompleteChain`, no chain with a revoked or distrusted certificate | Searched, with the same rule. A DLL of a Windows system app has a signature under a root the system does not trust, and a good catalog |
  | Anything else: good, revoked, distrusted, expired, a changed file, a damaged value | Not searched |

- A search finds only the catalogs that list their files by its hash: SHA-256 first, then SHA-1, which
  older driver packages use. A search that finds no catalog therefore hashes the
  file twice.
- Of several catalogs the first that verifies decides, else the first whose signature names a signer.
- A certificate chain must end in a root the machine trusts. Windows also accepts the roots of the
  current user, a store any program of the user can write, so `AddChain` (`signature_chain.h`) asks
  the machine's chain engine (`HCCE_LOCAL_MACHINE`) for the root of each chain, the time stamp's too. A
  root it does not trust sets `kChainUntrustedRoot`, and `kTrustUntrustedRoot` in place of code 0. The
  roots of a domain's policy and of an enterprise are in the machine's stores and stay trusted.
- `RootErrors` judges that root at the time `WinVerifyTrust` checked the signer (`sftVerifyAsOf`).
  Windows distrusts some expired roots from a date on, and a file stamped before it stays valid. No
  time makes a root trusted that is not in the machine's stores.
- For a file without a signature, a catalog search that does not reach its end fails the call, unless
  it has found a signer.

`SignatureFacts` gives no verdict; [`enrich`](../../enrich/README.md#signature-verdicts) does. A
caller must not read the code alone:

| Code | Also read |
|---|---|
| 0 | `revocation_known` and `chain_errors`, from the chains of the signer and of the time stamp: Windows returns 0 also when it has no revocation data (measured on 26300) |
| `kTrustNoSignature` | `has_signer`: a signature with a damaged value has this code and a signer, an unsigned file none (measured on 26300). `undecoded`: the file has signature data and no signer could be read. `last_error`: a code other than Windows' three for no signature (`SaysNoSignature`) and those for bytes that do not decode (`SaysUndecodable`) is a failure to read |
| `kCryptBadMessage` | The signature's first bytes are overwritten (measured on 20348 and 26100). One cut short gives `kTrustNoSignature` and no signer |

The mode decides what goes to the network:

| `RevocationMode` | Network |
|---|---|
| `kOnline` | Windows asks the servers the certificates name for revocation data, and downloads an issuer certificate the signature lacks. It can also download an update of the trusted roots from Microsoft |
| `kCacheOnly` | No request (`WTD_CACHE_ONLY_URL_RETRIEVAL`; measured on 26300) |

The call cannot be interrupted. Online it can wait 40 s or more for servers that do not answer, so
it runs on an abandonable thread. The process can end during it. Each check asks for a catalog
context of its own, which takes about 0.1 ms.
