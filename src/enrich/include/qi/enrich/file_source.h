#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/process_image.h"
#include "qi/native/signatures.h"
#include "qi/native/values.h"
#include "qi/paths/file_identity.h"
#include "qi/workers/process_reads.h"

namespace qi::enrich {

// SourceFile::CompareImage's error for a mapping unmapped before its read failed
// (ERROR_INVALID_ADDRESS).
inline constexpr std::uint32_t kErrorMappingUnmapped = 487;

// The main image of a process in memory: where it is loaded, and a reader of its bytes.
struct ImageMemory {
  std::uint64_t base = 0;
  std::function<Result<std::vector<std::byte>>(std::uint32_t rva, std::uint32_t size)> read;
  bool mapped = true;  // A mapping of the file; false for the base the PEB names alone.
  std::function<bool()> exited = [] { return false; };  // Whether the process is ending.
  // The region at `rva` now (native::QueryRegion), asked after a read there failed.
  std::function<Result<native::MemoryRegion>(std::uint32_t rva)> region =
      [](std::uint32_t /*rva*/) -> Result<native::MemoryRegion> {
    constexpr std::uint32_t kErrorNotSupported = 50;  // ERROR_NOT_SUPPORTED
    return std::unexpected(Error::Win32(kErrorNotSupported, L"no region query"));
  };
  // Set when nothing can be compared and `base` is not known: the read of the base was given up
  // (workers::WasGivenUp), or `left_out`.
  std::optional<Error> not_read = std::nullopt;
  bool left_out = false;  // Stands for the mappings of the file that are not given.
};

// One file, open: every call reads through that one open. Each call blocks on the disk, and an
// online signature check on the certificates' servers.
class SourceFile {
 public:
  SourceFile() = default;
  SourceFile(const SourceFile&) = delete;
  SourceFile& operator=(const SourceFile&) = delete;
  SourceFile(SourceFile&&) = delete;
  SourceFile& operator=(SourceFile&&) = delete;
  virtual ~SourceFile() = default;

  [[nodiscard]] virtual Result<paths::FileIdentity> Identity() = 0;
  [[nodiscard]] virtual Result<native::SignatureFacts> Signature(native::RevocationMode mode) = 0;
  [[nodiscard]] virtual Result<VersionFacts> Version() = 0;
  // The first sign of a packer in the image headers; nullopt without one and for no image.
  [[nodiscard]] virtual Result<std::optional<PackedSign>> Packed() = 0;
  // The file's name on its volume as this open reached it, no volume: "\\x\\a.exe".
  [[nodiscard]] virtual Result<std::wstring> Name() = 0;
  // Whether the file's volume identifies a file by the place of its directory entry (FAT, exFAT):
  // another file moved into that place takes its identity (paths::FileIdentity).
  [[nodiscard]] virtual Result<bool> EntryPlaceIds() = 0;
  // Where the image in memory, `memory`, first differs from this file ("section .text at RVA
  // 0x1000"), or where a mapping of the file still there cannot be read (".text at RVA 0x1000
  // cannot be read (protection 0x101)"); nullopt when it matches. An error when it cannot be
  // compared: kErrorMappingUnmapped for a mapping gone before its read failed, ERROR_CANCELLED at
  // most 1 MiB after `stop` is requested.
  [[nodiscard]] virtual Result<std::optional<std::wstring>> CompareImage(
      const ImageMemory& memory, const std::stop_token& stop) = 0;
  // Frees what CompareImage keeps for the next image. Called after a process's last one, so that
  // it is not held while Signature waits for a server; a later CompareImage reads it again.
  virtual void EndImages() noexcept = 0;
};

// Opens files. Called from several threads at once, one of which the shutdown can leave blocked in
// a call: an implementation holds nothing that must outlive it by another owner.
class FileSource {
 public:
  FileSource() = default;
  FileSource(const FileSource&) = delete;
  FileSource& operator=(const FileSource&) = delete;
  FileSource(FileSource&&) = delete;
  FileSource& operator=(FileSource&&) = delete;
  virtual ~FileSource() = default;

  [[nodiscard]] virtual Result<std::unique_ptr<SourceFile>> Open(const std::wstring& path) = 0;
  // The path of `process`'s image as Windows names it now, as Open takes it. An error
  // once the process is gone, also when its PID names another one.
  [[nodiscard]] virtual Result<std::wstring> ImagePath(const ProcessKey& process) = 0;
  // The path of the file `process` maps at `base` now, as Open takes it (\\?\GLOBALROOT and its NT
  // path). An error as ImagePath's, or when no file is mapped there.
  [[nodiscard]] virtual Result<std::wstring> MappedPath(const ProcessKey& process,
                                                        std::uint64_t base) = 0;
  // The file WhileLocked holds.
  struct LockedFile {
    paths::FileIdentity identity;
    std::wstring name;             // Its name on its volume (SourceFile::Name).
    bool entry_place_ids = false;  // SourceFile::EntryPlaceIds; true when it cannot be read.
  };
  // Opens `path` with read sharing alone, so nobody renames, deletes or writes the file there,
  // gives `held` the file, and closes it. Fails with the open's error: ERROR_SHARING_VIOLATION
  // while another handle may write or delete the file.
  using Held = std::function<void(const LockedFile& file)>;
  [[nodiscard]] virtual Result<void> WhileLocked(const std::wstring& path, const Held& held) = 0;
  // Whether `process` is a secure (IUM) process, whose memory no other process can read
  // (native::QueryProcessFlags). An error as ImagePath's, or when it cannot be told.
  [[nodiscard]] virtual Result<bool> SecureProcess(const ProcessKey& process) = 0;
  // The images of `file` (its identity and its name, "a.exe") that `process` maps, through
  // PROCESS_VM_READ: each MEM_IMAGE region whose mapped file is `file` (detail::MappingsOf, up
  // to its limit and then one ImageMemory::left_out for the others), and the base its PEB
  // names when no such region is there (ImageMemory::mapped false), which the process can write. An
  // error as ImagePath's, or when the process's memory cannot be read: a protected process, another
  // user's; ERROR_PARTIAL_COPY "memory: not read, the process has exited" when the process is
  // ending and the walk fails or finds no image. `stop` ends the region walk and the opens of the
  // mapped files.
  [[nodiscard]] virtual Result<std::vector<ImageMemory>> ProcessImage(
      const ProcessKey& process, const paths::FileIdentity& file, const std::wstring& name,
      const std::stop_token& stop) = 0;
};

// The files of this system, through native::OpenFile, and its processes' memory through `reads`.
class SystemFiles final : public FileSource {
 public:
  explicit SystemFiles(std::shared_ptr<workers::ProcessReads> reads) : reads_(std::move(reads)) {}
  [[nodiscard]] Result<std::unique_ptr<SourceFile>> Open(const std::wstring& path) override;
  [[nodiscard]] Result<std::wstring> ImagePath(const ProcessKey& process) override;
  [[nodiscard]] Result<std::wstring> MappedPath(const ProcessKey& process,
                                                std::uint64_t base) override;
  [[nodiscard]] Result<void> WhileLocked(const std::wstring& path, const Held& held) override;
  [[nodiscard]] Result<bool> SecureProcess(const ProcessKey& process) override;
  [[nodiscard]] Result<std::vector<ImageMemory>> ProcessImage(const ProcessKey& process,
                                                              const paths::FileIdentity& file,
                                                              const std::wstring& name,
                                                              const std::stop_token& stop) override;

 private:
  std::shared_ptr<workers::ProcessReads> reads_;
};

}  // namespace qi::enrich
