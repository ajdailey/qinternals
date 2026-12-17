# pe

Parsers over the bytes of a PE file as stored on disk: headers, export names and the version
resource, and the signs of a packed image. A core library over `common` with no I/O: the caller reads or maps the file
(`snapshot`, `enrich`). Every offset, count and length is checked against the span; a malformed
image fails with an `Error` naming the structure and its offset, never a read outside the span.

## Public interface

`qi/pe/pe_image.h`:

| Call | Returns | Fails with |
|---|---|---|
| `ParseHeaders` | Machine, PE32 or PE32+, `ImageBase`, `SizeOfImage`, `TimeDateStamp`, characteristics (`dynamic_base()` for `DYNAMIC_BASE`), the entry point, the export and resource directories, the certificate table as the header states it (a file offset, which can lie past the end), the section table | `kErrorBadExeFormat` (193): no `MZ` or `PE` signature, a header past the end, an unknown optional-header magic, a data directory outside the optional header, more than 96 sections |
| `ExportNames` | The export table's names in table order; empty without an export directory | `kErrorBadExeFormat`: the directory, the name table or a name outside a section's file data, a name with no NUL within 4,096 bytes, more than 65,536 names (ordinals are 16 bits), or names copied past the file's size |
| `ExportFileRange` | Where the file holds the export directory's bytes, names included, so a caller reads them alone | `nullopt`: no export directory, or one outside its section's file data |
| `ExportNamesInBlock` | `ExportNames` over those bytes | As `ExportNames`, and for a table or a name outside the block |
| `FindVersionResource` | The bytes of the `RT_VERSION` resource under the first name, in the language `LanguageRank` puts first | `kErrorResourceTypeNotFound` (1813) without one; `kErrorBadExeFormat` for a directory, an entry or the version data outside the file data, or an entry of the wrong kind at a level |
| `LanguageRank` | The order of languages: US English, another English, no language, any other | - |
| `FindVersionRange` | Where the file holds that resource, over a caller's read function: the resource directory alone is read, at most 1 MiB at once | As `FindVersionResource`, or with the caller's read error |
| `ReadVersionResource` | The bytes at `FindVersionRange`, at most 64 KiB | As `FindVersionRange` |
| `ParseVersionResource` | `VS_FIXEDFILEINFO` (nullopt when the root has none) and every `StringFileInfo` table: language, code page and strings in resource order | `kErrorInvalidData` (13): a block length outside its parent, a key with no NUL, a zero-length child, a root key other than `VS_VERSION_INFO` |

An RVA is read only inside one section's file data (`PointerToRawData`, `SizeOfRawData`): bytes a
section has only in memory are not in the file. Export names are bounded twice: the name table must
fit in that data, and the bytes copied stop at the file's size, since every name RVA can point at
one 4,095-byte name (a 1 MiB file with the 65,536 names allowed would otherwise copy 268 MB). The
resource walk reads three levels (type, name, language) and stops, so an entry that points back at a
directory cannot loop.

A `String` value's `wValueLength` is taken in characters whatever its `wType`, cut at the block's
end and at the first NUL: resource compilers write it in bytes or characters, with or without the
NUL. A `StringTable` whose key is not eight hex digits is skipped, as are blocks other than
`StringFileInfo`.

### Packed images

`FindPackedSign` (`qi/pe/packed_image.h`) applies three rules to the parsed headers and returns the
first that matches, with its section:

| Rule | Matches |
|---|---|
| `kSectionName` | A section has a name a known packer writes, such as `UPX0` or `.aspack`: the whole name, with case |
| `kWritableEntryPoint` | The entry point lies in a section that is writable and executable, and not discardable |
| `kEmptyExecutableSection` | An executable section has no file data and a nonzero virtual size, is not discardable and is not named `.textbss` |

The rules are QInternals' own. A match is a sign, not a proof. Each exclusion is for sections that
ordinary images have:

- Discardable (`IMAGE_SCN_MEM_DISCARDABLE`): the `INIT` section of many drivers is writable and holds
  the entry point, and `ntoskrnl.exe` has an empty executable one.
- `.textbss`: links with `/INCREMENTAL` write it empty.

A rule passes over such a section only; another section of the image can still match it.

## Fuzz targets

| Target | Input | Fails the run when |
|---|---|---|
| `pe_headers` | A whole file: headers, exports, the export block alone, the version resource found in it, the packed signs | `ParseHeaders` accepts more than 96 sections, `ExportNames`, `ExportNamesInBlock`, `FindVersionResource` or `ParseVersionResource` fails with a code other than its documented one, the version resource lies outside the input, or a packed sign names no section |
| `pe_version` | A version resource | `ParseVersionResource` fails with a code other than `kErrorInvalidData` |

The seeds in `fuzz/pe_headers/corpus` and `fuzz/pe_version/corpus` are valid and malformed images
and resources that `test/pe_builder.h` builds. No system binary is committed.

## Testing

| Test | Covers |
|---|---|
| `PackedImageTest` | Each rule, their order, ordinary images, the discardable and `.textbss` sections passed over, a section without a virtual size, and the fields read from both image formats |
| `PeImageTest` | Both image formats, export names (also from their block alone, cut at every byte) and version tables; truncations, huge counts, overlapping or outside tables and malformed version blocks; a version resource read without the whole file and at most 64 KiB of it; the language chosen among several; the certificate table |
| `PeCorpusTest` | Each seed equals the builder's bytes, replays through its harness (both compiled in with `QI_FUZZ_REPLAY`) and parses to its expected outcome |
