# pe

Parsers over the bytes of a PE file as stored on disk: headers, export names, the version resource,
the signs of a packed image and the PDB the image names; and over a PDB file, its identity. A core
library over `common` with no I/O: the caller reads or maps the file (`snapshot`, `enrich`). Every offset, count and length is checked against the span; a malformed
image fails with an `Error` naming the structure and its offset, never a read outside the span.

## Public interface

`qi/pe/pe_image.h`:

| Call | Returns | Fails with |
|---|---|---|
| `ParseHeaders` | Machine, PE32 or PE32+, `ImageBase`, `SizeOfImage`, `TimeDateStamp`, characteristics (`dynamic_base()` for `DYNAMIC_BASE`), the entry point, `SizeOfHeaders`, where the file holds `ImageBase`, the export, resource, base relocation, debug, load configuration, import address table and .NET header directories, the certificate table as the header states it (a file offset, which can lie past the end), the section table | `kErrorBadExeFormat` (193): no `MZ` or `PE` signature, a header past the end, an unknown optional-header magic, a data directory outside the optional header, more than 96 sections |
| `ExportNames` | The export table's names in table order; empty without an export directory | `kErrorBadExeFormat`: the directory, the name table or a name outside a section's file data, a name with no NUL within 4,096 bytes, more than 65,536 names (ordinals are 16 bits), or names copied past the file's size |
| `FileRangeOf` | Where the file holds a data directory's bytes | `nullopt`: none, or not in one section's file data |
| `ParseRelocations` | The base relocations of the relocation directory's bytes: HIGHLOW and DIR64 with their widths, another type with width 0 | `kErrorBadExeFormat`: a block past the bytes |
| `DynamicRelocationsOffset` | The file offset of the dynamic value relocation table the load configuration's bytes name by section (1-based) and offset | `nullopt`: a configuration that ends before those fields, section 0, or a place outside the section's file data |
| `FunctionOverrideRelocations` | The places the function override entries of a version 1 table name: X64_REL32 and ARM64_BRANCH26 with width 4, another type with width 0 | `kErrorBadExeFormat`: another version, or an entry, an override or a block past its container |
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
one 4,095-byte name. The resource walk reads three levels (type, name, language) and stops, so an
entry that points back at a directory cannot loop.

A `String` value's `wValueLength` is taken in characters whatever its `wType`, cut at the block's
end and at the first NUL: resource compilers write it in bytes or characters, with or without the
NUL. A `StringTable` whose key is not eight hex digits is skipped, as are blocks other than
`StringFileInfo`.

### Debug information

`qi/pe/debug_info.h` reads what the symbol cache keys a PDB by and checks a downloaded PDB against it.
Both read through a `ReadRange`, never the whole file, and ask only for ranges inside the file:

| Call | Returns | Fails with |
|---|---|---|
| `ReadPdbReference` | The first RSDS CodeView record of the debug directory: GUID, age and the file name of the recorded path. Reads the directory (at most 64 entries) and the record (at most 64 KiB) | `kErrorNotFound` (1168): no debug directory or no RSDS record; `kErrorBadExeFormat`: the directory outside a section's file data, the record outside the file or too large, no NUL, an empty file name |
| `ReadPdbIdentity` | An MSF 7.00 file's info stream GUID and age, and the DBI stream's age when it has one. Reads the superblock, the block map, the start of the stream directory and the first bytes of streams 1 and 3 | `kErrorInvalidData`: another signature, a block size outside the powers of two from 512 to 65536, a block past the block count or the file, a directory over 64 MiB, more than one block map or over 2^20 streams, an info stream shorter than its header |
| `IsPdbFor` | Whether a PDB is the one a reference names: the same GUID, and the info or the DBI age equal to the reference's | - |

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

| Target | Input |
|---|---|
| `pe_headers` | A whole file, through every parser of `pe_image.h`, `ReadPdbReference` and the packed signs |
| `pe_version` | A version resource |
| `pdb_info` | A PDB file |

A target fails the run on a code other than the parser's documented ones and on a range outside the
input. The seeds under `fuzz/<target>/corpus` are images, resources and PDBs, valid and malformed,
that `test/pe_builder.h` and `test/debug_builder.h` build. No system binary is committed.

## Testing

| Test | Covers |
|---|---|
| `PeImageTest`, `BaseRelocationsTest`, `DynamicRelocationsTest` | Both image formats; truncations, huge counts, and tables that overlap or lie outside the file |
| `PackedImageTest` | Each rule, their order and the sections passed over |
| `DebugInfoTest`, `PdbInfoTest` | The CodeView record and PDBs of every block size, each cut and malformed; the GUID and either age |
| `PeCorpusTest` | Each seed equals the builder's bytes, replays through its harness (compiled in with `QI_FUZZ_REPLAY`) and parses to its expected outcome |
