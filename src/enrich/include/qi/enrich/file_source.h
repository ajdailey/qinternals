#pragma once

#include <memory>
#include <string>

#include "qi/common/expected.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/signatures.h"
#include "qi/native/values.h"
#include "qi/paths/file_identity.h"

namespace qi::enrich {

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
};

// The files of this system, through native::OpenFile.
class SystemFiles final : public FileSource {
 public:
  [[nodiscard]] Result<std::unique_ptr<SourceFile>> Open(const std::wstring& path) override;
};

}  // namespace qi::enrich
