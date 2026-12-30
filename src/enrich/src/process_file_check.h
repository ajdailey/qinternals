#pragma once

#include <memory>
#include <optional>
#include <stop_token>
#include <string>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_source.h"
#include "qi/paths/file_identity.h"

namespace qi::enrich::detail {

// Why the image of a secure (IUM) process is not compared. Only Windows runs an image as a
// trustlet and sets the flag, so a process cannot claim it.
inline constexpr const wchar_t* kSecureProcess = L"secure process";

// FileSource::WhileLocked, tried once more after a sharing violation, which a scanner's handle can
// cause.
[[nodiscard]] Result<void> WhileLockedRetried(FileSource& files, const std::wstring& path,
                                              const FileSource::Held& held);

// Binds a check to the file a process target (FileTarget::process) runs or maps, and compares a
// process's image in memory with that file. Holds `files`, which outlives it.
class ProcessFileCheck {
 public:
  struct OpenedFile {
    std::unique_ptr<SourceFile> file;
    paths::FileIdentity identity;
  };

  // What the comparison of a process's image in memory with its file found: where they differ, or
  // why they were not compared; neither when every image matched.
  struct ImageFinding {
    std::optional<std::wstring> differs;
    std::wstring reason;
    // Why mappings of the file were left out (ImageMemory::left_out).
    std::optional<std::wstring> left_out = std::nullopt;
  };

  explicit ProcessFileCheck(FileSource& files) noexcept : files_(&files) {}

  // `path` opened, with its identity.
  [[nodiscard]] Result<OpenedFile> Open(const std::wstring& path) const;

  // The path of a process target's file now: its image, or the file mapped at `base`.
  [[nodiscard]] Result<std::wstring> Locate(const FileTarget& target) const;

  // What is wrong with `opened` as the file of a process target, opened at `path`, which Locate
  // gave. With the file at `path` locked against rename, write and delete (WhileLockedRetried),
  // the locked file must be the opened one, by identity and by its name on the volume, and the
  // process must still name `path`: then the opened file is the one the process runs or maps,
  // whatever is renamed after the lock. The name settles what an identity alone does not: a FAT
  // file ID is the place of a directory entry, which another file can take. The opened file's name
  // is read under the lock, when no other file can be at the path. Nullopt when nothing is wrong.
  [[nodiscard]] std::optional<Error> NotItsFile(const FileTarget& target, const std::wstring& path,
                                                const OpenedFile& opened) const;

  // Compares every image of `opened` that `process` maps (FileSource::ProcessImage) with the file.
  // A secure process (FileSource::SecureProcess) is not compared and its memory not read: the
  // reason is kSecureProcess. When that cannot be told, the images are compared. Any difference
  // decides, a mapping of the file that cannot be read included (SourceFile::
  // CompareImage); else a failure is the reason. When every mapping of the file was unmapped
  // (kErrorMappingUnmapped) or there is none, and the base the PEB names cannot be compared either,
  // the process runs no image of its file: a difference. Not so after a read that was given up
  // (workers::WasGivenUp), which says nothing about the image: its error is the reason. Ends
  // with SourceFile::EndImages, on an exception too.
  [[nodiscard]] ImageFinding CompareImages(const OpenedFile& opened, const ProcessKey& process,
                                           const std::wstring& path,
                                           const std::stop_token& stop) const;

  // `done` of a request for a process's image, given `finding` with every signature it gets:
  // kImageDiffers in place of the verdict where the image differs, kPartlyCompared in place of one
  // that trusts the file where mappings were left out. Signature::image is the reason, and under a
  // verdict that kPartlyCompared does not replace, without one, why mappings were left out. The
  // facts of the file itself stay as they are kept or shared.
  [[nodiscard]] static FileFactsDone WithFinding(FileFactsDone done, ImageFinding finding);

 private:
  FileSource* files_;
};

}  // namespace qi::enrich::detail
