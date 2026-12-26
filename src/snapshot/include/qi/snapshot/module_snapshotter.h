#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/map_file_rundown.h"
#include "qi/native/modules.h"
#include "qi/native/probes.h"
#include "qi/native/processes.h"
#include "qi/pe/pe_image.h"
#include "qi/snapshot/module_snapshot.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/sources.h"
#include "qi/workers/process_reads.h"

namespace qi {
class LogSink;
}  // namespace qi

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::snapshot {

// The loader lists of a process.
class LoaderWalk {
 public:
  LoaderWalk() = default;
  LoaderWalk(const LoaderWalk&) = delete;
  LoaderWalk& operator=(const LoaderWalk&) = delete;
  LoaderWalk(LoaderWalk&&) = delete;
  LoaderWalk& operator=(LoaderWalk&&) = delete;
  virtual ~LoaderWalk() = default;

  // `stop` ends a WOW64 layout check the read waits for; the WOW64 list then fails with
  // ERROR_CANCELLED.
  [[nodiscard]] virtual native::LoaderLists Read(std::uint32_t pid,
                                                 const std::stop_token& stop) = 0;
};

// The PEB and PEB32 loader lists (native::ReadLoaderLists), through a handle opened with
// PROCESS_QUERY_LIMITED_INFORMATION and PROCESS_VM_READ; a refused open and a read that was given
// up fail the native list.
class PebLoaderWalk final : public LoaderWalk {
 public:
  explicit PebLoaderWalk(std::shared_ptr<workers::ProcessReads> reads) : reads_(std::move(reads)) {}
  [[nodiscard]] native::LoaderLists Read(std::uint32_t pid, const std::stop_token& stop) override;

 private:
  std::shared_ptr<workers::ProcessReads> reads_;
};

// Where the PEB loader layout is unavailable: fails the native list with ERROR_NOT_SUPPORTED and
// the probe's reason, so the rows come from the region walk alone.
class RegionOnlyLoaderWalk final : public LoaderWalk {
 public:
  explicit RegionOnlyLoaderWalk(std::wstring reason) : reason_(std::move(reason)) {}
  [[nodiscard]] native::LoaderLists Read(std::uint32_t pid, const std::stop_token& stop) override;

 private:
  std::wstring reason_;
};

// Whether an image is mapped not executable: an image-resource mapping.
class ImageFlags {
 public:
  ImageFlags() = default;
  ImageFlags(const ImageFlags&) = delete;
  ImageFlags& operator=(const ImageFlags&) = delete;
  ImageFlags(ImageFlags&&) = delete;
  ImageFlags& operator=(ImageFlags&&) = delete;
  virtual ~ImageFlags() = default;

  // `process` is a HANDLE with PROCESS_QUERY_LIMITED_INFORMATION.
  [[nodiscard]] virtual Result<bool> NotExecutable(void* process, std::uint64_t base) = 0;
};

// native::QueryImageNotExecutable.
class NtImageFlags final : public ImageFlags {
 public:
  [[nodiscard]] Result<bool> NotExecutable(void* process, std::uint64_t base) override;
};

// Fails every call with ERROR_NOT_SUPPORTED and the probe's reason: an image in no loader list is
// then not marked an image-resource mapping.
class UnavailableImageFlags final : public ImageFlags {
 public:
  explicit UnavailableImageFlags(std::wstring reason) : reason_(std::move(reason)) {}
  [[nodiscard]] Result<bool> NotExecutable(void* process, std::uint64_t base) override;

 private:
  std::wstring reason_;
};

// The loaded kernel drivers, the System process's rows.
class KernelDriverList {
 public:
  KernelDriverList() = default;
  KernelDriverList(const KernelDriverList&) = delete;
  KernelDriverList& operator=(const KernelDriverList&) = delete;
  KernelDriverList(KernelDriverList&&) = delete;
  KernelDriverList& operator=(KernelDriverList&&) = delete;
  virtual ~KernelDriverList() = default;

  [[nodiscard]] virtual Result<std::vector<native::KernelDriver>> Read() = 0;
};

// native::ReadKernelDrivers.
class NativeKernelDriverList final : public KernelDriverList {
 public:
  [[nodiscard]] Result<std::vector<native::KernelDriver>> Read() override {
    return native::ReadKernelDrivers();
  }
};

// The user-mode file views mapped in the System process, which its region walk cannot read.
class SystemViews {
 public:
  SystemViews() = default;
  SystemViews(const SystemViews&) = delete;
  SystemViews& operator=(const SystemViews&) = delete;
  SystemViews(SystemViews&&) = delete;
  SystemViews& operator=(SystemViews&&) = delete;
  virtual ~SystemViews() = default;

  // Every view of PID 4, named or not, with what the read lost; views read less than `reuse` ago
  // may be returned again (ModuleScope::views_reuse). Blocks: call it from a worker.
  [[nodiscard]] virtual Result<etw::RundownViews> Read(const std::stop_token& stop,
                                                       std::chrono::milliseconds reuse) = 0;
};

// The views from etw's map-file rundown on this system's sessions, one at a time, shared by
// concurrent snapshots and reused as ModuleScope::views_reuse allows.
class RundownSystemViews final : public SystemViews {
 public:
  RundownSystemViews(workers::Workers& workers, LogSink& log);
  // Over `run`, for a test.
  RundownSystemViews(etw::MapFileRundown::Run run, LogSink& log);
  // Logs one WARN with the rundown's counts, the first time a complete one names none of System's
  // views.
  [[nodiscard]] Result<etw::RundownViews> Read(const std::stop_token& stop,
                                               std::chrono::milliseconds reuse) override;

 private:
  etw::MapFileRundown rundown_;
  LogSink* log_;
  std::atomic<bool> none_named_logged_{false};
};

// Fails every Read with ERROR_NOT_SUPPORTED and the reason (unelevated: the rundown session needs
// administrator rights).
class UnavailableSystemViews final : public SystemViews {
 public:
  explicit UnavailableSystemViews(std::wstring reason) : reason_(std::move(reason)) {}
  [[nodiscard]] Result<etw::RundownViews> Read(const std::stop_token& stop,
                                               std::chrono::milliseconds reuse) override;

 private:
  std::wstring reason_;
};

// RundownSystemViews when this process is elevated.
[[nodiscard]] std::unique_ptr<SystemViews> ChooseSystemViews(workers::Workers& workers,
                                                             LogSink& log);

// The headers of an image file.
class HeaderReader {
 public:
  HeaderReader() = default;
  HeaderReader(const HeaderReader&) = delete;
  HeaderReader& operator=(const HeaderReader&) = delete;
  HeaderReader(HeaderReader&&) = delete;
  HeaderReader& operator=(HeaderReader&&) = delete;
  virtual ~HeaderReader() = default;

  [[nodiscard]] virtual Result<pe::ImageHeaders> Read(const std::wstring& path) = 0;
};

// pe::ParseHeaders over the first 8 KiB of the file. A path not on a share whose links lead to one
// fails with ERROR_NOT_SUPPORTED, without a read.
class FileHeaderReader final : public HeaderReader {
 public:
  [[nodiscard]] Result<pe::ImageHeaders> Read(const std::wstring& path) override;
};

// PebLoaderWalk where the probe report lists the 64-bit PEB loader layout available.
[[nodiscard]] std::unique_ptr<LoaderWalk> ChooseLoaderWalk(
    const native::ProbeReport& report, std::shared_ptr<workers::ProcessReads> reads);
// NtImageFlags where the probe report lists MemoryImageInformation available.
[[nodiscard]] std::unique_ptr<ImageFlags> ChooseImageFlags(const native::ProbeReport& report);

// Every source must be set: ModuleSnapshotter's constructor throws std::invalid_argument for a
// null one.
struct ModuleSources {
  std::unique_ptr<ProcessList> processes;
  std::unique_ptr<ProcessOpener> opener;  // For a process list that opens processes.
  std::unique_ptr<LoaderWalk> loader;
  std::unique_ptr<ImageFlags> image_flags;
  std::unique_ptr<KernelDriverList> drivers;
  std::unique_ptr<HeaderReader> headers;
  std::unique_ptr<SystemViews> system_views;
};

// Takes module snapshots. Per process: the region walk (native::ReadMappedRegions) on a handle
// opened with PROCESS_QUERY_LIMITED_INFORMATION alone through the handle cache, so a PID reused
// since the process list fails the open (the process exited) instead of reading another process;
// joined by base with the loader lists, so
// an image in both lists of a WOW64 process is one row; then each image's file headers for its
// relocation and architecture, read once per file per snapshot, and for a file on a share only with
// ModuleScope::share_headers. A protected process keeps its region rows, with the loader fields
// LoaderReason::kProtected. The System process lists the kernel drivers (KernelDriverList), each
// sized by its file's SizeOfImage, and its named user-mode views (SystemViews, read only when
// System is in scope), whose failure, incomplete read or lack of any name is its `views`. A
// process whose region walk fails keeps no rows and its ModuleProcess::failure. TakeModules may run
// on several threads at once, and ReleaseHandles beside it.
class ModuleSnapshotter {
 public:
  // Throws std::invalid_argument when a source is null.
  explicit ModuleSnapshotter(ModuleSources sources);

  // Fails with the process list's error, or ERROR_CANCELLED when `stop` is requested. Blocks: a
  // WOW64 process's first read on an unverified build starts a 32-bit child (up to 15 s).
  [[nodiscard]] Result<std::shared_ptr<const ModuleSnapshot>> TakeModules(
      const ModuleScope& scope, const std::stop_token& stop);
  // Drops the cached handles; one a running TakeModules uses stays open until it is done.
  void ReleaseHandles() { handles_.Clear(); }

 private:
  ProcessHandleCache handles_;  // Takes the opener; sources_ keeps the others.
  ModuleSources sources_;
};

}  // namespace qi::snapshot
