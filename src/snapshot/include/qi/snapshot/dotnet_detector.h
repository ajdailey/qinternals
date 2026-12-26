#pragma once

#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/snapshot/dotnet.h"
#include "qi/snapshot/module_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/workers/process_reads.h"

namespace qi::snapshot {

// An image file's export names, and the stamp that tells whether they can have changed.
class ImageExports {
 public:
  ImageExports() = default;
  ImageExports(const ImageExports&) = delete;
  ImageExports& operator=(const ImageExports&) = delete;
  ImageExports(ImageExports&&) = delete;
  ImageExports& operator=(ImageExports&&) = delete;
  virtual ~ImageExports() = default;

  [[nodiscard]] virtual Result<native::FileStamp> Stamp(const std::wstring& path) = 0;
  [[nodiscard]] virtual Result<std::vector<std::string>> Names(const std::wstring& path) = 0;
};

// Reads the headers and the export directory alone (pe::ExportFileRange), at most 16 MiB. A file
// on a share or a mapped drive fails with ERROR_NOT_SUPPORTED unread (native::OnLocalDrive): its
// server could hold the worker past the shutdown's join bound.
class FileImageExports final : public ImageExports {
 public:
  [[nodiscard]] Result<native::FileStamp> Stamp(const std::wstring& path) override;
  [[nodiscard]] Result<std::vector<std::string>> Names(const std::wstring& path) override;
};

struct DotNetSources {
  std::unique_ptr<ProcessOpener> opener;
  std::unique_ptr<LoaderWalk> loader;
  std::unique_ptr<ImageExports> exports;
};

// Whether a process runs .NET, from two pieces of evidence (their accuracy is Assumed): its loader
// lists hold clr.dll (.NET Framework 4) or coreclr.dll (.NET Core and later), or its main image
// exports DotNetRuntimeInfo (a runtime linked into a single-file program) or
// DotNetRuntimeDebugHeader (Native AOT). Not detected: .NET Framework 2.0 to 3.5 (mscorwks.dll), a
// runtime whose markers are in another module, and a runtime the process loads after the last
// check. Detect may run on several threads at once.
class DotNetDetector {
 public:
  explicit DotNetDetector(DotNetSources sources);

  // Reads both loader lists of `query`'s process and, once per version of the file (path, size and
  // last write time), its main image's exports. Fails with the first error when no evidence was
  // found and either read failed: ERROR_ACCESS_DENIED for a process that refuses PROCESS_VM_READ,
  // ERROR_INVALID_PARAMETER once it has exited. Blocks, as LoaderWalk::Read. An image path that
  // could not be read fails with its own error. `stop` is LoaderWalk::Read's.
  [[nodiscard]] Result<bool> Detect(const DotNetQuery& query, const std::stop_token& stop);

 private:
  [[nodiscard]] Result<bool> InLoaderLists(const ProcessKey& process, const std::stop_token& stop);
  [[nodiscard]] Result<bool> InMainImage(const Result<std::wstring>& path);
  [[nodiscard]] Result<bool> InExports(const std::wstring& path);

  DotNetSources sources_;
  std::mutex mutex_;  // Guards images_.
  // Whether an image exports a marker, by path, as of its stamp; a failed read is not kept.
  struct Image {
    native::FileStamp stamp;
    bool marked = false;
  };
  std::map<std::wstring, Image> images_;
};

// The detector over this system, with the loader walk the probe report allows.
[[nodiscard]] std::unique_ptr<DotNetDetector> MakeDotNetDetector(
    const native::ProbeReport& report, std::shared_ptr<workers::ProcessReads> reads);

}  // namespace qi::snapshot
